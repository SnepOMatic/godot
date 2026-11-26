/**************************************************************************/
/*  rasterizer_canvas_deko3d.cpp                                          */
/**************************************************************************/

#ifdef DEKO3D_ENABLED

#include "rasterizer_canvas_deko3d.h"

#include "core/math/math_funcs.h"

#include <stddef.h>
#include "core/print_string.h"
#include "core/variant.h"

static const uint32_t MAX_BATCH_VERTICES = 65536;
static const uint32_t UBO_SIZE = 256;

static const char *CANVAS_VS = R"(#version 460
layout(location = 0) in vec2 a_pos;
layout(location = 1) in vec2 a_uv;
layout(location = 2) in vec4 a_color;
layout(std140, binding = 0) uniform CanvasData {
	vec4 proj; // ndc = pos * proj.xy + proj.zw
};
layout(location = 0) out vec2 v_uv;
layout(location = 1) out vec4 v_color;
void main() {
	gl_Position = vec4(a_pos * proj.xy + proj.zw, 0.0, 1.0);
	v_uv = a_uv;
	v_color = a_color;
}
)";

static const char *CANVAS_FS = R"(#version 460
layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_color;
layout(binding = 0) uniform sampler2D u_texture;
layout(location = 0) out vec4 out_color;
void main() {
	out_color = texture(u_texture, v_uv) * v_color;
}
)";

// 2D light pass (GLES3 canvas.glsl USE_LIGHTING, minus normal maps/shadows):
// the item is drawn again per Light2D, its color multiplied by the light
// texture * color, blended by the light's mode. Outside the light texture the
// item is hidden, except in mask mode (light_params.x = 1).
static const char *CANVAS_LIGHT_VS = R"(#version 460
layout(location = 0) in vec2 a_pos;
layout(location = 1) in vec2 a_uv;
layout(location = 2) in vec4 a_color;
layout(std140, binding = 0) uniform CanvasData {
	vec4 proj; // ndc = pos * proj.xy + proj.zw
};
layout(std140, binding = 1) uniform LightData {
	mat4 light_matrix; // canvas -> light texture UV
	vec4 light_color; // color * energy
	vec4 light_params; // x: alpha outside the light texture (1 = mask mode)
};
layout(location = 0) out vec2 v_uv;
layout(location = 1) out vec4 v_color;
layout(location = 2) out vec2 v_light_uv;
void main() {
	gl_Position = vec4(a_pos * proj.xy + proj.zw, 0.0, 1.0);
	v_uv = a_uv;
	v_color = a_color;
	v_light_uv = (light_matrix * vec4(a_pos, 0.0, 1.0)).xy;
}
)";

static const char *CANVAS_LIGHT_FS = R"(#version 460
layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_color;
layout(location = 2) in vec2 v_light_uv;
layout(std140, binding = 1) uniform LightData {
	mat4 light_matrix;
	vec4 light_color;
	vec4 light_params;
};
layout(binding = 0) uniform sampler2D u_texture;
layout(binding = 1) uniform sampler2D light_texture;
layout(location = 0) out vec4 out_color;
void main() {
	vec4 color = texture(u_texture, v_uv) * v_color;
	if (any(lessThan(v_light_uv, vec2(0.0))) || any(greaterThanEqual(v_light_uv, vec2(1.0)))) {
		color.a *= light_params.x;
	} else {
		color *= texture(light_texture, v_light_uv) * light_color;
	}
	out_color = color;
}
)";

/* ---------------------------------------------------------------------- */
/* Targets                                                                */
/* ---------------------------------------------------------------------- */

void RasterizerCanvasDeko3d::set_target(RasterizerStorageDeko3d::RenderTarget *p_rt) {
	finish_target();
	current_rt = p_rt;
	target_bound = false;
	clear_pending = false;
	if (p_rt) {
		target_width = p_rt->width;
		target_height = p_rt->height;
		target_flipped = RasterizerStorageDeko3d::render_target_is_gl_flipped(p_rt);
	} else {
		target_width = ctx->get_width();
		target_height = ctx->get_height();
		target_flipped = false;
	}
}

void RasterizerCanvasDeko3d::request_clear(const Color &p_color) {
	clear_pending = true;
	clear_color = p_color;
	if (target_bound) {
		// Already drawing to it (rare): clear now.
		flush();
		ctx->cmd().setScissors(0, { { 0, 0, (uint32_t)target_width, (uint32_t)target_height } });
		const bool transparent = current_rt && current_rt->flags[RasterizerStorage::RENDER_TARGET_TRANSPARENT];
		ctx->cmd().clearColor(0, DkColorMask_RGBA, clear_color.r, clear_color.g, clear_color.b, transparent ? clear_color.a : 1.0f);
		clear_pending = false;
		scissor_on = false;
	}
}

void RasterizerCanvasDeko3d::finish_target() {
	if (clear_pending && !target_bound) {
		ensure_target(); // Applies the clear.
	}
	flush();
}

void RasterizerCanvasDeko3d::ensure_target() {
	if (target_bound || !ctx->is_in_frame()) {
		return;
	}
	dk::CmdBuf &cmd = ctx->cmd();

	DkImage const *image = nullptr;
	if (current_rt) {
		RasterizerStorageDeko3d::Texture *t = storage->texture_owner_dk.getornull(current_rt->texture);
		if (!t || !t->active) {
			return;
		}
		image = &t->image;
		current_rt->used_in_frame = true;
	} else {
		image = &ctx->acquire_screen();
	}

	// Make previous targets' writes visible to texture reads in this one.
	dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Shader | DkInvalidateFlags_L2Cache);

	DkImageView view;
	dkImageViewDefaults(&view, image);
	const DkImageView *views[1] = { &view };
	dkCmdBufBindRenderTargets(cmd, views, 1, nullptr);

	DkViewport vp = { 0.0f, 0.0f, (float)target_width, (float)target_height, 0.0f, 1.0f };
	dkCmdBufSetViewports(cmd, 0, &vp, 1);
	DkScissor sc = { 0, 0, (uint32_t)target_width, (uint32_t)target_height };
	dkCmdBufSetScissors(cmd, 0, &sc, 1);
	scissor_on = false;

	const bool transparent = current_rt && current_rt->flags[RasterizerStorage::RENDER_TARGET_TRANSPARENT];
	if (clear_pending) {
		cmd.clearColor(0, DkColorMask_RGBA, clear_color.r, clear_color.g, clear_color.b, transparent ? clear_color.a : 1.0f);
		clear_pending = false;
	}

	if (shaders_ok) {
		dk::RasterizerState rs;
		rs.setCullMode(DkFace_None);
		dkCmdBufBindRasterizerState(cmd, &rs);

		dk::ColorWriteState cws;
		// Opaque render targets keep alpha = 1 (like GLES3's glColorMask), so a
		// viewport texture sampled later isn't see-through.
		cws.setMask(0, (current_rt && !transparent) ? (DkColorMask_R | DkColorMask_G | DkColorMask_B) : DkColorMask_RGBA);
		dkCmdBufBindColorWriteState(cmd, &cws);

		dk::DepthStencilState ds;
		ds.setDepthTestEnable(false);
		ds.setDepthWriteEnable(false);
		dkCmdBufBindDepthStencilState(cmd, &ds);

		DkVtxAttribState attribs[3] = {};
		attribs[0].bufferId = 0;
		attribs[0].isFixed = 0;
		attribs[0].offset = offsetof(Vertex, x);
		attribs[0].size = DkVtxAttribSize_2x32;
		attribs[0].type = DkVtxAttribType_Float;
		attribs[1].bufferId = 0;
		attribs[1].isFixed = 0;
		attribs[1].offset = offsetof(Vertex, u);
		attribs[1].size = DkVtxAttribSize_2x32;
		attribs[1].type = DkVtxAttribType_Float;
		attribs[2].bufferId = 0;
		attribs[2].isFixed = 0;
		attribs[2].offset = offsetof(Vertex, r);
		attribs[2].size = DkVtxAttribSize_4x32;
		attribs[2].type = DkVtxAttribType_Float;
		dkCmdBufBindVtxAttribState(cmd, attribs, 3);
		DkVtxBufferState vb = {};
		vb.stride = sizeof(Vertex);
		vb.divisor = 0;
		dkCmdBufBindVtxBufferState(cmd, &vb, 1);

		// Canvas pixels -> clip space. Canvas row 0 goes to framebuffer row 0
		// unless the target is stored bottom-up (GL-style viewport texture).
		const bool top_is_row0 = !target_flipped;
		const float ndc_top = (top_is_row0 == (DEKO3D_NDC_POS_Y_IS_ROW0 != 0)) ? 1.0f : -1.0f;
		proj[0] = 2.0f / target_width;
		proj[1] = -2.0f * ndc_top / target_height;
		proj[2] = -1.0f;
		proj[3] = ndc_top;
		void *cpu = nullptr;
		default_ubo = ctx->ring_alloc(UBO_SIZE, DK_UNIFORM_BUF_ALIGNMENT, &cpu);
		if (cpu) {
			memcpy(cpu, proj, sizeof(proj));
		}
	}

	target_bound = true;
	pipeline_valid = false;
	cur_shader = nullptr;
	cur_material = nullptr;
	cur_blend = -1;
	_apply_pipeline(nullptr, nullptr);
	batch_texture = 0;
}

/* ---------------------------------------------------------------------- */
/* Pipelines (default / custom shader), blend modes, back buffer          */
/* ---------------------------------------------------------------------- */

void RasterizerCanvasDeko3d::_set_blend(int p_mode) {
	if (p_mode == cur_blend) {
		return;
	}
	cur_blend = p_mode;
	dk::CmdBuf &cmd = ctx->cmd();

	dk::ColorState cs;
	cs.setBlendEnable(0, p_mode != Shader::BLEND_DISABLED);
	dkCmdBufBindColorState(cmd, &cs);

	// Same equations as RasterizerCanvasGLES3.
	dk::BlendState bs;
	bs.setColorBlendOp(DkBlendOp_Add);
	bs.setAlphaBlendOp(DkBlendOp_Add);
	switch (p_mode) {
		case Shader::BLEND_ADD:
			bs.setSrcColorBlendFactor(DkBlendFactor_SrcAlpha);
			bs.setDstColorBlendFactor(DkBlendFactor_One);
			bs.setSrcAlphaBlendFactor(DkBlendFactor_SrcAlpha);
			bs.setDstAlphaBlendFactor(DkBlendFactor_One);
			break;
		case Shader::BLEND_SUB:
			bs.setColorBlendOp(DkBlendOp_RevSub);
			bs.setAlphaBlendOp(DkBlendOp_RevSub);
			bs.setSrcColorBlendFactor(DkBlendFactor_SrcAlpha);
			bs.setDstColorBlendFactor(DkBlendFactor_One);
			bs.setSrcAlphaBlendFactor(DkBlendFactor_SrcAlpha);
			bs.setDstAlphaBlendFactor(DkBlendFactor_One);
			break;
		case Shader::BLEND_MUL:
			bs.setSrcColorBlendFactor(DkBlendFactor_DstColor);
			bs.setDstColorBlendFactor(DkBlendFactor_Zero);
			bs.setSrcAlphaBlendFactor(DkBlendFactor_DstAlpha);
			bs.setDstAlphaBlendFactor(DkBlendFactor_Zero);
			break;
		case Shader::BLEND_PMALPHA:
			bs.setSrcColorBlendFactor(DkBlendFactor_One);
			bs.setDstColorBlendFactor(DkBlendFactor_InvSrcAlpha);
			bs.setSrcAlphaBlendFactor(DkBlendFactor_One);
			bs.setDstAlphaBlendFactor(DkBlendFactor_InvSrcAlpha);
			break;
		case Shader::BLEND_MIX:
		default:
			bs.setSrcColorBlendFactor(DkBlendFactor_SrcAlpha);
			bs.setDstColorBlendFactor(DkBlendFactor_InvSrcAlpha);
			bs.setSrcAlphaBlendFactor(DkBlendFactor_One);
			bs.setDstAlphaBlendFactor(DkBlendFactor_InvSrcAlpha);
			break;
	}
	dkCmdBufBindBlendStates(cmd, 0, &bs, 1);
}

void RasterizerCanvasDeko3d::_apply_pipeline(Shader *p_shader, Material *p_material) {
	if (pipeline_valid && p_shader == cur_shader && p_material == cur_material && light_pass == cur_light) {
		return;
	}
	flush();
	if (!target_bound || !shaders_ok) {
		return;
	}
	dk::CmdBuf &cmd = ctx->cmd();
	cur_shader = p_shader;
	cur_material = p_material;
	cur_light = light_pass;
	pipeline_valid = true;
	batch_texture = 0; // Rebind TEXTURE for the new pipeline.

	if (!p_shader && light_pass && light_shaders_ok) {
		const DkShader *shaders[2] = { &light_vertex_shader, &light_fragment_shader };
		dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, shaders, 2);
		dkCmdBufBindUniformBuffer(cmd, DkStage_Vertex, 0, default_ubo, UBO_SIZE);

		// LightData: canvas -> light UV matrix, color * energy, outside alpha.
		void *cpu = nullptr;
		DkGpuAddr addr = ctx->ring_alloc(UBO_SIZE, DK_UNIFORM_BUF_ALIGNMENT, &cpu);
		if (cpu) {
			float *u = (float *)cpu;
			memset(u, 0, UBO_SIZE);
			const Transform2D &m = light_pass->light_shader_xform;
			u[0] = m.elements[0][0];
			u[1] = m.elements[0][1];
			u[4] = m.elements[1][0];
			u[5] = m.elements[1][1];
			u[10] = 1.0f;
			u[12] = m.elements[2][0];
			u[13] = m.elements[2][1];
			u[15] = 1.0f;
			for (int i = 0; i < 4; i++) {
				u[16 + i] = light_pass->color[i] * light_pass->energy;
			}
			u[20] = light_pass->mode == VS::CANVAS_LIGHT_MODE_MASK ? 1.0f : 0.0f;
			dkCmdBufBindUniformBuffer(cmd, DkStage_Vertex, 1, addr, UBO_SIZE);
			dkCmdBufBindUniformBuffer(cmd, DkStage_Fragment, 1, addr, UBO_SIZE);
		}
		ctx->flush_descriptors();
		RasterizerStorageDeko3d::Texture *lt = storage->get_texture(light_pass->texture);
		if (!lt) {
			lt = storage->get_texture(storage->white_texture);
		}
		const DkResHandle lh = dkMakeTextureHandle(lt ? lt->image_slot : 0, ctx->sampler_slot(Deko3dContext::SAMPLER_FILTER));
		dkCmdBufBindTextures(cmd, DkStage_Fragment, 1, &lh, 1);

		switch (light_pass->mode) {
			case VS::CANVAS_LIGHT_MODE_ADD:
				_set_blend(Shader::BLEND_ADD);
				break;
			case VS::CANVAS_LIGHT_MODE_SUB:
				_set_blend(Shader::BLEND_SUB);
				break;
			default: // MIX, MASK
				_set_blend(Shader::BLEND_MIX);
				break;
		}
		return;
	}

	if (!p_shader) {
		const DkShader *shaders[2] = { &vertex_shader, &fragment_shader };
		dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, shaders, 2);
		dkCmdBufBindUniformBuffer(cmd, DkStage_Vertex, 0, default_ubo, UBO_SIZE);
		_set_blend(Shader::BLEND_MIX);
		return;
	}

	const DkShader *shaders[2] = { &p_shader->vertex, &p_shader->fragment };
	dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, shaders, 2);
	_set_blend(p_shader->blend_mode);
	ctx->flush_descriptors();

	static const DkStage stages[2] = { DkStage_Vertex, DkStage_Fragment };

	// Material uniforms.
	if (p_material && p_material->ubo.size()) {
		const uint32_t size = (p_material->ubo.size() + 15) & ~15u;
		void *cpu = nullptr;
		DkGpuAddr addr = ctx->ring_alloc(size, DK_UNIFORM_BUF_ALIGNMENT, &cpu);
		if (cpu) {
			memset(cpu, 0, size);
			memcpy(cpu, p_material->ubo.ptr(), p_material->ubo.size());
			for (int s = 0; s < 2; s++) {
				dkCmdBufBindUniformBuffer(cmd, stages[s], DEKO3D_CANVAS_UBO_MATERIAL, addr, size);
			}
		}
	}

	// NORMAL_TEXTURE (flat), SCREEN_TEXTURE (back buffer or white), material samplers.
	DkResHandle handles[2 + DEKO3D_CANVAS_MAX_MATERIAL_TEXTURES];
	uint32_t count = 0;
	RasterizerStorageDeko3d::Texture *flat = storage->get_texture(storage->normal_texture);
	handles[count++] = dkMakeTextureHandle(flat ? flat->image_slot : 0, ctx->sampler_slot(0));
	RasterizerStorageDeko3d::Texture *screen = nullptr;
	if (current_rt && current_rt->backbuffer.is_valid()) {
		screen = storage->get_texture(current_rt->backbuffer);
	}
	if (!screen) {
		screen = storage->get_texture(storage->white_texture);
	}
	handles[count++] = dkMakeTextureHandle(screen ? screen->image_slot : 0, ctx->sampler_slot(Deko3dContext::SAMPLER_FILTER | Deko3dContext::SAMPLER_MIPMAPS));
	if (p_material) {
		for (int i = 0; i < p_material->textures.size() && i < DEKO3D_CANVAS_MAX_MATERIAL_TEXTURES; i++) {
			RasterizerStorageDeko3d::Texture *t = storage->get_texture(p_material->textures[i]);
			if (!t) {
				t = storage->get_texture(storage->white_texture);
			}
			if (t && t->render_target) {
				t->render_target->used_in_frame = true;
			}
			handles[count++] = dkMakeTextureHandle(t ? t->image_slot : 0, ctx->sampler_slot(t ? storage->texture_sampler_bits(t) : 0));
		}
	}
	for (int s = 0; s < 2; s++) {
		dkCmdBufBindTextures(cmd, stages[s], DEKO3D_CANVAS_TEX_NORMAL, handles, count);
	}
}

void RasterizerCanvasDeko3d::_copy_screen() {
	screen_copied = true;
	if (!current_rt || !target_bound) {
		return; // Drawing straight to the screen: no back buffer (GL behaves the same).
	}
	RasterizerStorageDeko3d::Texture *src = storage->texture_owner_dk.getornull(current_rt->texture);
	RasterizerStorageDeko3d::Texture *bb = storage->render_target_get_backbuffer(current_rt);
	if (!src || !src->active || !bb) {
		return;
	}
	flush();
	dk::CmdBuf &cmd = ctx->cmd();
	dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Shader | DkInvalidateFlags_L2Cache);

	// Mip 0: straight copy (same layout as the target, so SCREEN_UV from
	// gl_FragCoord lines up exactly as in GLES3). Then a linear-filtered chain
	// for textureLod() blurs.
	{
		dk::ImageView sv{ src->image };
		dk::ImageView dv{ bb->image };
		DkImageRect r = { 0, 0, 0, (uint32_t)bb->alloc_width, (uint32_t)bb->alloc_height, 1 };
		dkCmdBufBlitImage(cmd, &sv, &r, &dv, &r, 0, 0);
	}
	for (int level = 1; level < bb->mipmaps; level++) {
		dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Shader | DkInvalidateFlags_L2Cache);
		dk::ImageView sv{ bb->image };
		sv.setMipLevels(level - 1);
		dk::ImageView dv{ bb->image };
		dv.setMipLevels(level);
		DkImageRect sr = { 0, 0, 0, (uint32_t)MAX(1, bb->alloc_width >> (level - 1)), (uint32_t)MAX(1, bb->alloc_height >> (level - 1)), 1 };
		DkImageRect dr = { 0, 0, 0, (uint32_t)MAX(1, bb->alloc_width >> level), (uint32_t)MAX(1, bb->alloc_height >> level), 1 };
		dkCmdBufBlitImage(cmd, &sv, &sr, &dv, &dr, DkBlitFlag_FilterLinear, 0);
	}

	// Rebind the target and pipeline state from scratch (barrier included).
	const bool sc_on = scissor_on;
	const Rect2i sc = scissor;
	target_bound = false;
	ensure_target();
	if (sc_on) {
		_set_scissor(true, Rect2(sc.position, sc.size));
	}
}

/* ---------------------------------------------------------------------- */
/* Batching                                                               */
/* ---------------------------------------------------------------------- */

void RasterizerCanvasDeko3d::flush() {
	if (verts.empty()) {
		return;
	}
	if (!target_bound || !shaders_ok || batch_texture == 0) {
		verts.clear();
		return;
	}
	dk::CmdBuf &cmd = ctx->cmd();
	ctx->flush_descriptors();

	const uint32_t bytes = verts.size() * sizeof(Vertex);
	void *cpu = nullptr;
	DkGpuAddr addr = ctx->ring_alloc(bytes, 16, &cpu);
	if (!cpu) {
		verts.clear();
		return;
	}
	memcpy(cpu, verts.ptr(), bytes);
	dkCmdBufBindVtxBuffer(cmd, 0, addr, bytes);
	if (cur_shader) {
		// Per-draw CanvasItemData for the custom shader.
		void *ucpu = nullptr;
		DkGpuAddr uaddr = ctx->ring_alloc(UBO_SIZE, DK_UNIFORM_BUF_ALIGNMENT, &ucpu);
		if (!ucpu) {
			verts.clear();
			return;
		}
		Deko3dCanvasItemUBO *u = (Deko3dCanvasItemUBO *)ucpu;
		memset(u, 0, sizeof(*u));
		u->projection_matrix[0] = proj[0];
		u->projection_matrix[5] = proj[1];
		u->projection_matrix[10] = 1.0f;
		u->projection_matrix[12] = proj[2];
		u->projection_matrix[13] = proj[3];
		u->projection_matrix[15] = 1.0f;
		const Transform2D *xfs[2] = { &custom_modelview, &custom_extra };
		float *mats[2] = { u->modelview_matrix, u->extra_matrix };
		for (int m = 0; m < 2; m++) {
			const Transform2D &t = *xfs[m];
			float *o = mats[m];
			o[0] = t.elements[0][0];
			o[1] = t.elements[0][1];
			o[4] = t.elements[1][0];
			o[5] = t.elements[1][1];
			o[10] = 1.0f;
			o[12] = t.elements[2][0];
			o[13] = t.elements[2][1];
			o[15] = 1.0f;
		}
		u->final_modulate[0] = custom_modulate.r;
		u->final_modulate[1] = custom_modulate.g;
		u->final_modulate[2] = custom_modulate.b;
		u->final_modulate[3] = custom_modulate.a;
		u->color_texpixel_size[0] = batch_texpixel_size.x;
		u->color_texpixel_size[1] = batch_texpixel_size.y;
		u->screen_pixel_size[0] = 1.0f / MAX(1, target_width);
		u->screen_pixel_size[1] = 1.0f / MAX(1, target_height);
		u->time = (float)storage->frame_time;
		dkCmdBufBindUniformBuffer(cmd, DkStage_Vertex, DEKO3D_CANVAS_UBO_ITEM, uaddr, UBO_SIZE);
		dkCmdBufBindUniformBuffer(cmd, DkStage_Fragment, DEKO3D_CANVAS_UBO_ITEM, uaddr, UBO_SIZE);
		dkCmdBufBindTextures(cmd, DkStage_Vertex, DEKO3D_CANVAS_TEX_COLOR, &batch_texture, 1);
	}
	dkCmdBufBindTextures(cmd, DkStage_Fragment, 0, &batch_texture, 1);
	dkCmdBufDraw(cmd, DkPrimitive_Triangles, verts.size(), 1, 0, 0);
	verts.clear();
}

void RasterizerCanvasDeko3d::_bind_texture(RasterizerStorageDeko3d::Texture *p_tex, bool p_force_repeat) {
	if (!p_tex) {
		p_tex = storage->get_texture(storage->white_texture);
		if (!p_tex) {
			return;
		}
	}
	if (p_tex->render_target) {
		p_tex->render_target->used_in_frame = true;
	}
	uint32_t bits = storage->texture_sampler_bits(p_tex);
	if (p_force_repeat && !(bits & Deko3dContext::SAMPLER_MIRROR)) {
		bits |= Deko3dContext::SAMPLER_REPEAT;
	}
	const DkResHandle h = dkMakeTextureHandle(p_tex->image_slot, ctx->sampler_slot(bits));
	if (h != batch_texture) {
		flush();
		batch_texture = h;
		batch_texpixel_size = Vector2(1.0 / MAX(1, p_tex->width), 1.0 / MAX(1, p_tex->height));
	}
}

void RasterizerCanvasDeko3d::_set_scissor(bool p_enable, const Rect2 &p_rect) {
	Rect2i r;
	if (p_enable) {
		const int x0 = CLAMP((int)Math::floor(p_rect.position.x), 0, target_width);
		const int y0 = CLAMP((int)Math::floor(p_rect.position.y), 0, target_height);
		const int x1 = CLAMP((int)Math::ceil(p_rect.position.x + p_rect.size.x), 0, target_width);
		const int y1 = CLAMP((int)Math::ceil(p_rect.position.y + p_rect.size.y), 0, target_height);
		r = Rect2i(x0, y0, MAX(0, x1 - x0), MAX(0, y1 - y0));
	}
	if (p_enable == scissor_on && (!p_enable || r == scissor)) {
		return;
	}
	flush();
	scissor_on = p_enable;
	scissor = r;
	if (!target_bound) {
		return;
	}
	DkScissor sc;
	if (p_enable) {
		const int row = target_flipped ? target_height - (r.position.y + r.size.y) : r.position.y;
		sc = { (uint32_t)r.position.x, (uint32_t)MAX(0, row), (uint32_t)r.size.x, (uint32_t)r.size.y };
	} else {
		sc = { 0, 0, (uint32_t)target_width, (uint32_t)target_height };
	}
	dkCmdBufSetScissors(ctx->cmd(), 0, &sc, 1);
}

void RasterizerCanvasDeko3d::_push(const Transform2D &p_xf, const Vector2 &p_pos, const Vector2 &p_uv, const Color &p_color) {
	const Vector2 p = p_xf.xform(p_pos);
	Vertex v = { (float)p.x, (float)p.y, (float)p_uv.x, (float)p_uv.y, p_color.r, p_color.g, p_color.b, p_color.a };
	verts.push_back(v);
}

void RasterizerCanvasDeko3d::_push_quad(const Transform2D &p_xf, const Vector2 p_pos[4], const Vector2 p_uv[4], const Color &p_color) {
	if (verts.size() + 6 > MAX_BATCH_VERTICES) {
		flush();
	}
	static const int order[6] = { 0, 1, 2, 0, 2, 3 };
	for (int i = 0; i < 6; i++) {
		_push(p_xf, p_pos[order[i]], p_uv[order[i]], p_color);
	}
}

void RasterizerCanvasDeko3d::_push_line(const Transform2D &p_xf, const Vector2 &p_from, const Vector2 &p_to, float p_width, const Color &p_color) {
	Vector2 dir = p_to - p_from;
	if (dir.length_squared() == 0) {
		return;
	}
	const Vector2 n = Vector2(-dir.y, dir.x).normalized() * (MAX(p_width, 1.0f) * 0.5f);
	const Vector2 pos[4] = { p_from + n, p_to + n, p_to - n, p_from - n };
	Vector2 uv[4];
	_push_quad(p_xf, pos, uv, p_color);
}

void RasterizerCanvasDeko3d::draw_texture_rect(RasterizerStorageDeko3d::Texture *p_tex, const Rect2 &p_rect, bool p_flip_v) {
	ensure_target();
	_apply_pipeline(nullptr, nullptr);
	_set_scissor(false, Rect2());
	_bind_texture(p_tex);
	const Vector2 pos[4] = {
		p_rect.position,
		p_rect.position + Vector2(p_rect.size.x, 0),
		p_rect.position + p_rect.size,
		p_rect.position + Vector2(0, p_rect.size.y),
	};
	const float v0 = p_flip_v ? 1.0f : 0.0f;
	const float v1 = p_flip_v ? 0.0f : 1.0f;
	const Vector2 uv[4] = { Vector2(0, v0), Vector2(1, v0), Vector2(1, v1), Vector2(0, v1) };
	_push_quad(Transform2D(), pos, uv, Color(1, 1, 1, 1));
	flush();
}

/* ---------------------------------------------------------------------- */
/* Items                                                                  */
/* ---------------------------------------------------------------------- */

void RasterizerCanvasDeko3d::_render_item(Item *p_item, const Color &p_item_modulate) {
	const Transform2D item_xf = p_item->final_transform;

	// Material: the item's own, or its parent's with use_parent_material.
	Item *material_owner = p_item->material_owner ? p_item->material_owner : p_item;
	Material *material = nullptr;
	Shader *shader = nullptr;
	if (material_owner->material.is_valid()) {
		shader = storage->material_get_canvas_shader(material_owner->material, &material);
	}
	if (shader && shader->light_mode == Shader::LIGHT_ONLY) {
		return; // Only visible under 2D lights, which aren't implemented yet.
	}

	// Back buffer: BackBufferCopy nodes, or the first SCREEN_TEXTURE user per canvas.
	if (!light_pass && (p_item->copy_back_buffer || (shader && shader->uses_screen_texture && !screen_copied))) {
		_copy_screen();
	}
	_apply_pipeline(shader, material);

	// Default shader: vertices are transformed and modulated on the CPU (batches
	// across items). Custom shader: they stay item-local so VERTEX/WORLD_MATRIX/
	// MODULATE mean what they do in GLES3; the matrices go in the per-draw UBO.
	Transform2D xf = item_xf;
	Color p_modulate = p_item_modulate;
	if (shader) {
		flush(); // The previous item's vertices use the previous item's matrices.
		xf = Transform2D();
		p_modulate = Color(1, 1, 1, 1);
		custom_modelview = item_xf;
		custom_extra = Transform2D();
		custom_modulate = p_item_modulate;
	}

	Item *clip = p_item->final_clip_owner;
	_set_scissor(clip != nullptr, clip ? clip->final_clip_rect : Rect2());

	const int cc = p_item->commands.size();
	Item::Command *const *commands = p_item->commands.ptr();

	for (int i = 0; i < cc; i++) {
		Item::Command *c = commands[i];
		switch (c->type) {
			case Item::Command::TYPE_LINE: {
				Item::CommandLine *line = static_cast<Item::CommandLine *>(c);
				_bind_texture(nullptr);
				_push_line(xf, line->from, line->to, line->width, line->color * p_modulate);
			} break;

			case Item::Command::TYPE_POLYLINE: {
				Item::CommandPolyLine *pl = static_cast<Item::CommandPolyLine *>(c);
				_bind_texture(nullptr);
				if (pl->triangles.size() >= 3) {
					const Point2 *pts = pl->triangles.ptr();
					const int n = pl->triangles.size();
					const bool one_color = pl->triangle_colors.size() == 1;
					const bool per_vertex = pl->triangle_colors.size() == n;
					for (int j = 2; j < n; j++) {
						if (verts.size() + 3 > MAX_BATCH_VERTICES) {
							flush();
						}
						for (int k = j - 2; k <= j; k++) {
							Color col = per_vertex ? pl->triangle_colors[k] : (one_color ? pl->triangle_colors[0] : Color(1, 1, 1, 1));
							_push(xf, pts[k], Vector2(), col * p_modulate);
						}
					}
				} else if (pl->lines.size() >= 2) {
					const int n = pl->lines.size();
					const bool one_color = pl->line_colors.size() == 1;
					const bool per_vertex = pl->line_colors.size() == n;
					const int step = pl->multiline ? 2 : 1;
					for (int j = 0; j + 1 < n; j += step) {
						Color col = per_vertex ? pl->line_colors[j] : (one_color ? pl->line_colors[0] : Color(1, 1, 1, 1));
						_push_line(xf, pl->lines[j], pl->lines[j + 1], 1.0, col * p_modulate);
					}
				}
			} break;

			case Item::Command::TYPE_RECT: {
				Item::CommandRect *rect = static_cast<Item::CommandRect *>(c);
				RasterizerStorageDeko3d::Texture *tex = storage->get_texture(rect->texture);
				_bind_texture(tex, rect->flags & CANVAS_RECT_TILE);

				Rect2 dst = rect->rect;
				if (dst.size.width < 0) {
					dst.position.x += dst.size.width;
					dst.size.width *= -1;
				}
				if (dst.size.height < 0) {
					dst.position.y += dst.size.height;
					dst.size.height *= -1;
				}
				Rect2 src(0, 0, 1, 1);
				if (tex) {
					const Size2 texpixel(1.0 / tex->width, 1.0 / tex->height);
					if (rect->flags & CANVAS_RECT_REGION) {
						src = Rect2(rect->source.position * texpixel, rect->source.size * texpixel);
					}
					if (rect->flags & CANVAS_RECT_FLIP_H) {
						src.size.x *= -1;
					}
					if (rect->flags & CANVAS_RECT_FLIP_V) {
						src.size.y *= -1;
					}
				}
				const bool transpose = tex && (rect->flags & CANVAS_RECT_TRANSPOSE);

				static const Vector2 corners[4] = { Vector2(0, 0), Vector2(1, 0), Vector2(1, 1), Vector2(0, 1) };
				Vector2 pos[4], uv[4];
				for (int k = 0; k < 4; k++) {
					Vector2 v = corners[k];
					// Same mapping as GLES3's canvas.glsl texture-rect mode.
					Vector2 pv(src.size.x < 0 ? 1.0 - v.x : v.x, src.size.y < 0 ? 1.0 - v.y : v.y);
					pos[k] = dst.position + dst.size * pv;
					Vector2 tv = transpose ? Vector2(v.y, v.x) : v;
					uv[k] = src.position + Vector2(Math::abs(src.size.x), Math::abs(src.size.y)) * tv;
				}
				_push_quad(xf, pos, uv, rect->modulate * p_modulate);
			} break;

			case Item::Command::TYPE_MULTIRECT: {
				Item::CommandMultiRect *mr = static_cast<Item::CommandMultiRect *>(c);
				RasterizerStorageDeko3d::Texture *tex = storage->get_texture(mr->texture);
				_bind_texture(tex, mr->flags & CANVAS_RECT_TILE);
				for (int r = 0; r < mr->rects.size(); r++) {
					Rect2 dst = mr->rects[r];
					Rect2 src(0, 0, 1, 1);
					if (tex && r < mr->sources.size()) {
						const Size2 texpixel(1.0 / tex->width, 1.0 / tex->height);
						src = Rect2(mr->sources[r].position * texpixel, mr->sources[r].size * texpixel);
					}
					const Vector2 pos[4] = { dst.position, dst.position + Vector2(dst.size.x, 0), dst.position + dst.size, dst.position + Vector2(0, dst.size.y) };
					const Vector2 uv[4] = { src.position, src.position + Vector2(src.size.x, 0), src.position + src.size, src.position + Vector2(0, src.size.y) };
					_push_quad(xf, pos, uv, mr->modulate * p_modulate);
				}
			} break;

			case Item::Command::TYPE_NINEPATCH: {
				Item::CommandNinePatch *np = static_cast<Item::CommandNinePatch *>(c);
				RasterizerStorageDeko3d::Texture *tex = storage->get_texture(np->texture);
				_bind_texture(tex);

				// Source rect in pixels (whole texture if unset) and its UV scale.
				Rect2 src = np->source;
				Size2 tex_size(1, 1);
				if (tex) {
					tex_size = Size2(tex->width, tex->height);
					if (src == Rect2()) {
						src = Rect2(Point2(), tex_size);
					}
				} else {
					src = Rect2(0, 0, 1, 1);
				}
				const Rect2 dst = np->rect;
				const float ml = np->margin[MARGIN_LEFT], mt = np->margin[MARGIN_TOP];
				const float mrg = np->margin[MARGIN_RIGHT], mb = np->margin[MARGIN_BOTTOM];

				// Stage 2a: all axis modes are drawn as STRETCH.
				const float dx[4] = { (float)dst.position.x, (float)(dst.position.x + MIN(ml, dst.size.x)), (float)(dst.position.x + MAX(dst.size.x - mrg, 0.0f)), (float)(dst.position.x + dst.size.x) };
				const float dy[4] = { (float)dst.position.y, (float)(dst.position.y + MIN(mt, dst.size.y)), (float)(dst.position.y + MAX(dst.size.y - mb, 0.0f)), (float)(dst.position.y + dst.size.y) };
				const float sx[4] = { (float)src.position.x, (float)(src.position.x + ml), (float)(src.position.x + src.size.x - mrg), (float)(src.position.x + src.size.x) };
				const float sy[4] = { (float)src.position.y, (float)(src.position.y + mt), (float)(src.position.y + src.size.y - mb), (float)(src.position.y + src.size.y) };

				for (int yi = 0; yi < 3; yi++) {
					for (int xi = 0; xi < 3; xi++) {
						if (xi == 1 && yi == 1 && !np->draw_center) {
							continue;
						}
						if (dx[xi + 1] <= dx[xi] || dy[yi + 1] <= dy[yi]) {
							continue;
						}
						const Vector2 pos[4] = { Vector2(dx[xi], dy[yi]), Vector2(dx[xi + 1], dy[yi]), Vector2(dx[xi + 1], dy[yi + 1]), Vector2(dx[xi], dy[yi + 1]) };
						const Vector2 uv[4] = {
							Vector2(sx[xi], sy[yi]) / tex_size,
							Vector2(sx[xi + 1], sy[yi]) / tex_size,
							Vector2(sx[xi + 1], sy[yi + 1]) / tex_size,
							Vector2(sx[xi], sy[yi + 1]) / tex_size,
						};
						_push_quad(xf, pos, uv, np->color * p_modulate);
					}
				}
			} break;

			case Item::Command::TYPE_PRIMITIVE: {
				Item::CommandPrimitive *prim = static_cast<Item::CommandPrimitive *>(c);
				const int n = prim->points.size();
				if (n < 1) {
					break;
				}
				_bind_texture(storage->get_texture(prim->texture));
				Color colors[4];
				for (int k = 0; k < 4; k++) {
					if (prim->colors.size() == n && k < n) {
						colors[k] = prim->colors[k];
					} else if (prim->colors.size() >= 1) {
						colors[k] = prim->colors[0];
					} else {
						colors[k] = Color(1, 1, 1, 1);
					}
					colors[k] = colors[k] * p_modulate;
				}
				Vector2 uvs[4];
				for (int k = 0; k < MIN(n, 4); k++) {
					uvs[k] = k < prim->uvs.size() ? prim->uvs[k] : Vector2();
				}
				const Point2 *pts = prim->points.ptr();
				if (n == 1) {
					const Vector2 pos[4] = { pts[0], pts[0] + Vector2(1, 0), pts[0] + Vector2(1, 1), pts[0] + Vector2(0, 1) };
					const Vector2 uv[4] = { uvs[0], uvs[0], uvs[0], uvs[0] };
					_push_quad(xf, pos, uv, colors[0]);
				} else if (n == 2) {
					_push_line(xf, pts[0], pts[1], prim->width, colors[0]);
				} else {
					if (verts.size() + 6 > MAX_BATCH_VERTICES) {
						flush();
					}
					static const int tri[6] = { 0, 1, 2, 0, 2, 3 };
					const int count = n >= 4 ? 6 : 3;
					for (int k = 0; k < count; k++) {
						_push(xf, pts[tri[k]], uvs[tri[k]], colors[tri[k]]);
					}
				}
			} break;

			case Item::Command::TYPE_POLYGON: {
				Item::CommandPolygon *poly = static_cast<Item::CommandPolygon *>(c);
				_bind_texture(storage->get_texture(poly->texture));
				const int pc = poly->points.size();
				const Point2 *pts = poly->points.ptr();
				const bool has_uv = poly->uvs.size() == pc;
				const bool per_vertex = poly->colors.size() == pc;
				const Color single = poly->colors.size() >= 1 ? poly->colors[0] : Color(1, 1, 1, 1);
				const int *idx = poly->indices.ptr();
				const int count = poly->count;
				for (int k = 0; k + 2 < count; k += 3) {
					if (verts.size() + 3 > MAX_BATCH_VERTICES) {
						flush();
					}
					for (int m = 0; m < 3; m++) {
						const int vi = idx[k + m];
						if (vi < 0 || vi >= pc) {
							continue;
						}
						_push(xf, pts[vi], has_uv ? poly->uvs[vi] : Vector2(), (per_vertex ? poly->colors[vi] : single) * p_modulate);
					}
				}
				// Guard: a malformed index would leave a partial triangle.
				while (verts.size() % 3 != 0) {
					verts.resize(verts.size() - 1);
				}
			} break;

			case Item::Command::TYPE_CIRCLE: {
				Item::CommandCircle *circle = static_cast<Item::CommandCircle *>(c);
				_bind_texture(nullptr);
				static const int SEGMENTS = 48;
				if (verts.size() + SEGMENTS * 3 > MAX_BATCH_VERTICES) {
					flush();
				}
				const Color col = circle->color * p_modulate;
				for (int k = 0; k < SEGMENTS; k++) {
					const float a0 = Math_TAU * k / SEGMENTS;
					const float a1 = Math_TAU * (k + 1) / SEGMENTS;
					_push(xf, circle->pos, Vector2(), col);
					_push(xf, circle->pos + Vector2(Math::cos(a0), Math::sin(a0)) * circle->radius, Vector2(), col);
					_push(xf, circle->pos + Vector2(Math::cos(a1), Math::sin(a1)) * circle->radius, Vector2(), col);
				}
			} break;

			case Item::Command::TYPE_TRANSFORM: {
				Item::CommandTransform *t = static_cast<Item::CommandTransform *>(c);
				if (shader) {
					flush(); // EXTRA_MATRIX changes: new per-draw UBO.
					custom_extra = t->xform;
				} else {
					xf = item_xf * t->xform;
				}
			} break;

			case Item::Command::TYPE_CLIP_IGNORE: {
				Item::CommandClipIgnore *ci = static_cast<Item::CommandClipIgnore *>(c);
				if (clip) {
					_set_scissor(!ci->ignore, clip->final_clip_rect);
				}
			} break;

			default: {
				// TYPE_MESH, TYPE_MULTIMESH, TYPE_PARTICLES: not in stage 2a.
			} break;
		}
	}
}

/* ---------------------------------------------------------------------- */
/* RasterizerCanvas                                                       */
/* ---------------------------------------------------------------------- */

void RasterizerCanvasDeko3d::canvas_begin() {
	ensure_target();
	screen_copied = false; // As GLES3's reset_canvas: one SCREEN_TEXTURE copy per canvas.
}

void RasterizerCanvasDeko3d::canvas_end() {
	flush();
}

void RasterizerCanvasDeko3d::canvas_render_items(Item *p_item_list, int p_z, const Color &p_modulate, Light *p_light, const Transform2D &p_base_transform) {
	ensure_target();
	if (!target_bound) {
		return;
	}
	for (Item *ci = p_item_list; ci; ci = ci->next) {
		const Color modulate(ci->final_modulate.r * p_modulate.r, ci->final_modulate.g * p_modulate.g, ci->final_modulate.b * p_modulate.b, ci->final_modulate.a * p_modulate.a);

		Item *material_owner = ci->material_owner ? ci->material_owner : ci;
		Shader *shader = material_owner->material.is_valid() ? storage->material_get_canvas_shader(material_owner->material, nullptr) : nullptr;
		// 2D lights (as GLES3): only for the default shader here (custom shaders
		// would need their light() code), and not for unshaded/non-mix materials.
		const bool lightable = p_light && light_shaders_ok && !shader;

		// Items under a mask light only show through the light pass.
		if (!(lightable && ci->light_masked)) {
			_render_item(ci, modulate);
		}

		if (lightable) {
			for (Light *light = p_light; light; light = light->next_ptr) {
				if (!(ci->light_mask & light->item_mask) || p_z < light->z_min || p_z > light->z_max || !ci->global_rect_cache.intersects_transformed(light->xform_cache, light->rect_cache)) {
					continue;
				}
				flush();
				light_pass = light;
				_render_item(ci, modulate);
				flush();
				light_pass = nullptr;
			}
		}
	}
	flush();
}

void RasterizerCanvasDeko3d::reset_canvas() {
	flush();
}

void RasterizerCanvasDeko3d::initialize(RasterizerStorageDeko3d *p_storage, Deko3dContext *p_ctx) {
	storage = p_storage;
	ctx = p_ctx;
	String log;
	shaders_ok = ctx->compile_shader(DkStage_Vertex, CANVAS_VS, vertex_shader, vertex_code, &log);
	if (shaders_ok) {
		shaders_ok = ctx->compile_shader(DkStage_Fragment, CANVAS_FS, fragment_shader, fragment_code, &log);
	}
	if (!shaders_ok) {
		ERR_PRINT("deko3d: canvas shaders failed to compile:\n" + log);
	}
	light_shaders_ok = ctx->compile_shader(DkStage_Vertex, CANVAS_LIGHT_VS, light_vertex_shader, light_vertex_code, &log) &&
			ctx->compile_shader(DkStage_Fragment, CANVAS_LIGHT_FS, light_fragment_shader, light_fragment_code, &log);
	if (!light_shaders_ok) {
		ERR_PRINT("deko3d: canvas light shaders failed to compile (2D lights disabled):\n" + log);
	}
	verts.reserve(MAX_BATCH_VERTICES);
}

void RasterizerCanvasDeko3d::finalize() {
	verts.clear();
}

#endif // DEKO3D_ENABLED
