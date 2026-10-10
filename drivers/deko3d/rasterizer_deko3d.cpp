/**************************************************************************/
/*  rasterizer_deko3d.cpp                                                 */
/**************************************************************************/

#ifdef DEKO3D_ENABLED

#include "rasterizer_deko3d.h"

#include "core/os/os.h"
#include "core/project_settings.h"
#include "core/print_string.h"
#include "core/variant.h"

bool switch_use_deko3d = false;

static Rasterizer *_create_deko3d() {
	return memnew(RasterizerDeko3d);
}

void RasterizerDeko3d::make_current() {
	_create_func = _create_deko3d;
}

void RasterizerDeko3d::initialize() {
	const Size2 size = OS::get_singleton()->get_window_size();
	Error err = context.initialize(MAX(1, (int)size.width), MAX(1, (int)size.height));
	ERR_FAIL_COND_MSG(err != OK, "deko3d: device initialization failed.");
	storage.initialize(&context);
	canvas.initialize(&storage, &context);
	scene.initialize(&storage, &context, &canvas);
	initialized = true;
}

void RasterizerDeko3d::begin_frame(double frame_step) {
	ERR_FAIL_COND(!initialized);
	time_total += frame_step * time_scale;
	// Same rollover as GLES3 (keeps TIME precise in shaders).
	double time_roll_over = GLOBAL_GET("rendering/limits/time/time_rollover_secs");
	time_total = Math::fmod(time_total, time_roll_over);
	storage.frame_time = time_total;
	context.begin_frame();
	canvas.set_target(nullptr);
}

void RasterizerDeko3d::set_current_render_target(RID p_render_target) {
	RasterizerStorageDeko3d::RenderTarget *rt = nullptr;
	if (p_render_target.is_valid()) {
		rt = storage.render_target_owner.getornull(p_render_target);
		ERR_FAIL_COND(!rt);
	}
	canvas.set_target(rt);
}

void RasterizerDeko3d::restore_render_target(bool p_3d_was_drawn) {
	// The canvas keeps drawing to the current target; nothing to rebind.
}

void RasterizerDeko3d::clear_render_target(const Color &p_color) {
	storage.frame_clear_color = p_color; // The 3D background uses it (ENV_BG_CLEAR_COLOR).
	canvas.request_clear(p_color);
}

void RasterizerDeko3d::blit_render_target_to_screen(RID p_render_target, const Rect2 &p_screen_rect, int p_screen) {
	RasterizerStorageDeko3d::RenderTarget *rt = storage.render_target_owner.getornull(p_render_target);
	ERR_FAIL_COND(!rt);
	RasterizerStorageDeko3d::Texture *tex = storage.texture_owner_dk.getornull(rt->texture);
	if (!tex || !tex->active) {
		return;
	}
	if (canvas.current_rt) {
		canvas.set_target(nullptr);
	}
	// GL-style (bottom-up) render targets are flipped back to upright here, which
	// is what glBlitFramebuffer to the bottom-up GL backbuffer amounts to.
	canvas.draw_texture_rect(tex, p_screen_rect, RasterizerStorageDeko3d::render_target_is_gl_flipped(rt));
}

void RasterizerDeko3d::end_frame(bool p_swap_buffers) {
	if (!context.is_in_frame()) {
		return;
	}
	canvas.finish_target();
	context.end_frame(p_swap_buffers);
}

void RasterizerDeko3d::set_boot_image(const Ref<Image> &p_image, const Color &p_color, bool p_scale, bool p_use_filter) {
	if (p_image.is_null() || p_image->empty() || !initialized) {
		return;
	}

	RID texture = storage.texture_create();
	storage.texture_allocate(texture, p_image->get_width(), p_image->get_height(), 0, p_image->get_format(), VS::TEXTURE_TYPE_2D, p_use_filter ? (uint32_t)VS::TEXTURE_FLAG_FILTER : 0);
	storage.texture_set_data(texture, p_image);

	const int window_w = context.get_width();
	const int window_h = context.get_height();
	Rect2 imgrect(0, 0, p_image->get_width(), p_image->get_height());
	Rect2 screenrect;
	if (p_scale) {
		if (window_w > window_h) {
			screenrect.size.y = window_h;
			screenrect.size.x = imgrect.size.x * window_h / imgrect.size.y;
			screenrect.position.x = (window_w - screenrect.size.x) / 2;
		} else {
			screenrect.size.x = window_w;
			screenrect.size.y = imgrect.size.y * window_w / imgrect.size.x;
			screenrect.position.y = (window_h - screenrect.size.y) / 2;
		}
	} else {
		screenrect = imgrect;
		screenrect.position += ((Size2(window_w, window_h) - screenrect.size) / 2.0).floor();
	}

	RasterizerStorageDeko3d::Texture *tex_dbg = storage.get_texture(texture);
	// (Godot 3's vformat takes at most 5 arguments.)
	print_line(vformat("deko3d: boot image %dx%d fmt %d -> rect %s", p_image->get_width(), p_image->get_height(), (int)p_image->get_format(), screenrect));
	print_line(vformat("deko3d: boot bg %s, texture %s, canvas shaders %s", p_color, tex_dbg ? "ok" : "MISSING", canvas.shaders_ok ? "ok" : "FAILED"));

	context.begin_frame();
	canvas.set_target(nullptr);
	canvas.request_clear(p_color);
	canvas.draw_texture_rect(storage.get_texture(texture), screenrect, false);
	end_frame(true);

	storage.free(texture);
}

void RasterizerDeko3d::finalize() {
	if (!initialized) {
		return;
	}
	scene.finalize();
	canvas.finalize();
	storage.finalize();
	context.finalize();
	initialized = false;
}

RasterizerDeko3d::RasterizerDeko3d() {
}

RasterizerDeko3d::~RasterizerDeko3d() {
	finalize();
}

#endif // DEKO3D_ENABLED
