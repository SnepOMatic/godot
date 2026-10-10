/**************************************************************************/
/*  deko3d_uam.cpp                                                        */
/**************************************************************************/

// Built in the uam environment (see SCsub): only uam + libc headers here, no
// Godot headers, so uam's C++11/mesa defines don't collide with Godot's.

#include "deko3d_uam.h"

#include "compiler_iface.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static pthread_mutex_t s_uam_mutex = PTHREAD_MUTEX_INITIALIZER;

#ifdef __SWITCH__
// libnx, declared here instead of including <switch.h> (its names would clash
// with uam/mesa's). Result/Handle are u32.
extern "C" {
uint32_t svcGetThreadCoreMask(int32_t *out_core_id, uint64_t *out_affinity_mask, uint32_t handle);
uint32_t svcSetThreadCoreMask(uint32_t handle, int32_t core_id, uint32_t affinity_mask);
uint32_t envGetMainThreadHandle(void);
uint32_t threadGetCurHandle(void);
}
#define UAM_CUR_THREAD_HANDLE 0xFFFF8000u

// Keeps a background compile off the main thread's core (core 0) while it runs:
// uam takes tens of ms to seconds per shader, and sharing core 0 would stall the
// game's frame for that long. Compiles issued *by* the main thread (Godot 3
// compiles on the render thread) are left alone - they block it either way.
struct UamCoreGuard {
	bool moved = false;
	int32_t core = -2;
	uint64_t mask = 0;
	UamCoreGuard() {
		if (threadGetCurHandle() == envGetMainThreadHandle()) {
			return;
		}
		if (svcGetThreadCoreMask(&core, &mask, UAM_CUR_THREAD_HANDLE) != 0) {
			return;
		}
		// Ideal core 1 (core 2 hosts the audio mixer), allowed on 1-2 only.
		moved = svcSetThreadCoreMask(UAM_CUR_THREAD_HANDLE, 1, 0x6u) == 0;
	}
	~UamCoreGuard() {
		if (moved) {
			svcSetThreadCoreMask(UAM_CUR_THREAD_HANDLE, core, (uint32_t)mask);
		}
	}
};
#else
struct UamCoreGuard {};
#endif

// uam/mesa report errors with fprintf(stderr, ...). Capture them by pointing
// stderr at a memory stream for the duration of a compile (stderr is an lvalue
// in both newlib and glibc). Serialized by s_uam_mutex.
Deko3dUamResult deko3d_uam_compile(Deko3dUamStage p_stage, const char *p_glsl) {
	Deko3dUamResult res;
	UamCoreGuard core_guard; // Before the lock: waiting threads don't need moving, but it's cheap.
	pthread_mutex_lock(&s_uam_mutex);

	char *log_buf = nullptr;
	size_t log_size = 0;
	FILE *log_stream = open_memstream(&log_buf, &log_size);
	FILE *saved_stderr = stderr;
	if (log_stream) {
		stderr = log_stream;
	}

	{
		DekoCompiler compiler{ (pipeline_stage)p_stage };
		if (compiler.CompileGlsl(p_glsl)) {
			char *out_buf = nullptr;
			size_t out_size = 0;
			FILE *out = open_memstream(&out_buf, &out_size);
			if (out) {
				compiler.OutputDkshStream(out);
				fclose(out);
				res.dksh = (uint8_t *)out_buf;
				res.dksh_size = out_size;
				res.ok = out_size > 0;
			} else {
				fprintf(stderr, "deko3d_uam: open_memstream failed\n");
			}
		}
	} // Compiler destructor releases the GLSL front-end state before stderr is restored.

	if (log_stream) {
		stderr = saved_stderr;
		fclose(log_stream);
	}
	res.log = log_buf ? log_buf : strdup("");

	pthread_mutex_unlock(&s_uam_mutex);
	return res;
}

void deko3d_uam_free(Deko3dUamResult &r_result) {
	free(r_result.dksh);
	free(r_result.log);
	r_result.dksh = nullptr;
	r_result.log = nullptr;
	r_result.dksh_size = 0;
	r_result.ok = false;
}
