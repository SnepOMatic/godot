/**************************************************************************/
/*  rasterizer_storage_deko3d.h                                           */
/**************************************************************************/
/* Stage 2a: textures and render targets live on the GPU; everything else */
/* (meshes, materials, 3D) is still the no-op dummy storage.              */
/**************************************************************************/

#ifndef RASTERIZER_STORAGE_DEKO3D_H
#define RASTERIZER_STORAGE_DEKO3D_H

#ifdef DEKO3D_ENABLED

#include "deko3d_context.h"
#include "drivers/dummy/rasterizer_dummy.h"

class RasterizerStorageDeko3d : public RasterizerStorageDummy {
public:
	struct RenderTarget;

	struct Texture : public RID_Data {
		int width = 0; // Logical size (what Godot asked for).
		int height = 0;
		int alloc_width = 0; // Size of the GPU image.
		int alloc_height = 0;
		int mipmaps = 1;
		uint32_t flags = 0;
		Image::Format format = Image::FORMAT_RGBA8;
		VS::TextureType type = VS::TEXTURE_TYPE_2D;
		String path;

		bool active = false; // Has GPU storage.
		dk::Image image;
		dk::ImageLayout layout;
		Deko3dAlloc mem;
		uint32_t image_slot = UINT32_MAX;

		Ref<Image> data; // CPU copy for texture_get_data().
		RenderTarget *render_target = nullptr; // Set for a viewport's texture.
		RID proxy; // texture_set_proxy(): draw this texture instead.
	};

	struct RenderTarget : public RID_Data {
		int x = 0;
		int y = 0;
		int width = 0;
		int height = 0;
		bool flags[RENDER_TARGET_FLAG_MAX];
		bool used_in_frame = false;
		RID texture;

		RenderTarget() {
			for (int i = 0; i < RENDER_TARGET_FLAG_MAX; i++) {
				flags[i] = false;
			}
		}
	};

	mutable RID_Owner<Texture> texture_owner_dk;
	mutable RID_Owner<RenderTarget> render_target_owner;

	RID white_texture;

	Deko3dContext *ctx = nullptr;

	// Follows proxies; null if invalid or without GPU storage.
	Texture *get_texture(RID p_texture) const;
	// Sampler descriptor index for a texture's flags.
	uint32_t texture_sampler_bits(const Texture *p_tex) const;
	// True when the render target is stored bottom-up, like a GLES3 FBO
	// (viewports without V-Flip). Sampling it then shows it upside down,
	// exactly as the GL renderers do, so games behave the same.
	static bool render_target_is_gl_flipped(const RenderTarget *p_rt) { return !p_rt->flags[RENDER_TARGET_VFLIP]; }

	void _texture_alloc_gpu(Texture *p_tex, int p_width, int p_height, int p_mipmaps, bool p_render_target);
	void _texture_free_gpu(Texture *p_tex);
	void _texture_upload_image(Texture *p_tex, const Ref<Image> &p_image, int p_x, int p_y);
	void _render_target_allocate(RenderTarget *p_rt);

	/* TEXTURE API */

	RID texture_create();
	void texture_allocate(RID p_texture, int p_width, int p_height, int p_depth_3d, Image::Format p_format, VisualServer::TextureType p_type = VS::TEXTURE_TYPE_2D, uint32_t p_flags = VS::TEXTURE_FLAGS_DEFAULT);
	void texture_set_data(RID p_texture, const Ref<Image> &p_image, int p_level = 0);
	void texture_set_data_partial(RID p_texture, const Ref<Image> &p_image, int src_x, int src_y, int src_w, int src_h, int dst_x, int dst_y, int p_dst_mip, int p_level = 0);
	Ref<Image> texture_get_data(RID p_texture, int p_level = 0) const;
	void texture_set_flags(RID p_texture, uint32_t p_flags);
	uint32_t texture_get_flags(RID p_texture) const;
	Image::Format texture_get_format(RID p_texture) const;
	VS::TextureType texture_get_type(RID p_texture) const;
	uint32_t texture_get_texid(RID p_texture) const;
	uint32_t texture_get_width(RID p_texture) const;
	uint32_t texture_get_height(RID p_texture) const;
	uint32_t texture_get_depth(RID p_texture) const;
	void texture_set_size_override(RID p_texture, int p_width, int p_height, int p_depth_3d);
	void texture_set_path(RID p_texture, const String &p_path);
	String texture_get_path(RID p_texture) const;
	void texture_debug_usage(List<VS::TextureInfo> *r_info);
	void texture_set_proxy(RID p_proxy, RID p_base);
	Size2 texture_size_with_proxy(RID p_texture) const;

	/* RENDER TARGET API */

	RID render_target_create();
	void render_target_set_position(RID p_render_target, int p_x, int p_y);
	void render_target_set_size(RID p_render_target, int p_width, int p_height);
	RID render_target_get_texture(RID p_render_target) const;
	void render_target_set_flag(RID p_render_target, RenderTargetFlags p_flag, bool p_value);
	bool render_target_was_used(RID p_render_target);
	void render_target_clear_used(RID p_render_target);

	/* MISC */

	bool free(RID p_rid);
	bool has_os_feature(const String &p_feature) const;
	String get_video_adapter_name() const { return "NVIDIA Tegra X1 (deko3d)"; }
	String get_video_adapter_vendor() const { return "NVIDIA"; }

	void initialize(Deko3dContext *p_ctx);
	void finalize();

	RasterizerStorageDeko3d();
	~RasterizerStorageDeko3d();
};

#endif // DEKO3D_ENABLED

#endif // RASTERIZER_STORAGE_DEKO3D_H
