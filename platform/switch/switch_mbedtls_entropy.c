/**************************************************************************/
/*  switch_mbedtls_entropy.c                                              */
/**************************************************************************/

#include <stddef.h>
#include <stdint.h>
#include <time.h>

// mbedtls_hardware_poll() is now defined in core/crypto/crypto_core.cpp (upstream:
// "mbedTLS: Always use Godot's OS as entropy source"), which calls
// OS::get_entropy() -> OS_Switch::get_entropy() -> libnx randomGet(). Defining it
// here as well is a duplicate symbol at link time.

// MBEDTLS_PLATFORM_MS_TIME_ALT: monotonic milliseconds for TLS/DTLS timers.
typedef int64_t mbedtls_ms_time_t;

mbedtls_ms_time_t mbedtls_ms_time(void) {
	struct timespec tv;
	if (clock_gettime(CLOCK_MONOTONIC, &tv) != 0) {
		return (mbedtls_ms_time_t)time(NULL) * 1000;
	}
	return (mbedtls_ms_time_t)tv.tv_sec * 1000 + tv.tv_nsec / 1000000;
}

// MBEDTLS_TIMING_ALT: minimal monotonic timers for DTLS.
#include "timing_alt.h"

static uint64_t now_ms(void) {
	struct timespec tv;
	if (clock_gettime(CLOCK_MONOTONIC, &tv) != 0) {
		return (uint64_t)time(NULL) * 1000u;
	}
	return (uint64_t)tv.tv_sec * 1000u + (uint64_t)tv.tv_nsec / 1000000u;
}

unsigned long mbedtls_timing_get_timer(struct mbedtls_timing_hr_time *val, int reset) {
	uint64_t now = now_ms();
	if (reset) {
		val->start_ms = now;
		return 0;
	}
	return (unsigned long)(now - val->start_ms);
}

void mbedtls_timing_set_delay(void *data, uint32_t int_ms, uint32_t fin_ms) {
	mbedtls_timing_delay_context *ctx = (mbedtls_timing_delay_context *)data;
	ctx->int_ms = int_ms;
	ctx->fin_ms = fin_ms;
	if (fin_ms != 0) {
		(void)mbedtls_timing_get_timer(&ctx->timer, 1);
	}
}

int mbedtls_timing_get_delay(void *data) {
	mbedtls_timing_delay_context *ctx = (mbedtls_timing_delay_context *)data;
	unsigned long elapsed_ms;
	if (ctx->fin_ms == 0) {
		return -1;
	}
	elapsed_ms = mbedtls_timing_get_timer(&ctx->timer, 0);
	if (elapsed_ms >= ctx->fin_ms) {
		return 2;
	}
	if (elapsed_ms >= ctx->int_ms) {
		return 1;
	}
	return 0;
}

// newlib on devkitA64 ships memalign but not posix_memalign (needed by
// astcenc and friends).
#include <errno.h>
#include <malloc.h>

int posix_memalign(void **memptr, size_t alignment, size_t size) {
	if (alignment == 0 || (alignment & (alignment - 1)) != 0 || alignment % sizeof(void *) != 0) {
		return EINVAL;
	}
	void *p = memalign(alignment, size);
	if (p == NULL) {
		return ENOMEM;
	}
	*memptr = p;
	return 0;
}

// ---------------------------------------------------------------------------
// Thread stack size enforcement.
//
// devkitA64 pthreads default to ~128 KB stacks; desktop platforms give 8 MB.
// Godot creates threads through std::thread (no stack-size control) and its
// background resource loader recurses deeply while instancing scenes, which
// overflows 128 KB easily (observed as a Data Abort with SP below the stack
// region). Linked with -Wl,--wrap=pthread_create so every thread in the
// process gets at least a 2 MB stack.

#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <switch.h>

#define GODOT_SWITCH_MIN_THREAD_STACK (2u * 1024u * 1024u)

int __real_pthread_create(pthread_t *thread, const pthread_attr_t *attr, void *(*start_routine)(void *), void *arg);

// Core spreading. libnx creates pthreads on the process's default core (the
// main thread's core 0) with an affinity of just that core, so Godot's worker
// threads (resource loading, shader compiles, physics...) all time-slice one
// core while cores 1 and 2 idle. Each new thread instead gets an ideal core
// round-robin over the application cores, starting away from the main thread,
// with affinity to all three so the scheduler can still balance. Threads that
// pin themselves (the audio mixer -> core 2) override this.
#define GODOT_SWITCH_CORE_MASK 0x7u // Cores 0-2 (core 3 belongs to the system).

typedef struct {
	void *(*start_routine)(void *);
	void *arg;
	int core;
} GodotSwitchThreadStart;

// ---------------------------------------------------------------------------
// Stray-thread handling at exit.
//
// Threads a game starts and never joins keep running after Main::cleanup(): on
// the Switch an NRO "exits" by returning to the homebrew loader *inside the same
// process*, so they're never killed. They then run game/engine code against
// freed memory -> the app hangs on exit (has to be killed) or takes Atmosphere
// down with it. Every thread is registered here (by the trampoline), and the
// ones still alive after cleanup are paused for good before main returns.

#define GODOT_SWITCH_MAX_TRACKED_THREADS 128
static Mutex _godot_switch_threads_lock;
static Handle _godot_switch_threads[GODOT_SWITCH_MAX_TRACKED_THREADS];

static void _godot_switch_thread_register(Handle p_handle, bool p_add) {
	mutexLock(&_godot_switch_threads_lock);
	for (int i = 0; i < GODOT_SWITCH_MAX_TRACKED_THREADS; i++) {
		if (p_add ? _godot_switch_threads[i] == 0 : _godot_switch_threads[i] == p_handle) {
			_godot_switch_threads[i] = p_add ? p_handle : 0;
			break;
		}
	}
	mutexUnlock(&_godot_switch_threads_lock);
}

// Pauses every registered thread except the caller. Returns how many.
int godot_switch_pause_stray_threads(void) {
	int count = 0;
	const Handle self = threadGetCurHandle();
	mutexLock(&_godot_switch_threads_lock);
	for (int i = 0; i < GODOT_SWITCH_MAX_TRACKED_THREADS; i++) {
		const Handle h = _godot_switch_threads[i];
		if (h != 0 && h != self && R_SUCCEEDED(svcSetThreadActivity(h, ThreadActivity_Paused))) {
			count++;
		}
	}
	mutexUnlock(&_godot_switch_threads_lock);
	return count;
}

// Appends a line to sdmc:/godot/exit_trace.txt (plain stdio: works after the
// engine's loggers are gone). Truncated by the first call of each run.
void godot_switch_exit_trace(const char *p_msg) {
	static bool first = true;
	static u64 t0 = 0;
	const u64 now = armTicksToNs(armGetSystemTick()) / 1000000ULL;
	if (first) {
		t0 = now;
	}
	FILE *f = fopen("sdmc:/godot/exit_trace.txt", first ? "w" : "a");
	first = false;
	if (f) {
		fprintf(f, "[+%5llu ms] %s\n", (unsigned long long)(now - t0), p_msg); // Time since the first line.
		fclose(f);
	}
}

// libnx hook: runs after static destructors, just before services are closed.
void userAppExit(void) {
	godot_switch_exit_trace("userAppExit: static destructors done, closing services");
}

static void *_godot_switch_thread_trampoline(void *p_data) {
	GodotSwitchThreadStart start = *(GodotSwitchThreadStart *)p_data;
	free(p_data);
	svcSetThreadCoreMask(CUR_THREAD_HANDLE, start.core, GODOT_SWITCH_CORE_MASK); // Best effort.
	const Handle self = threadGetCurHandle();
	_godot_switch_thread_register(self, true);
	void *ret = start.start_routine(start.arg);
	_godot_switch_thread_register(self, false);
	return ret;
}

static int _godot_switch_next_core = 0;

int __wrap_pthread_create(pthread_t *thread, const pthread_attr_t *attr, void *(*start_routine)(void *), void *arg) {
	pthread_attr_t local;
	if (attr != NULL) {
		local = *attr;
	} else {
		pthread_attr_init(&local);
	}

	size_t stack_size = 0;
	pthread_attr_getstacksize(&local, &stack_size);
	if (stack_size < GODOT_SWITCH_MIN_THREAD_STACK) {
		pthread_attr_setstacksize(&local, GODOT_SWITCH_MIN_THREAD_STACK);
	}

	int result;
	GodotSwitchThreadStart *start = (GodotSwitchThreadStart *)malloc(sizeof(GodotSwitchThreadStart));
	if (start) {
		start->start_routine = start_routine;
		start->arg = arg;
		// Ideal cores 1, 2, 1, 2, ...: core 0 is the main thread's. The affinity
		// mask still includes core 0, so the scheduler can use it when it's idle.
		start->core = 1 + (__atomic_fetch_add(&_godot_switch_next_core, 1, __ATOMIC_RELAXED) & 1);
		result = __real_pthread_create(thread, &local, _godot_switch_thread_trampoline, start);
		if (result != 0) {
			free(start);
		}
	} else {
		result = __real_pthread_create(thread, &local, start_routine, arg);
	}

	if (attr == NULL) {
		pthread_attr_destroy(&local);
	}
	return result;
}
