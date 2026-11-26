/**************************************************************************/
/*  rasterizer_storage_deko3d.cpp                                         */
/**************************************************************************/

#ifdef DEKO3D_ENABLED

#include "rasterizer_storage_deko3d.h"

#include "core/os/os.h"

#include "core/print_string.h"
#include "core/variant.h"

static int _mip_count(int p_width, int p_height) {
	int count = 1;
	while (p_width > 1 || p_height > 1) {
		p_width = MAX(1, p_width >> 1);
		p_height = MAX(1, p_height >> 1);
		count++;
	}
	return count;
}

/* ---------------------------------------------------------------------- */
/* Texture helpers                                                        */
/* ---------------------------------------------------------------------- */

RasterizerStorageDeko3d::Texture *RasterizerStorageDeko3d::get_texture(RID p_texture) const {
	Texture *t = texture_owner_dk.getornull(p_texture);
	int guard = 0;
	while (t && t->proxy.is_valid() && guard++ < 8) {
		t = texture_owner_dk.getornull(t->proxy);
	}
	if (!t || !t->active) {
		return nullptr;
	}
	return t;
}

uint32_t RasterizerStorageDeko3d::texture_sampler_bits(const Texture *p_tex) const {
	uint32_t bits = 0;
	if (p_tex->flags & VS::TEXTURE_FLAG_FILTER) {
		bits |= Deko3dContext::SAMPLER_FILTER;
	}
	if (p_tex->flags & VS::TEXTURE_FLAG_MIRRORED_REPEAT) {
		bits |= Deko3dContext::SAMPLER_MIRROR;
	} else if (p_tex->flags & VS::TEXTURE_FLAG_REPEAT) {
		bits |= Deko3dContext::SAMPLER_REPEAT;
	}
	if ((p_tex->flags & VS::TEXTURE_FLAG_MIPMAPS) && p_tex->mipmaps > 1) {
		bits |= Deko3dContext::SAMPLER_MIPMAPS;
	}
	return bits;
}

void RasterizerStorageDeko3d::_texture_free_gpu(Texture *p_tex) {
	if (!p_tex->active) {
		return;
	}
	ctx->free_deferred(p_tex->mem);
	if (p_tex->image_slot != UINT32_MAX) {
		ctx->image_slot_free_deferred(p_tex->image_slot);
		p_tex->image_slot = UINT32_MAX;
	}
	if (p_tex->image_slot_srgb != UINT32_MAX) {
		ctx->image_slot_free_deferred(p_tex->image_slot_srgb);
		p_tex->image_slot_srgb = UINT32_MAX;
	}
	p_tex->active = false;
}

uint32_t RasterizerStorageDeko3d::texture_get_srgb_slot(Texture *p_tex) {
	if (!p_tex || !p_tex->active) {
		return 0;
	}
	if (p_tex->image_slot_srgb == UINT32_MAX) {
		p_tex->image_slot_srgb = ctx->image_slot_alloc();
		dk::ImageView view{ p_tex->image };
		view.format = DkImageFormat_RGBA8_Unorm_sRGB; // Same bits, decoded to linear on sampling.
		ctx->write_image_descriptor(p_tex->image_slot_srgb, view);
	}
	return p_tex->image_slot_srgb;
}

void RasterizerStorageDeko3d::_texture_alloc_gpu(Texture *p_tex, int p_width, int p_height, int p_mipmaps, bool p_render_target) {
	_texture_free_gpu(p_tex);
	p_width = MAX(1, p_width);
	p_height = MAX(1, p_height);

	uint32_t flags = 0;
	if (p_render_target) {
		flags = DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine;
	} else if (p_mipmaps > 1) {
		flags = DkImageFlags_Usage2DEngine; // GPU mipmap generation (blits).
	}
	dk::ImageLayoutMaker{ ctx->get_device() }
			.setFlags(flags)
			.setFormat(DkImageFormat_RGBA8_Unorm)
			.setDimensions(p_width, p_height)
			.setMipLevels(p_mipmaps)
			.initialize(p_tex->layout);

	p_tex->mem = ctx->alloc(DEKO3D_MEM_IMAGE, (uint32_t)p_tex->layout.getSize(), (uint32_t)p_tex->layout.getAlignment());
	ERR_FAIL_COND_MSG(!p_tex->mem.is_valid(), vformat("deko3d: texture memory allocation failed (%dx%d).", p_width, p_height));
	p_tex->image.initialize(p_tex->layout, p_tex->mem.block, p_tex->mem.offset);

	p_tex->alloc_width = p_width;
	p_tex->alloc_height = p_height;
	p_tex->mipmaps = p_mipmaps;
	p_tex->image_slot = ctx->image_slot_alloc();
	ctx->write_image_descriptor(p_tex->image_slot, dk::ImageView{ p_tex->image });
	p_tex->active = true;
}

// Converts to RGBA8 (decompressing VRAM formats) and uploads at (x, y) of mip 0.
// Mipmaps: uploaded as-is when the image has them (imported textures usually
// do), otherwise generated on the GPU from mip 0 (also after partial updates).
void RasterizerStorageDeko3d::_texture_upload_image(Texture *p_tex, const Ref<Image> &p_image, int p_x, int p_y) {
	ERR_FAIL_COND(p_image.is_null() || p_image->empty());
	const uint64_t t0 = OS::get_singleton()->get_ticks_usec();

	// Only copy the image when it has to be changed (most are RGBA8 already).
	Ref<Image> img = p_image;
	if (img->is_compressed()) {
		img = img->duplicate();
		if (img->decompress() != OK) {
			ERR_PRINT_ONCE("deko3d: unsupported compressed texture format; showing magenta.");
			img.instance();
			img->create(p_image->get_width(), p_image->get_height(), false, Image::FORMAT_RGBA8);
			img->fill(Color(1, 0, 1, 1));
		}
	}
	if (img->get_format() != Image::FORMAT_RGBA8) {
		if (img == p_image) {
			img = img->duplicate();
		}
		img->convert(Image::FORMAT_RGBA8);
	}

	const bool full = p_x == 0 && p_y == 0 && img->get_width() == p_tex->alloc_width && img->get_height() == p_tex->alloc_height;
	int levels = 1;
	if (full && p_tex->mipmaps > 1 && img->has_mipmaps()) {
		levels = MIN(p_tex->mipmaps, img->get_mipmap_count() + 1);
	}

	PoolVector<uint8_t>::Read r = img->get_data().read();
	for (int level = 0; level < levels; level++) {
		int ofs, size, w, h;
		img->get_mipmap_offset_size_and_dimensions(level, ofs, size, w, h);
		w = MIN(w, MAX(1, p_tex->alloc_width >> level) - (level == 0 ? p_x : 0));
		h = MIN(h, MAX(1, p_tex->alloc_height >> level) - (level == 0 ? p_y : 0));
		if (w <= 0 || h <= 0) {
			break;
		}
		const uint32_t row_bytes = MAX(1, img->get_width() >> level) * 4;
		ctx->upload_image(p_tex->image, level, level == 0 ? p_x : 0, level == 0 ? p_y : 0, w, h, r.ptr() + ofs, row_bytes);
		ctx->stat_texture_bytes += (uint64_t)w * h * 4;
	}
	if (p_tex->mipmaps > levels) {
		// The rest of the chain from mip 0, on the GPU (was CPU generate_mipmaps()).
		ctx->generate_mipmaps(p_tex->image, p_tex->alloc_width, p_tex->alloc_height, p_tex->mipmaps);
	}
	ctx->stat_textures++;
	ctx->stat_texture_usec += OS::get_singleton()->get_ticks_usec() - t0;
}

/* ---------------------------------------------------------------------- */
/* Texture API                                                            */
/* ---------------------------------------------------------------------- */

RID RasterizerStorageDeko3d::texture_create() {
	Texture *t = memnew(Texture);
	return texture_owner_dk.make_rid(t);
}

void RasterizerStorageDeko3d::texture_allocate(RID p_texture, int p_width, int p_height, int p_depth_3d, Image::Format p_format, VisualServer::TextureType p_type, uint32_t p_flags) {
	Texture *t = texture_owner_dk.getornull(p_texture);
	ERR_FAIL_COND(!t);
	ERR_FAIL_COND_MSG(t->render_target, "Can't allocate a render target's texture.");
	t->width = p_width;
	t->height = p_height;
	t->format = p_format;
	t->type = p_type;
	t->flags = p_flags;
	// Stage 2a: 3D/array/cubemap textures get a single 2D layer.
	const int mips = (p_flags & VS::TEXTURE_FLAG_MIPMAPS) ? _mip_count(p_width, p_height) : 1;
	_texture_alloc_gpu(t, p_width, p_height, mips, false);
	t->data.unref();
}

void RasterizerStorageDeko3d::texture_set_data(RID p_texture, const Ref<Image> &p_image, int p_level) {
	Texture *t = texture_owner_dk.getornull(p_texture);
	ERR_FAIL_COND(!t);
	ERR_FAIL_COND(p_image.is_null());
	if (p_level != 0) {
		return; // Cubemap/array layers: not supported yet.
	}
	if (!t->active || p_image->get_width() != t->alloc_width || p_image->get_height() != t->alloc_height) {
		t->width = p_image->get_width();
		t->height = p_image->get_height();
		const int mips = (t->flags & VS::TEXTURE_FLAG_MIPMAPS) ? _mip_count(t->width, t->height) : 1;
		_texture_alloc_gpu(t, t->width, t->height, mips, false);
	}
	t->format = p_image->get_format();
	_texture_upload_image(t, p_image, 0, 0);
	t->data = p_image;
}

void RasterizerStorageDeko3d::texture_set_data_partial(RID p_texture, const Ref<Image> &p_image, int src_x, int src_y, int src_w, int src_h, int dst_x, int dst_y, int p_dst_mip, int p_level) {
	Texture *t = texture_owner_dk.getornull(p_texture);
	ERR_FAIL_COND(!t || !t->active);
	ERR_FAIL_COND(p_image.is_null());
	if (p_dst_mip != 0 || p_level != 0) {
		return;
	}
	Ref<Image> sub = p_image;
	if (src_x != 0 || src_y != 0 || src_w != p_image->get_width() || src_h != p_image->get_height()) {
		sub = p_image->get_rect(Rect2(src_x, src_y, src_w, src_h));
	}
	_texture_upload_image(t, sub, dst_x, dst_y);
	if (t->data.is_valid() && t->data->get_format() == p_image->get_format() && !t->data->is_compressed()) {
		Ref<Image> d = t->data->duplicate();
		d->blit_rect(p_image, Rect2(src_x, src_y, src_w, src_h), Point2(dst_x, dst_y));
		t->data = d;
	}
}

Ref<Image> RasterizerStorageDeko3d::texture_get_data(RID p_texture, int p_level) const {
	Texture *t = texture_owner_dk.getornull(p_texture);
	ERR_FAIL_COND_V(!t, Ref<Image>());
	return t->data; // Render-target readback is not implemented yet.
}

void RasterizerStorageDeko3d::texture_set_flags(RID p_texture, uint32_t p_flags) {
	Texture *t = texture_owner_dk.getornull(p_texture);
	ERR_FAIL_COND(!t);
	t->flags = p_flags; // Samplers are picked per draw from the flags.
}

uint32_t RasterizerStorageDeko3d::texture_get_flags(RID p_texture) const {
	Texture *t = texture_owner_dk.getornull(p_texture);
	ERR_FAIL_COND_V(!t, 0);
	return t->flags;
}

Image::Format RasterizerStorageDeko3d::texture_get_format(RID p_texture) const {
	Texture *t = texture_owner_dk.getornull(p_texture);
	ERR_FAIL_COND_V(!t, Image::FORMAT_RGBA8);
	return t->format;
}

VS::TextureType RasterizerStorageDeko3d::texture_get_type(RID p_texture) const {
	Texture *t = texture_owner_dk.getornull(p_texture);
	ERR_FAIL_COND_V(!t, VS::TEXTURE_TYPE_2D);
	return t->type;
}

uint32_t RasterizerStorageDeko3d::texture_get_texid(RID p_texture) const {
	Texture *t = texture_owner_dk.getornull(p_texture);
	return t ? t->image_slot : 0;
}

uint32_t RasterizerStorageDeko3d::texture_get_width(RID p_texture) const {
	Texture *t = texture_owner_dk.getornull(p_texture);
	return t ? t->width : 0;
}

uint32_t RasterizerStorageDeko3d::texture_get_height(RID p_texture) const {
	Texture *t = texture_owner_dk.getornull(p_texture);
	return t ? t->height : 0;
}

uint32_t RasterizerStorageDeko3d::texture_get_depth(RID p_texture) const {
	return 1;
}

void RasterizerStorageDeko3d::texture_set_size_override(RID p_texture, int p_width, int p_height, int p_depth_3d) {
	Texture *t = texture_owner_dk.getornull(p_texture);
	ERR_FAIL_COND(!t);
	t->width = p_width;
	t->height = p_height;
}

void RasterizerStorageDeko3d::texture_set_path(RID p_texture, const String &p_path) {
	Texture *t = texture_owner_dk.getornull(p_texture);
	ERR_FAIL_COND(!t);
	t->path = p_path;
}

String RasterizerStorageDeko3d::texture_get_path(RID p_texture) const {
	Texture *t = texture_owner_dk.getornull(p_texture);
	ERR_FAIL_COND_V(!t, String());
	return t->path;
}

void RasterizerStorageDeko3d::texture_debug_usage(List<VS::TextureInfo> *r_info) {
	List<RID> textures;
	texture_owner_dk.get_owned_list(&textures);
	for (List<RID>::Element *E = textures.front(); E; E = E->next()) {
		Texture *t = texture_owner_dk.getornull(E->get());
		if (!t) {
			continue;
		}
		VS::TextureInfo info;
		info.texture = E->get();
		info.width = t->width;
		info.height = t->height;
		info.depth = 1;
		info.format = t->format;
		info.bytes = t->mem.size;
		info.path = t->path;
		r_info->push_back(info);
	}
}

void RasterizerStorageDeko3d::texture_set_proxy(RID p_proxy, RID p_base) {
	Texture *t = texture_owner_dk.getornull(p_proxy);
	ERR_FAIL_COND(!t);
	t->proxy = p_base;
}

Size2 RasterizerStorageDeko3d::texture_size_with_proxy(RID p_texture) const {
	Texture *t = texture_owner_dk.getornull(p_texture);
	int guard = 0;
	while (t && t->proxy.is_valid() && guard++ < 8) {
		t = texture_owner_dk.getornull(t->proxy);
	}
	ERR_FAIL_COND_V(!t, Size2());
	return Size2(t->width, t->height);
}

/* ---------------------------------------------------------------------- */
/* Render targets                                                         */
/* ---------------------------------------------------------------------- */

void RasterizerStorageDeko3d::_render_target_allocate(RenderTarget *p_rt) {
	Texture *t = texture_owner_dk.getornull(p_rt->texture);
	ERR_FAIL_COND(!t);
	if (p_rt->width <= 0 || p_rt->height <= 0) {
		_texture_free_gpu(t);
		_render_target_free_depth(p_rt);
		return;
	}
	if (t->active && t->alloc_width == p_rt->width && t->alloc_height == p_rt->height) {
		return;
	}
	_texture_alloc_gpu(t, p_rt->width, p_rt->height, 1, true);
	t->width = p_rt->width;
	t->height = p_rt->height;
}

RasterizerStorageDeko3d::Texture *RasterizerStorageDeko3d::render_target_get_backbuffer(RenderTarget *p_rt) {
	if (p_rt->width <= 0 || p_rt->height <= 0) {
		return nullptr;
	}
	if (!p_rt->backbuffer.is_valid()) {
		Texture *bb = memnew(Texture);
		bb->flags = VS::TEXTURE_FLAG_FILTER | VS::TEXTURE_FLAG_MIPMAPS;
		p_rt->backbuffer = texture_owner_dk.make_rid(bb);
	}
	Texture *bb = texture_owner_dk.getornull(p_rt->backbuffer);
	if (!bb->active || bb->alloc_width != p_rt->width || bb->alloc_height != p_rt->height) {
		// Render-target flags give it Usage2DEngine, needed for the blit chain.
		_texture_alloc_gpu(bb, p_rt->width, p_rt->height, _mip_count(p_rt->width, p_rt->height), true);
		bb->width = p_rt->width;
		bb->height = p_rt->height;
	}
	return bb;
}

RID RasterizerStorageDeko3d::render_target_create() {
	RenderTarget *rt = memnew(RenderTarget);
	Texture *t = memnew(Texture);
	t->flags = VS::TEXTURE_FLAG_FILTER;
	t->render_target = rt;
	rt->texture = texture_owner_dk.make_rid(t);
	return render_target_owner.make_rid(rt);
}

void RasterizerStorageDeko3d::render_target_set_position(RID p_render_target, int p_x, int p_y) {
	RenderTarget *rt = render_target_owner.getornull(p_render_target);
	ERR_FAIL_COND(!rt);
	rt->x = p_x;
	rt->y = p_y;
}

void RasterizerStorageDeko3d::render_target_set_size(RID p_render_target, int p_width, int p_height) {
	RenderTarget *rt = render_target_owner.getornull(p_render_target);
	ERR_FAIL_COND(!rt);
	if (rt->width == p_width && rt->height == p_height) {
		return;
	}
	rt->width = p_width;
	rt->height = p_height;
	_render_target_allocate(rt);
}

RID RasterizerStorageDeko3d::render_target_get_texture(RID p_render_target) const {
	RenderTarget *rt = render_target_owner.getornull(p_render_target);
	ERR_FAIL_COND_V(!rt, RID());
	return rt->texture;
}

void RasterizerStorageDeko3d::render_target_set_flag(RID p_render_target, RenderTargetFlags p_flag, bool p_value) {
	RenderTarget *rt = render_target_owner.getornull(p_render_target);
	ERR_FAIL_COND(!rt);
	rt->flags[p_flag] = p_value;
}

bool RasterizerStorageDeko3d::render_target_was_used(RID p_render_target) {
	RenderTarget *rt = render_target_owner.getornull(p_render_target);
	ERR_FAIL_COND_V(!rt, false);
	return rt->used_in_frame;
}

void RasterizerStorageDeko3d::render_target_clear_used(RID p_render_target) {
	RenderTarget *rt = render_target_owner.getornull(p_render_target);
	ERR_FAIL_COND(!rt);
	rt->used_in_frame = false;
}

/* ---------------------------------------------------------------------- */
/* Misc                                                                   */
/* ---------------------------------------------------------------------- */

bool RasterizerStorageDeko3d::free(RID p_rid) {
	if (render_target_owner.owns(p_rid)) {
		RenderTarget *rt = render_target_owner.getornull(p_rid);
		_render_target_free_depth(rt);
		RID owned[2] = { rt->texture, rt->backbuffer };
		for (int i = 0; i < 2; i++) {
			Texture *t = texture_owner_dk.getornull(owned[i]);
			if (t) {
				_texture_free_gpu(t);
				texture_owner_dk.free(owned[i]);
				memdelete(t);
			}
		}
		render_target_owner.free(p_rid);
		memdelete(rt);
		return true;
	}
	if (texture_owner_dk.owns(p_rid)) {
		Texture *t = texture_owner_dk.getornull(p_rid);
		ERR_FAIL_COND_V_MSG(t->render_target, true, "Can't free a render target's texture directly.");
		_texture_free_gpu(t);
		texture_owner_dk.free(p_rid);
		memdelete(t);
		return true;
	}
	if (shader_owner_dk.owns(p_rid)) {
		Shader *shader = shader_owner_dk.getornull(p_rid);
		if (shader->program_state == Shader::PROGRAM_OK) {
			ctx->free_deferred(shader->vertex_code);
			ctx->free_deferred(shader->fragment_code);
		}
		_free_shader_programs(shader);
		shader_owner_dk.free(p_rid);
		memdelete(shader);
		return true;
	}
	if (material_owner_dk.owns(p_rid)) {
		Material *material = material_owner_dk.getornull(p_rid);
		material_owner_dk.free(p_rid);
		memdelete(material);
		return true;
	}
	if (_free_geometry(p_rid)) {
		return true;
	}
	return RasterizerStorageDummy::free(p_rid);
}

bool RasterizerStorageDeko3d::has_os_feature(const String &p_feature) const {
	// VRAM-compressed textures are decompressed on upload. Runtime builds can only
	// decompress S3TC (squish); ETC/ETC2/BPTC decompressors are editor-only modules.
	return p_feature == "s3tc";
}

void RasterizerStorageDeko3d::initialize(Deko3dContext *p_ctx) {
	ctx = p_ctx;

	// Small solid textures: untextured draws and shader sampler defaults.
	struct {
		RID *rid;
		Color color;
	} solids[3] = {
		{ &white_texture, Color(1, 1, 1, 1) },
		{ &black_texture, Color(0, 0, 0, 0) },
		{ &normal_texture, Color(0.5, 0.5, 1.0, 1.0) },
	};
	for (int i = 0; i < 3; i++) {
		*solids[i].rid = texture_create();
		Ref<Image> img;
		img.instance();
		img->create(4, 4, false, Image::FORMAT_RGBA8);
		img->fill(solids[i].color);
		texture_allocate(*solids[i].rid, 4, 4, 0, Image::FORMAT_RGBA8, VS::TEXTURE_TYPE_2D, VS::TEXTURE_FLAG_REPEAT);
		texture_set_data(*solids[i].rid, img);
	}
}

RID RasterizerStorageDeko3d::get_default_spatial_material() {
	// Fallback for geometry without a (usable) material, like GLES3's
	// default_material. Created on first use: the rasterizer initializes before
	// VisualServer creates ShaderTypes, which the shader compiler needs.
	if (!default_spatial_material.is_valid()) {
		default_spatial_shader = shader_create();
		shader_set_code(default_spatial_shader, "shader_type spatial;\n");
		default_spatial_material = material_create();
		material_set_shader(default_spatial_material, default_spatial_shader);
	}
	return default_spatial_material;
}

void RasterizerStorageDeko3d::finalize() {
	if (default_spatial_material.is_valid()) {
		free(default_spatial_material);
		free(default_spatial_shader);
		default_spatial_material = RID();
		default_spatial_shader = RID();
	}
	RID *solids[3] = { &white_texture, &black_texture, &normal_texture };
	for (int i = 0; i < 3; i++) {
		if (solids[i]->is_valid()) {
			free(*solids[i]);
			*solids[i] = RID();
		}
	}
}

RasterizerStorageDeko3d::RasterizerStorageDeko3d() {
}

RasterizerStorageDeko3d::~RasterizerStorageDeko3d() {
}

#endif // DEKO3D_ENABLED
