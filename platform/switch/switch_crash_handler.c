/**************************************************************************/
/*  switch_crash_handler.c                                                */
/**************************************************************************/
/* On a CPU exception (data/instruction abort, ...), write the fault and  */
/* a frame-pointer backtrace to sdmc:/godot/crash_godot4.txt as offsets   */
/* from the NRO base. The ELF keeps its symbols (SConstruct), so they     */
/* resolve against bin/godot.switch.template_release.arm64.               */
/*                                                                        */
/* The report is written FIRST, with libnx's fs API directly into a       */
/* static buffer: no malloc, no stdio, no locks. The faulting thread may  */
/* hold the heap or logger lock (a first version flushed the log first   */
/* and so never got to write anything). The engine log is flushed after. */
/**************************************************************************/

#include <switch.h>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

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

static char crash_buf[8192];
static size_t crash_len = 0;

static void _crash_printf(const char *p_fmt, ...) {
	if (crash_len >= sizeof(crash_buf) - 1) {
		return;
	}
	va_list ap;
	va_start(ap, p_fmt);
	const int n = vsnprintf(crash_buf + crash_len, sizeof(crash_buf) - crash_len, p_fmt, ap);
	va_end(ap);
	if (n > 0) {
		crash_len += (size_t)n;
		if (crash_len > sizeof(crash_buf) - 1) {
			crash_len = sizeof(crash_buf) - 1;
		}
	}
}

static void _crash_write_file(void) {
	FsFileSystem *fs = fsdevGetDeviceFileSystem("sdmc");
	if (!fs) {
		return;
	}
	static const char path[] = "/godot/crash_godot4.txt";
	fsFsDeleteFile(fs, path);
	if (R_FAILED(fsFsCreateFile(fs, path, crash_len, 0))) {
		return;
	}
	FsFile file;
	if (R_FAILED(fsFsOpenFile(fs, path, FsOpenMode_Write, &file))) {
		return;
	}
	fsFileWrite(&file, 0, crash_buf, crash_len, FsWriteOption_Flush);
	fsFileClose(&file);
}

void switch_log_flush(void); // core/io/logger.cpp: write out buffered log lines.

void __libnx_exception_handler(ThreadExceptionDump *p_ctx) {
	const u64 base = _switch_module_base();
	crash_len = 0;
	_crash_printf("Godot crash (error_desc=0x%x)\n", (unsigned)p_ctx->error_desc);
	_crash_printf("module base: 0x%lx\n", (unsigned long)base);
	_crash_printf("pc  0x%lx  (offset 0x%lx)\n", (unsigned long)p_ctx->pc.x, (unsigned long)(p_ctx->pc.x - base));
	_crash_printf("lr  0x%lx  (offset 0x%lx)\n", (unsigned long)p_ctx->lr.x, (unsigned long)(p_ctx->lr.x - base));
	_crash_printf("sp  0x%lx  far 0x%lx  esr 0x%x\n", (unsigned long)p_ctx->sp.x, (unsigned long)p_ctx->far.x, (unsigned)p_ctx->esr);
	for (int i = 0; i < 29; i++) {
		_crash_printf("x%-2d 0x%lx\n", i, (unsigned long)p_ctx->cpu_gprs[i].x);
	}

	// Frame-pointer chain: [fp] = previous fp, [fp + 8] = return address.
	_crash_printf("backtrace offsets:");
	_crash_printf(" 0x%lx 0x%lx", (unsigned long)(p_ctx->pc.x - base), (unsigned long)(p_ctx->lr.x - base));
	u64 fp = p_ctx->fp.x;
	for (int depth = 0; depth < 48 && _switch_valid_ptr(fp) && _switch_valid_ptr(fp + 8); depth++) {
		const u64 *frame = (const u64 *)fp;
		const u64 ret = frame[1];
		if (ret == 0) {
			break;
		}
		_crash_printf(" 0x%lx", (unsigned long)(ret - base));
		if (frame[0] <= fp) {
			break; // Frames must move up the stack.
		}
		fp = frame[0];
	}
	_crash_printf("\n");
	_crash_write_file();

	// Last, as it may block on a lock the faulting thread holds.
	switch_log_flush();
}

// For the startup log line (GDB: add-symbol-file <elf> -o <base>).
u64 switch_module_base(void) {
	return _switch_module_base();
}
