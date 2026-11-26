/**************************************************************************/
/*  deko3d_status_overlay.cpp                                             */
/**************************************************************************/
/* Switch port: feedback while shaders compile on the console.            */
/*                                                                        */
/* Without a baked pack, deko3d compiles shaders on device (glslang ->    */
/* SPIRV-Cross -> uam), seconds per variant, minutes on a game's first    */
/* launch. During that the engine presents nothing (the boot splash       */
/* itself needs compiled canvas shaders, and gameplay compiles block the  */
/* render thread), so the screen sat black or frozen.                     */
/*                                                                        */
/*  - Boot: as soon as the swap chain exists, a "Loading..." screen       */
/*    (romfs:/deko3d/boot.png) is presented; it stays until the engine's  */
/*    first frame.                                                         */
/*  - While compiling: a "Compiling shaders..." badge (romfs:/deko3d/     */
/*    badge.png) in the bottom-right corner, added to the engine's frames */
/*    and, when the engine hasn't presented for a while (it's blocked on  */
/*    the compile), presented by a heartbeat thread on top of a copy of   */
/*    the last frame. Its three dots cycle (badge_0..2.png) so it's clear */
/*    the console is working.                                              */
/* Plain 2D-engine blits (dkCmdBufBlitImage), no shaders of its own.      */
/**************************************************************************/

#include "deko3d_status_overlay.h"

#include "core/io/file_access.h"
#include "core/io/image.h"
#include "core/os/os.h"
#include "core/string/print_string.h"

#include <string.h>

/* ---- Compile activity ---------------------------------------------------- */

static SafeNumeric<int> s_compiles_in_flight;
static SafeNumeric<uint64_t> s_last_compile_end_msec;

void deko3d_shader_compile_begin() {
	s_compiles_in_flight.increment();
}

void deko3d_shader_compile_end() {
	s_last_compile_end_msec.set(OS::get_singleton()->get_ticks_msec());
	s_compiles_in_flight.decrement();
}

static SafeNumeric<uint32_t> s_progress_queued;
static SafeNumeric<uint32_t> s_progress_done;

void deko3d_shader_progress_queued(uint32_t p_count) {
	if (!deko3d_shader_compile_active() && s_progress_done.get() >= s_progress_queued.get()) {
		// A new burst: count from zero (the badge was hidden in between).
		s_progress_done.set(0);
		s_progress_queued.set(0);
	}
	s_progress_queued.add(p_count);
}

void deko3d_shader_progress_done() {
	s_progress_done.increment();
}

bool deko3d_shader_compile_active() {
	if (s_compiles_in_flight.get() > 0) {
		return true;
	}
	const uint64_t end = s_last_compile_end_msec.get();
	return end != 0 && OS::get_singleton()->get_ticks_msec() - end < 1000;
}

/* ---- Overlay ------------------------------------------------------------- */

static constexpr uint32_t OVERLAY_CMD_MEM_SIZE = 64 * 1024;
// No engine frame for this long while compiling: the heartbeat presents one.
static constexpr uint64_t HEARTBEAT_IDLE_MSEC = 600;
// Width of one character cell in digits.png (720p pixels).
static constexpr uint32_t DIGIT_CELL_W = 13;
// Badge animation step; also the heartbeat's tick once it's animating.
static constexpr uint64_t BADGE_FRAME_MSEC = 330;

static uint32_t _align(uint32_t p_v, uint32_t p_a) {
	return (p_v + p_a - 1) & ~(p_a - 1);
}

bool Deko3dStatusOverlay::_load(const char *p_path, OverlayImage &r_image) {
	const Vector<uint8_t> png = FileAccess::get_file_as_bytes(p_path);
	if (png.is_empty()) {
		return false;
	}
	Ref<Image> img;
	img.instantiate();
	if (img->load_png_from_buffer(png) != OK || img->is_empty()) {
		return false;
	}
	img->convert(Image::FORMAT_RGBA8);
	const uint32_t w = img->get_width(), h = img->get_height();

	DkImageLayoutMaker lm;
	dkImageLayoutMakerDefaults(&lm, device);
	lm.flags = DkImageFlags_Usage2DEngine;
	lm.format = DkImageFormat_RGBA8_Unorm;
	lm.dimensions[0] = w;
	lm.dimensions[1] = h;
	DkImageLayout layout;
	dkImageLayoutInitialize(&layout, &lm);

	DkMemBlockMaker mm;
	dkMemBlockMakerDefaults(&mm, device, _align((uint32_t)dkImageLayoutGetSize(&layout), DK_MEMBLOCK_ALIGNMENT));
	mm.flags = DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
	r_image.mem = dkMemBlockCreate(&mm);
	if (!r_image.mem) {
		return false;
	}
	dkImageInitialize(&r_image.image, &layout, r_image.mem, 0);

	// Upload through a CPU-visible staging block.
	const uint32_t bytes = w * h * 4;
	DkMemBlockMaker sm;
	dkMemBlockMakerDefaults(&sm, device, _align(bytes, DK_MEMBLOCK_ALIGNMENT));
	sm.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
	DkMemBlock staging = dkMemBlockCreate(&sm);
	if (!staging) {
		dkMemBlockDestroy(r_image.mem);
		r_image.mem = nullptr;
		return false;
	}
	memcpy(dkMemBlockGetCpuAddr(staging), img->get_data().ptr(), bytes);

	DkImageView view;
	dkImageViewDefaults(&view, &r_image.image);
	DkCopyBuf src = { dkMemBlockGetGpuAddr(staging), 0, 0 };
	DkImageRect rect = { 0, 0, 0, w, h, 1 };
	dkCmdBufCopyBufferToImage(cmdbuf, &src, &view, &rect, 0);
	_submit_and_wait();
	dkMemBlockDestroy(staging);

	r_image.width = w;
	r_image.height = h;
	r_image.valid = true;
	return true;
}

void Deko3dStatusOverlay::init(DkDevice p_device) {
	if (initialized) {
		return;
	}
	device = p_device;

	DkMemBlockMaker cm;
	dkMemBlockMakerDefaults(&cm, device, OVERLAY_CMD_MEM_SIZE);
	cm.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
	cmd_mem = dkMemBlockCreate(&cm);
	ERR_FAIL_NULL_MSG(cmd_mem, "deko3d overlay: command memory allocation failed.");
	DkCmdBufMaker cbm;
	dkCmdBufMakerDefaults(&cbm, device);
	cmdbuf = dkCmdBufCreate(&cbm);
	dkCmdBufAddMemory(cmdbuf, cmd_mem, 0, OVERLAY_CMD_MEM_SIZE);
	initialized = true;
}

void Deko3dStatusOverlay::set_target(DkQueue p_queue, DkSwapchain p_swapchain, const DkImage *const *p_images, uint32_t p_image_count, uint32_t p_width, uint32_t p_height, const int *p_acquired_slot) {
	queue = p_queue;
	swapchain = p_swapchain;
	image_count = MIN(p_image_count, 4u);
	for (uint32_t i = 0; i < image_count; i++) {
		images[i] = p_images[i];
	}
	width = p_width;
	height = p_height;
	acquired_slot = p_acquired_slot;
	last_presented_slot = -1;

	// Images need the queue (for their upload), so they load on the first target.
	if (!boot_image.valid && !badge_images[0].valid) {
		bool ok = _load("romfs:/deko3d/boot.png", boot_image);
		for (int i = 0; i < BADGE_FRAMES; i++) {
			ok = _load(vformat("romfs:/deko3d/badge_%d.png", i).utf8().get_data(), badge_images[i]) && ok;
		}
		ok = _load("romfs:/deko3d/digits.png", digits_image) && ok;
		if (!ok) {
			WARN_PRINT("deko3d overlay: romfs:/deko3d/boot.png or badge_0..2.png missing; no loading/compiling feedback.");
		}
		if (!heartbeat.is_started()) {
			exit_heartbeat.clear();
			heartbeat.start(_heartbeat_func, this);
		}
	}
}

void Deko3dStatusOverlay::clear_target() {
	queue = nullptr;
	swapchain = nullptr;
	image_count = 0;
	acquired_slot = nullptr;
	last_presented_slot = -1;
}

void Deko3dStatusOverlay::_submit_and_wait() {
	DkCmdList list = dkCmdBufFinishList(cmdbuf);
	dkQueueSubmitCommands(queue, list);
	dkQueueWaitIdle(queue); // Rare (boot, compiles): keep it simple, then reuse the memory.
	dkCmdBufClear(cmdbuf);
	dkCmdBufAddMemory(cmdbuf, cmd_mem, 0, OVERLAY_CMD_MEM_SIZE);
}

void Deko3dStatusOverlay::_blit(const DkImage *p_src, uint32_t p_src_w, uint32_t p_src_h, const DkImage *p_dst, uint32_t p_x, uint32_t p_y, uint32_t p_w, uint32_t p_h, uint32_t p_src_x) {
	DkImageView src_view, dst_view;
	dkImageViewDefaults(&src_view, p_src);
	dkImageViewDefaults(&dst_view, p_dst);
	DkImageRect src_rect = { p_src_x, 0, 0, p_src_w, p_src_h, 1 };
	DkImageRect dst_rect = { p_x, p_y, 0, p_w, p_h, 1 };
	dkCmdBufBlitImage(cmdbuf, &src_view, &src_rect, &dst_view, &dst_rect, DkBlitFlag_FilterLinear | DkBlitFlag_ModeBlit, 0);
}

void Deko3dStatusOverlay::_record_badge(const DkImage *p_dst) {
	const OverlayImage &badge_image = badge_images[(OS::get_singleton()->get_ticks_msec() / BADGE_FRAME_MSEC) % BADGE_FRAMES];
	if (!badge_image.valid) {
		return;
	}
	// Badge drawn at 720p size, scaled with the output; bottom-right corner.
	const uint32_t bw = badge_image.width * height / 720, bh = badge_image.height * height / 720;
	const uint32_t margin = 24 * height / 720;
	if (bw + margin > width || bh + margin > height) {
		return;
	}
	const uint32_t bx = width - bw - margin, by = height - bh - margin;
	_blit(&badge_image.image, badge_image.width, badge_image.height, p_dst, bx, by, bw, bh);

	// "done / queued", right-aligned in the badge, from the digit strip.
	const uint32_t queued = s_progress_queued.get();
	if (!digits_image.valid || queued == 0) {
		return;
	}
	static const char cells[] = "0123456789/ ";
	const uint32_t cell = DIGIT_CELL_W;
	const uint32_t cell_dst_w = cell * height / 720;
	const String text = vformat("%d / %d", MIN(s_progress_done.get(), queued), queued);
	const uint32_t right = bx + bw - (14 * height / 720);
	uint32_t x = right - (uint32_t)text.length() * cell_dst_w;
	for (int i = 0; i < text.length(); i++, x += cell_dst_w) {
		const char *c = strchr(cells, (char)text[i]);
		if (!c || !*c) {
			continue;
		}
		_blit(&digits_image.image, cell, digits_image.height, p_dst, x, by, cell_dst_w, bh, (uint32_t)(c - cells) * cell);
	}
}

void Deko3dStatusOverlay::present_boot() {
	if (boot_shown || !queue || !swapchain || !boot_image.valid) {
		return;
	}
	boot_shown = true;
	const int slot = dkQueueAcquireImage(queue, swapchain);
	if (slot < 0 || slot >= (int)image_count) {
		return;
	}
	_blit(&boot_image.image, boot_image.width, boot_image.height, images[slot], 0, 0, width, height);
	_submit_and_wait();
	dkQueuePresentImage(queue, swapchain, slot);
	note_present(slot);
}

void Deko3dStatusOverlay::decorate_frame(int p_slot) {
	if (!queue || p_slot < 0 || p_slot >= (int)image_count || !deko3d_shader_compile_active()) {
		return;
	}
	// The frame's own commands were submitted before this: finish them first.
	dkCmdBufBarrier(cmdbuf, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
	_record_badge(images[p_slot]);
	_submit_and_wait();
}

void Deko3dStatusOverlay::note_present(int p_slot) {
	last_presented_slot = p_slot;
	last_present_msec.set(OS::get_singleton()->get_ticks_msec());
	last_present_by_heartbeat.clear(); // Set again by the heartbeat after its own present.
}

// The engine is blocked on a compile and presents nothing: repeat the last
// frame with the badge on top, so the screen shows that it's working.
void Deko3dStatusOverlay::_heartbeat_tick() {
	if (!deko3d_shader_compile_active()) {
		return;
	}
	// Take over after the engine has been quiet for a while; once presenting
	// ourselves, keep stepping the dot animation.
	const uint64_t quiet = OS::get_singleton()->get_ticks_msec() - last_present_msec.get();
	if (quiet < (last_present_by_heartbeat.is_set() ? BADGE_FRAME_MSEC - 30 : HEARTBEAT_IDLE_MSEC)) {
		return;
	}
	if (!queue_mutex.try_lock()) {
		return; // The engine is submitting/presenting right now.
	}
	// Only while the engine holds no swap chain image: acquiring another one now
	// could wait on the image it holds.
	if (queue && swapchain && acquired_slot && *acquired_slot < 0) {
		const int slot = dkQueueAcquireImage(queue, swapchain);
		if (slot >= 0 && slot < (int)image_count) {
			if (last_presented_slot >= 0 && last_presented_slot != slot) {
				_blit(images[last_presented_slot], width, height, images[slot], 0, 0, width, height);
				dkCmdBufBarrier(cmdbuf, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
			}
			_record_badge(images[slot]);
			_submit_and_wait();
			dkQueuePresentImage(queue, swapchain, slot);
			note_present(slot);
			last_present_by_heartbeat.set();
		}
	}
	queue_mutex.unlock();
}

void Deko3dStatusOverlay::_heartbeat_func(void *p_self) {
	Deko3dStatusOverlay *self = (Deko3dStatusOverlay *)p_self;
	while (!self->exit_heartbeat.is_set()) {
		self->_heartbeat_tick();
		OS::get_singleton()->delay_usec(BADGE_FRAME_MSEC * 1000);
	}
}

void Deko3dStatusOverlay::finish() {
	if (heartbeat.is_started()) {
		exit_heartbeat.set();
		heartbeat.wait_to_finish();
	}
	if (!initialized) {
		return;
	}
	if (queue) {
		dkQueueWaitIdle(queue);
	}
	OverlayImage *all[] = { &boot_image, &badge_images[0], &badge_images[1], &badge_images[2], &digits_image };
	static_assert(BADGE_FRAMES == 3, "update the list above");
	for (OverlayImage *img : all) {
		if (img->mem) {
			dkMemBlockDestroy(img->mem);
			img->mem = nullptr;
		}
		img->valid = false;
	}
	if (cmdbuf) {
		dkCmdBufDestroy(cmdbuf);
		cmdbuf = nullptr;
	}
	if (cmd_mem) {
		dkMemBlockDestroy(cmd_mem);
		cmd_mem = nullptr;
	}
	clear_target();
	initialized = false;
}
