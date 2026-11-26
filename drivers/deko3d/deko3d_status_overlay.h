/**************************************************************************/
/*  deko3d_status_overlay.h                                               */
/**************************************************************************/
/* Switch port: "Loading" screen at boot and a "Compiling shaders" badge  */
/* while shaders compile on the console. See deko3d_status_overlay.cpp.   */
/**************************************************************************/

#pragma once

#include "core/os/mutex.h"
#include "core/os/thread.h"
#include "core/templates/safe_refcount.h"

#include <deko3d.h>

// On-device shader compile activity (rendering_shader_container_deko3d_baker.cpp).
void deko3d_shader_compile_begin();
void deko3d_shader_compile_end();
// A compile is running, or finished less than a second ago (avoids flicker
// between back-to-back compiles).
bool deko3d_shader_compile_active();
// Badge counter "done / queued" (servers/rendering/renderer_rd/shader_rd.cpp):
// variants queued for compiling (or loading from the per-variant cache), and
// finished. Resets at the start of each compile burst.
void deko3d_shader_progress_queued(uint32_t p_count);
void deko3d_shader_progress_done();

class Deko3dStatusOverlay {
public:
	// Held around every queue operation in the driver (submit/present/acquire),
	// so the overlay's own presents never interleave with the engine's.
	Mutex queue_mutex;

	void init(DkDevice p_device);
	void finish();
	bool is_initialized() const { return initialized; }

	// The swap chain to present on. p_acquired_slot points at the driver's
	// "image acquired by the engine" slot (-1 = none). Call with queue_mutex held.
	void set_target(DkQueue p_queue, DkSwapchain p_swapchain, const DkImage *const *p_images, uint32_t p_image_count, uint32_t p_width, uint32_t p_height, const int *p_acquired_slot);
	void clear_target();

	// Shows the boot screen (once per run). Call with queue_mutex held.
	void present_boot();
	// Engine frame about to be presented in p_slot: add the badge if shaders are
	// compiling. Call with queue_mutex held, after the frame's commands.
	void decorate_frame(int p_slot);
	void note_present(int p_slot);

private:
	struct OverlayImage {
		DkMemBlock mem = nullptr;
		DkImage image;
		uint32_t width = 0;
		uint32_t height = 0;
		bool valid = false;
	};

	bool initialized = false;
	DkDevice device = nullptr;
	DkMemBlock cmd_mem = nullptr;
	DkCmdBuf cmdbuf = nullptr;
	OverlayImage boot_image;
	// Animated badge: the bright dot steps through these (BADGE_FRAME_MSEC each).
	static constexpr int BADGE_FRAMES = 3;
	OverlayImage badge_images[BADGE_FRAMES];
	OverlayImage digits_image; // "0123456789/ " in fixed-width cells (digits.png).

	DkQueue queue = nullptr;
	DkSwapchain swapchain = nullptr;
	const DkImage *images[4] = {};
	uint32_t image_count = 0;
	uint32_t width = 0;
	uint32_t height = 0;
	const int *acquired_slot = nullptr;
	int last_presented_slot = -1;
	bool boot_shown = false;
	SafeNumeric<uint64_t> last_present_msec;
	SafeFlag last_present_by_heartbeat; // The overlay is animating on its own.

	Thread heartbeat;
	SafeFlag exit_heartbeat;

	bool _load(const char *p_path, OverlayImage &r_image);
	void _blit(const DkImage *p_src, uint32_t p_src_w, uint32_t p_src_h, const DkImage *p_dst, uint32_t p_x, uint32_t p_y, uint32_t p_w, uint32_t p_h, uint32_t p_src_x = 0);
	void _record_badge(const DkImage *p_dst);
	void _submit_and_wait();
	void _heartbeat_tick();
	static void _heartbeat_func(void *p_self);
};
