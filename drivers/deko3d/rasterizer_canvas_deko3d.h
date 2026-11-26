/**************************************************************************/
/*  rasterizer_canvas_deko3d.h                                            */
/**************************************************************************/
/* Stage 2a canvas: rects, nine-patches, polygons, primitives, lines,     */
/* circles; built on the CPU into one vertex stream, batched by texture/  */
/* sampler/scissor. Custom shaders, lights, materials: later stages.      */
/**************************************************************************/

#ifndef RASTERIZER_CANVAS_DEKO3D_H
#define RASTERIZER_CANVAS_DEKO3D_H

#ifdef DEKO3D_ENABLED

#include "rasterizer_storage_deko3d.h"

class RasterizerCanvasDeko3d : public RasterizerCanvasDummy {
public:
	struct Vertex {
		float x, y;
		float u, v;
		float r, g, b, a;
	};

	RasterizerStorageDeko3d *storage = nullptr;
	Deko3dContext *ctx = nullptr;

	// --- Current target (set by the rasterizer) ---
	RasterizerStorageDeko3d::RenderTarget *current_rt = nullptr; // nullptr = screen.
	bool target_bound = false; // Render target bound on the command buffer.
	bool clear_pending = false;
	Color clear_color;
	int target_width = 0;
	int target_height = 0;
	bool target_flipped = false; // Stored bottom-up (GL style), see render_target_is_gl_flipped.

	// --- Pipeline ---
	bool shaders_ok = false;
	dk::Shader vertex_shader;
	dk::Shader fragment_shader;
	Deko3dAlloc vertex_code;
	Deko3dAlloc fragment_code;

	// --- 2D lights (light pass over default-shader items) ---
	bool light_shaders_ok = false;
	dk::Shader light_vertex_shader;
	dk::Shader light_fragment_shader;
	Deko3dAlloc light_vertex_code;
	Deko3dAlloc light_fragment_code;
	Light *light_pass = nullptr; // Set while an item is redrawn for a light.
	Light *cur_light = nullptr; // Light of the bound pipeline.

	// --- Pipeline state (default shader, or a material's custom shader) ---
	typedef RasterizerStorageDeko3d::Shader Shader;
	typedef RasterizerStorageDeko3d::Material Material;
	float proj[4] = { 1, 1, 0, 0 }; // canvas pixels -> clip: ndc = pos * proj.xy + proj.zw
	DkGpuAddr default_ubo = 0;
	bool pipeline_valid = false; // Forces a rebind after a target (re)bind.
	Shader *cur_shader = nullptr; // nullptr = default canvas shader.
	Material *cur_material = nullptr;
	int cur_blend = -1;
	// Custom-shader per-draw state (vertices stay in item-local space).
	Transform2D custom_modelview;
	Transform2D custom_extra;
	Color custom_modulate;
	Vector2 batch_texpixel_size = Vector2(1, 1);
	bool screen_copied = false;

	void _apply_pipeline(Shader *p_shader, Material *p_material);
	void _set_blend(int p_mode);
	void _copy_screen(); // Back buffer for SCREEN_TEXTURE / BackBufferCopy.

	// --- Batch ---
	LocalVector<Vertex> verts;
	DkResHandle batch_texture = 0;
	bool batch_scissor_on = false;
	Rect2i batch_scissor;
	bool scissor_on = false;
	Rect2i scissor;

	void set_target(RasterizerStorageDeko3d::RenderTarget *p_rt);
	void request_clear(const Color &p_color);
	void ensure_target();
	void finish_target(); // Flush + apply a still-pending clear.

	void flush();
	void _bind_texture(RasterizerStorageDeko3d::Texture *p_tex, bool p_force_repeat = false);
	void _set_scissor(bool p_enable, const Rect2 &p_rect);
	void _push(const Transform2D &p_xf, const Vector2 &p_pos, const Vector2 &p_uv, const Color &p_color);
	void _push_quad(const Transform2D &p_xf, const Vector2 p_pos[4], const Vector2 p_uv[4], const Color &p_color);
	void _push_line(const Transform2D &p_xf, const Vector2 &p_from, const Vector2 &p_to, float p_width, const Color &p_color);
	void _render_item(Item *p_item, const Color &p_modulate);

	// Draws a texture (e.g. a render target) into a screen rect of the current target.
	void draw_texture_rect(RasterizerStorageDeko3d::Texture *p_tex, const Rect2 &p_rect, bool p_flip_v);

	/* RasterizerCanvas */
	void canvas_begin();
	void canvas_end();
	void canvas_render_items(Item *p_item_list, int p_z, const Color &p_modulate, Light *p_light, const Transform2D &p_base_transform);
	void reset_canvas();
	void draw_window_margins(int *p_margins, RID *p_margin_textures) {}

	void initialize(RasterizerStorageDeko3d *p_storage, Deko3dContext *p_ctx);
	void finalize();
};

#endif // DEKO3D_ENABLED

#endif // RASTERIZER_CANVAS_DEKO3D_H
