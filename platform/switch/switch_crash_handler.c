/**************************************************************************/
/*  switch_crash_handler.c                                                */
/**************************************************************************/
/* On a CPU exception (data/instruction abort, ...), write the fault and  */
/* a frame-pointer backtrace to sdmc:/godot/crash.txt as offsets from the */
/* NRO base, ready for:                                                   */
/*   aarch64-none-elf-addr2line -f -C -e bin/godot.switch.*.64 <offsets>  */
/* (Atmosphère's crash report doesn't list homebrew NROs as modules, so   */
/* its absolute addresses can't be resolved.)                             */
/**************************************************************************/

#include <switch.h>

#include <stdio.h>

// Handle exceptions ourselves even when no debugger is attached.
u32 __nx_exception_ignoredebug = 1;

// The handler runs on its own stack (the faulting one may be broken).
u8 __nx_exception_stack[0x8000] __attribute__((aligned(16)));
u64 __nx_exception_stack_size = sizeof(__nx_exception_stack);

u64 switch_module_base(void);

static u64 _switch_module_base(void) {
	MemoryInfo info;
	u32 page_info;
	// The NRO's text segment is mapped first; its start is the module base.
	if (R_SUCCEEDED(svcQueryMemory(&info, &page_info, (u64)&_switch_module_base))) {
		return info.addr;
	}
	return 0;
}

static int _switch_valid_ptr(u64 p_addr) {
	MemoryInfo info;
	u32 page_info;
	if (p_addr == 0 || (p_addr & 7) != 0) {
		return 0;
	}
	if (R_FAILED(svcQueryMemory(&info, &page_info, p_addr))) {
		return 0;
	}
	return (info.perm & Perm_R) != 0 && info.type != MemType_Unmapped;
}

void switch_log_flush(void); // os_switch.cpp: write out buffered log lines.

void __libnx_exception_handler(ThreadExceptionDump *p_ctx) {
	switch_log_flush();
	FILE *f = fopen("sdmc:/godot/crash.txt", "w");
	if (!f) {
		return;
	}
	const u64 base = _switch_module_base();
	fprintf(f, "Godot crash (error_desc=0x%x)\n", (unsigned)p_ctx->error_desc);
	fprintf(f, "module base: 0x%lx\n", (unsigned long)base);
	fprintf(f, "pc  0x%lx  (offset 0x%lx)\n", (unsigned long)p_ctx->pc.x, (unsigned long)(p_ctx->pc.x - base));
	fprintf(f, "lr  0x%lx  (offset 0x%lx)\n", (unsigned long)p_ctx->lr.x, (unsigned long)(p_ctx->lr.x - base));
	fprintf(f, "sp  0x%lx  far 0x%lx  esr 0x%x\n", (unsigned long)p_ctx->sp.x, (unsigned long)p_ctx->far.x, (unsigned)p_ctx->esr);
	for (int i = 0; i < 29; i++) {
		fprintf(f, "x%-2d 0x%lx\n", i, (unsigned long)p_ctx->cpu_gprs[i].x);
	}

	// Frame-pointer chain: [fp] = previous fp, [fp + 8] = return address.
	fprintf(f, "backtrace offsets:");
	fprintf(f, " 0x%lx 0x%lx", (unsigned long)(p_ctx->pc.x - base), (unsigned long)(p_ctx->lr.x - base));
	u64 fp = p_ctx->fp.x;
	for (int depth = 0; depth < 48 && _switch_valid_ptr(fp) && _switch_valid_ptr(fp + 8); depth++) {
		const u64 *frame = (const u64 *)fp;
		const u64 ret = frame[1];
		if (ret == 0) {
			break;
		}
		fprintf(f, " 0x%lx", (unsigned long)(ret - base));
		if (frame[0] <= fp) {
			break; // Frames must move up the stack.
		}
		fp = frame[0];
	}
	fprintf(f, "\n");
	fclose(f);
}

// For the startup log line (GDB: add-symbol-file <elf> -o <base>).
u64 switch_module_base(void) {
	return _switch_module_base();
}
