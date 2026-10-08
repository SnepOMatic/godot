/**************************************************************************/
/*  deko3d_selftest.cpp                                                   */
/**************************************************************************/
/* Milestone 1 bring-up check, run with `--deko3d-selftest` (before Godot  */
/* initializes anything). It proves the whole chain on hardware:           */
/*   uam compiles GLSL on the Switch -> DKSH -> deko3d device, swapchain,  */
/*   uniform buffer, draw -> presented frame.                              */
/* Shows a spinning RGB triangle on a dark-blue clear for ~6 s (or until   */
/* + is pressed) and writes results to sdmc:/godot/deko3d_selftest.txt.   */
/**************************************************************************/

#ifdef DEKO3D_ENABLED

#include "deko3d_selftest.h"

#include "deko3d_uam.h"

#include <deko3d.hpp>
#include <switch.h>

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

FILE *s_log = nullptr; // Unused handle kept for the early-exit paths below.
const char *LOG_PATH = "sdmc:/godot/deko3d_selftest.txt";
bool s_log_ok = false; // Shown on screen: blue clear = log file writable, red = not.

// Open/append/close per line: survives a crash or hang later in the test (an
// open FAT file's size isn't committed until close).
void st_log(const char *p_fmt, ...) {
	va_list ap;
	va_start(ap, p_fmt);
	vprintf(p_fmt, ap);
	va_end(ap);
	fflush(stdout);
	FILE *f = fopen(LOG_PATH, "a");
	if (f) {
		va_start(ap, p_fmt);
		vfprintf(f, p_fmt, ap);
		va_end(ap);
		fclose(f);
	}
}

void st_debug_cb(void *p_userdata, const char *p_context, DkResult p_result, const char *p_message) {
	st_log("deko3d error: context=%s result=%d msg=%s\n", p_context ? p_context : "", (int)p_result, p_message ? p_message : "");
}

const char *VS_SRC = R"(#version 460
layout(location = 0) out vec3 v_color;
layout(std140, binding = 0) uniform Params {
	vec4 rot; // x = cos, y = sin, z = aspect
};
void main() {
	const vec2 pos[3] = vec2[](vec2(0.0, 0.6), vec2(-0.6, -0.5), vec2(0.6, -0.5));
	const vec3 col[3] = vec3[](vec3(1.0, 0.0, 0.0), vec3(0.0, 1.0, 0.0), vec3(0.0, 0.0, 1.0));
	vec2 p = pos[gl_VertexID];
	p = vec2(p.x * rot.x - p.y * rot.y, p.x * rot.y + p.y * rot.x);
	p.x /= rot.z;
	gl_Position = vec4(p, 0.0, 1.0);
	v_color = col[gl_VertexID];
}
)";

const char *FS_SRC = R"(#version 460
layout(location = 0) in vec3 v_color;
layout(location = 0) out vec4 out_color;
void main() {
	out_color = vec4(v_color, 1.0);
}
)";

struct DkshHeader {
	uint32_t magic, header_sz, control_sz, code_sz, programs_off, num_programs;
};

// Loads a DKSH blob into `p_code` at `r_offset` and initializes `r_shader`.
bool load_shader(const Deko3dUamResult &p_res, dk::MemBlock &p_code, uint32_t &r_offset, dk::Shader &r_shader) {
	const DkshHeader *hdr = (const DkshHeader *)p_res.dksh;
	if (p_res.dksh_size < sizeof(DkshHeader) || hdr->magic != 0x48534b44) {
		st_log("selftest: bad DKSH blob (%u bytes)\n", (unsigned)p_res.dksh_size);
		return false;
	}
	if (r_offset + hdr->code_sz + DK_SHADER_CODE_UNUSABLE_SIZE > p_code.getSize()) {
		st_log("selftest: code block too small\n");
		return false;
	}
	memcpy((uint8_t *)p_code.getCpuAddr() + r_offset, p_res.dksh + hdr->control_sz, hdr->code_sz);
	dk::ShaderMaker maker{ p_code, r_offset };
	maker.control = p_res.dksh; // Only read during initialize.
	dkShaderInitialize(&r_shader, &maker);
	r_offset += (hdr->code_sz + DK_SHADER_CODE_ALIGNMENT - 1) & ~(DK_SHADER_CODE_ALIGNMENT - 1);
	return true;
}

Deko3dUamResult compile_stage(Deko3dUamStage p_stage, const char *p_src, const char *p_name) {
	const u64 t0 = armGetSystemTick();
	Deko3dUamResult r = deko3d_uam_compile(p_stage, p_src);
	const u64 t1 = armGetSystemTick();
	st_log("selftest: uam %s: %s, %u bytes, %.2f ms\n", p_name, r.ok ? "OK" : "FAILED", (unsigned)r.dksh_size,
			(double)armTicksToNs(t1 - t0) / 1e6);
	if (r.log && r.log[0]) {
		st_log("selftest: uam %s log:\n%s\n", p_name, r.log);
	}
	return r;
}

} // namespace

int deko3d_selftest_run() {
	{
		FILE *f = fopen(LOG_PATH, "w"); // Truncate the previous run's log.
		if (f) {
			fclose(f);
			s_log_ok = true;
		} else {
			printf("selftest: cannot create %s\n", LOG_PATH);
		}
	}
	st_log("selftest: start\n");

	// 1) On-device shader compilation.
	Deko3dUamResult vs = compile_stage(DEKO3D_UAM_VERTEX, VS_SRC, "vertex");
	Deko3dUamResult fs = compile_stage(DEKO3D_UAM_FRAGMENT, FS_SRC, "fragment");
	// Second compile of the same source: checks uam's global state resets cleanly.
	{
		Deko3dUamResult again = compile_stage(DEKO3D_UAM_VERTEX, VS_SRC, "vertex (again)");
		if (again.ok != vs.ok || again.dksh_size != vs.dksh_size || (vs.ok && memcmp(again.dksh, vs.dksh, vs.dksh_size) != 0)) {
			st_log("selftest: WARNING: second compile differs from the first\n");
		}
		deko3d_uam_free(again);
	}
	if (!vs.ok || !fs.ok) {
		st_log("selftest: FAILED at shader compilation\n");
		deko3d_uam_free(vs);
		deko3d_uam_free(fs);
		if (s_log) {
			fclose(s_log);
		}
		return 1;
	}

	// 2) Device, queue, swapchain.
	const uint32_t W = 1280, H = 720, NUM_FB = 2;
	dk::Device device = dk::DeviceMaker{}.setCbDebug(st_debug_cb).create();
	dk::Queue queue = dk::QueueMaker{ device }.setFlags(DkQueueFlags_Graphics).create();

	dk::ImageLayout fb_layout;
	dk::ImageLayoutMaker{ device }
			.setFlags(DkImageFlags_UsageRender | DkImageFlags_UsagePresent)
			.setFormat(DkImageFormat_RGBA8_Unorm)
			.setDimensions(W, H)
			.initialize(fb_layout);
	uint32_t fb_align = fb_layout.getAlignment();
	if (fb_align < DK_MEMBLOCK_ALIGNMENT) {
		fb_align = DK_MEMBLOCK_ALIGNMENT;
	}
	const uint32_t fb_size = (uint32_t)((fb_layout.getSize() + fb_align - 1) & ~uint64_t(fb_align - 1));
	dk::MemBlock fb_mem = dk::MemBlockMaker{ device, NUM_FB * fb_size }.setFlags(DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image).create();
	dk::Image fbs[NUM_FB];
	DkImage const *fb_ptrs[NUM_FB];
	for (uint32_t i = 0; i < NUM_FB; i++) {
		fbs[i].initialize(fb_layout, fb_mem, i * fb_size);
		fb_ptrs[i] = &fbs[i];
	}
	dk::Swapchain swapchain = dk::SwapchainMaker{ device, nwindowGetDefault(), fb_ptrs, NUM_FB }.create();
	st_log("selftest: device + swapchain %ux%u created\n", W, H);

	// 3) Shaders, uniform buffer, command buffer.
	dk::MemBlock code_mem = dk::MemBlockMaker{ device, 64 * 1024 }.setFlags(DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code).create();
	uint32_t code_ofs = 0;
	dk::Shader vsh, fsh;
	const bool shaders_ok = load_shader(vs, code_mem, code_ofs, vsh) && load_shader(fs, code_mem, code_ofs, fsh);
	deko3d_uam_free(vs);
	deko3d_uam_free(fs);

	const uint32_t UBO_SIZE = 256;
	dk::MemBlock data_mem = dk::MemBlockMaker{ device, 64 * 1024 }.setFlags(DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached).create();
	const DkGpuAddr ubo_addr = data_mem.getGpuAddr();

	const uint32_t CMD_SIZE = 64 * 1024;
	dk::MemBlock cmd_mem = dk::MemBlockMaker{ device, CMD_SIZE }.setFlags(DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached).create();
	dk::CmdBuf cmdbuf = dk::CmdBufMaker{ device }.create();

	PadState pad;
	padConfigureInput(1, HidNpadStyleSet_NpadStandard);
	padInitializeDefault(&pad);

	// 4) Render loop.
	const u64 start = armGetSystemTick();
	uint32_t frames = 0;
	while (shaders_ok && appletMainLoop()) {
		padUpdate(&pad);
		if (padGetButtonsDown(&pad) & HidNpadButton_Plus) {
			break;
		}
		const double secs = (double)armTicksToNs(armGetSystemTick() - start) / 1e9;
		if (secs > 6.0) {
			break;
		}

		const int slot = queue.acquireImage(swapchain);
		cmdbuf.clear();
		cmdbuf.addMemory(cmd_mem, 0, CMD_SIZE);

		dk::ImageView target{ fbs[slot] };
		cmdbuf.bindRenderTargets({ &target });
		cmdbuf.setViewports(0, { { 0.0f, 0.0f, (float)W, (float)H, 0.0f, 1.0f } });
		cmdbuf.setScissors(0, { { 0, 0, W, H } });
		if (s_log_ok) {
			cmdbuf.clearColor(0, DkColorMask_RGBA, 0.05f, 0.08f, 0.25f, 1.0f); // Dark blue: log file OK.
		} else {
			cmdbuf.clearColor(0, DkColorMask_RGBA, 0.35f, 0.02f, 0.02f, 1.0f); // Dark red: cannot write the log.
		}
		cmdbuf.bindShaders(DkStageFlag_GraphicsMask, { &vsh, &fsh });
		cmdbuf.bindRasterizerState(dk::RasterizerState{}.setCullMode(DkFace_None));
		cmdbuf.bindColorState(dk::ColorState{});
		cmdbuf.bindColorWriteState(dk::ColorWriteState{});

		const float angle = (float)secs * 1.5f;
		const float params[4] = { cosf(angle), sinf(angle), (float)W / (float)H, 0.0f };
		cmdbuf.bindUniformBuffer(DkStage_Vertex, 0, ubo_addr, UBO_SIZE);
		cmdbuf.pushConstants(ubo_addr, UBO_SIZE, 0, sizeof(params), params);
		cmdbuf.draw(DkPrimitive_Triangles, 3, 1, 0, 0);

		queue.submitCommands(cmdbuf.finishList());
		queue.presentImage(swapchain, slot);
		queue.waitIdle(); // Simple, fine for a bring-up test.
		frames++;
	}
	const double total = (double)armTicksToNs(armGetSystemTick() - start) / 1e9;
	st_log("selftest: %s, %u frames in %.2f s (%.1f fps)\n", shaders_ok ? "rendered" : "FAILED to load shaders", frames, total,
			total > 0.0 ? frames / total : 0.0);

	// 5) Teardown.
	queue.waitIdle();
	cmdbuf.destroy();
	cmd_mem.destroy();
	data_mem.destroy();
	code_mem.destroy();
	swapchain.destroy();
	fb_mem.destroy();
	queue.destroy();
	device.destroy();

	st_log("selftest: done (%s)\n", shaders_ok && frames > 0 ? "PASS" : "FAIL");
	if (s_log) {
		fclose(s_log);
		s_log = nullptr;
	}
	return shaders_ok && frames > 0 ? 0 : 1;
}

#endif // DEKO3D_ENABLED
