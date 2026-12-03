/**************************************************************************/
/*  switch_cpu_sampler.c                                                  */
/**************************************************************************/
/* Switch port: sampling CPU profiler for the main thread                 */
/* (SWITCH_CPU_SAMPLE=1, or =N for one sample every N ms).                */
/*                                                                        */
/* A helper thread pauses the main thread, reads its registers            */
/* (svcGetThreadContext3), walks a few frame-pointer frames and resumes   */
/* it. Every 10 s the counts are written to sdmc:/godot/cpu_samples.txt   */
/* as offsets from the NRO base:                                          */
/*   self <count> <pc offset>          time spent in that function        */
/*   incl <count> <return offset>      time spent in calls from there     */
/* Resolve them against the ELF (it keeps its symbols).                   */
/**************************************************************************/

#include <switch.h>

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

u64 switch_module_base(void); // switch_crash_handler.c

#define SAMPLER_SLOTS 8192 // open-addressing table per kind
#define SAMPLER_DEPTH 12

typedef struct {
	u64 key;
	u32 count;
} SamplerSlot;

static SamplerSlot self_tab[SAMPLER_SLOTS];
static SamplerSlot incl_tab[SAMPLER_SLOTS];
static u64 total_samples = 0;
static Thread sampler_thread;
static Handle target_thread = INVALID_HANDLE;
static atomic_bool sampler_run = false;
static u64 period_ns = 1000000ULL;

static void _count(SamplerSlot *p_tab, u64 p_key) {
	u32 h = (u32)((p_key >> 2) * 2654435761u) & (SAMPLER_SLOTS - 1);
	for (int probe = 0; probe < 64; probe++) {
		SamplerSlot *s = &p_tab[(h + probe) & (SAMPLER_SLOTS - 1)];
		if (s->key == p_key) {
			s->count++;
			return;
		}
		if (s->key == 0) {
			s->key = p_key;
			s->count = 1;
			return;
		}
	}
	// Table full around here: drop the sample.
}

static int _valid_stack_ptr(u64 p_addr, u64 p_lo, u64 p_hi) {
	return p_addr >= p_lo && p_addr + 16 <= p_hi && (p_addr & 7) == 0;
}

static int _cmp_slot(const void *a, const void *b) {
	const SamplerSlot *x = (const SamplerSlot *)a;
	const SamplerSlot *y = (const SamplerSlot *)b;
	return (int)y->count - (int)x->count;
}

static void _write_report(u64 p_base) {
	static SamplerSlot sorted[SAMPLER_SLOTS];
	FILE *f = fopen("sdmc:/godot/cpu_samples.txt", "w");
	if (!f) {
		return;
	}
	fprintf(f, "# %llu samples, period %llu us, module base 0x%llx\n", (unsigned long long)total_samples,
			(unsigned long long)(period_ns / 1000), (unsigned long long)p_base);
	memcpy(sorted, self_tab, sizeof(sorted));
	qsort(sorted, SAMPLER_SLOTS, sizeof(SamplerSlot), _cmp_slot);
	for (int i = 0; i < 400 && sorted[i].count; i++) {
		fprintf(f, "self %u 0x%llx\n", sorted[i].count, (unsigned long long)(sorted[i].key - p_base));
	}
	memcpy(sorted, incl_tab, sizeof(sorted));
	qsort(sorted, SAMPLER_SLOTS, sizeof(SamplerSlot), _cmp_slot);
	for (int i = 0; i < 600 && sorted[i].count; i++) {
		fprintf(f, "incl %u 0x%llx\n", sorted[i].count, (unsigned long long)(sorted[i].key - p_base));
	}
	fclose(f);
}

static void _sampler_main(void *p_arg) {
	(void)p_arg;
	const u64 base = switch_module_base();
	MemoryInfo minfo;
	u32 pinfo;
	u64 next_report = armGetSystemTick() + armNsToTicks(10000000000ULL);
	while (atomic_load(&sampler_run)) {
		svcSleepThread(period_ns);
		if (R_FAILED(svcSetThreadActivity(target_thread, ThreadActivity_Paused))) {
			continue;
		}
		ThreadContext ctx;
		const Result rc = svcGetThreadContext3(&ctx, target_thread);
		if (R_SUCCEEDED(rc)) {
			total_samples++;
			_count(self_tab, ctx.pc.x);
			// Stack bounds for the frame walk: the region holding sp.
			u64 lo = 0, hi = 0;
			if (R_SUCCEEDED(svcQueryMemory(&minfo, &pinfo, ctx.sp))) {
				lo = minfo.addr;
				hi = minfo.addr + minfo.size;
			}
			u64 seen[SAMPLER_DEPTH + 1];
			int nseen = 0;
			seen[nseen++] = ctx.lr;
			_count(incl_tab, ctx.lr);
			u64 fp = ctx.fp;
			for (int d = 0; d < SAMPLER_DEPTH && _valid_stack_ptr(fp, lo, hi); d++) {
				const u64 *frame = (const u64 *)fp;
				const u64 ret = frame[1];
				if (ret == 0) {
					break;
				}
				int dup = 0; // Count each return address once per sample (recursion).
				for (int k = 0; k < nseen; k++) {
					if (seen[k] == ret) {
						dup = 1;
						break;
					}
				}
				if (!dup && nseen < SAMPLER_DEPTH + 1) {
					seen[nseen++] = ret;
					_count(incl_tab, ret);
				}
				if (frame[0] <= fp) {
					break;
				}
				fp = frame[0];
			}
		}
		svcSetThreadActivity(target_thread, ThreadActivity_Runnable);
		if (armGetSystemTick() >= next_report) {
			next_report = armGetSystemTick() + armNsToTicks(10000000000ULL);
			_write_report(base);
		}
	}
}

// Called on the main thread at startup (godot_switch.cpp).
// Stops the sampler before the process unmaps its code: an early exit (e.g. a
// missing --main-pack) left the thread running and it crashed (instruction abort).
static void _sampler_stop(void) {
	if (!atomic_load(&sampler_run)) {
		return;
	}
	atomic_store(&sampler_run, false);
	threadWaitForExit(&sampler_thread);
	threadClose(&sampler_thread);
}

void switch_cpu_sampler_start(void) {
	const char *e = getenv("SWITCH_CPU_SAMPLE");
	if (!e || !*e || *e == '0') {
		return;
	}
	const int ms = atoi(e);
	period_ns = (ms > 1 ? (u64)ms : 1ULL) * 1000000ULL;
	target_thread = threadGetCurHandle();
	atomic_store(&sampler_run, true);
	// High priority so samples land while the main thread runs; any core.
	if (R_SUCCEEDED(threadCreate(&sampler_thread, _sampler_main, NULL, NULL, 0x8000, 0x20, -2))) {
		threadStart(&sampler_thread);
		atexit(_sampler_stop);
	} else {
		atomic_store(&sampler_run, false);
	}
}
