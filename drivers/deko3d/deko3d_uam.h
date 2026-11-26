/**************************************************************************/
/*  deko3d_uam.h                                                          */
/**************************************************************************/
/* On-device GLSL -> DKSH compilation through uam (thirdparty/uam), the    */
/* deko3d shader compiler (mesa GLSL front end + TGSI + nouveau nv50_ir).  */
/**************************************************************************/

#ifndef DEKO3D_UAM_H
#define DEKO3D_UAM_H

#include <stddef.h>
#include <stdint.h>

enum Deko3dUamStage {
	DEKO3D_UAM_VERTEX = 0,
	DEKO3D_UAM_TESS_CTRL = 1,
	DEKO3D_UAM_TESS_EVAL = 2,
	DEKO3D_UAM_GEOMETRY = 3,
	DEKO3D_UAM_FRAGMENT = 4,
	DEKO3D_UAM_COMPUTE = 5,
};

struct Deko3dUamResult {
	bool ok = false;
	uint8_t *dksh = nullptr; // malloc'd DKSH blob (free with deko3d_uam_free).
	size_t dksh_size = 0;
	char *log = nullptr; // malloc'd, NUL-terminated compiler messages (may be empty).
	uint32_t num_gprs = 0; // Registers per thread (occupancy: 64K regs / SM).
	uint32_t scratch_per_warp = 0; // Local memory (register spills, arrays) per warp, bytes.
	uint32_t code_size = 0; // Bytes of machine code.
};

// Compiles one stage. Thread-safe (uam's GL context is global, so calls are
// serialized). `p_glsl` must be complete GLSL (#version 460, explicit bindings;
// uam rejects uniforms outside blocks).
// Explicit default visibility: uam is built with -fvisibility=hidden and its
// symbols are localized (see SCsub); these two are the only exported entry points.
__attribute__((visibility("default"))) Deko3dUamResult deko3d_uam_compile(Deko3dUamStage p_stage, const char *p_glsl);
__attribute__((visibility("default"))) void deko3d_uam_free(Deko3dUamResult &r_result);

#endif // DEKO3D_UAM_H
