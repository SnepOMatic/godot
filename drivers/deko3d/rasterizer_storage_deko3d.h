/**************************************************************************/
/*  rasterizer_storage_deko3d.h                                           */
/**************************************************************************/
/* Textures, render targets, canvas shaders/materials and (stage 3a) 3D   */
/* geometry live here; lights, probes, particles etc. are still dummy.    */
/**************************************************************************/

#ifndef RASTERIZER_STORAGE_DEKO3D_H
#define RASTERIZER_STORAGE_DEKO3D_H

#ifdef DEKO3D_ENABLED

#include "deko3d_context.h"
#include "drivers/dummy/rasterizer_dummy.h"
#include "drivers/gles3/shader_compiler_gles3.h"

// Binding layout of custom canvas_item shaders (see the GLSL template in
// rasterizer_storage_deko3d_shaders.cpp).
#define DEKO3D_CANVAS_UBO_ITEM 0 // Deko3dCanvasItemUBO
#define DEKO3D_CANVAS_UBO_MATERIAL 2 // Material uniforms (std140, ShaderCompilerGLES3 offsets)
#define DEKO3D_CANVAS_TEX_COLOR 0 // TEXTURE
#define DEKO3D_CANVAS_TEX_NORMAL 1 // NORMAL_TEXTURE
#define DEKO3D_CANVAS_TEX_SCREEN 2 // SCREEN_TEXTURE
#define DEKO3D_CANVAS_TEX_MATERIAL_BASE 3 // Material sampler uniforms, in texture_order
#define DEKO3D_CANVAS_MAX_MATERIAL_TEXTURES 24
#define DEKO3D_CANVAS_VARYING_BASE 4 // Locations for shader `varying`s

// Binding layout of spatial (3D) shaders (see the scene GLSL template).
#define DEKO3D_SCENE_UBO_SCENE 0 // Deko3dSceneUBO
#define DEKO3D_SCENE_UBO_INSTANCE 1 // Deko3dInstanceUBO
#define DEKO3D_SCENE_UBO_MATERIAL 2 // Material uniforms
#define DEKO3D_SCENE_UBO_LIGHTS 3 // Deko3dLightsUBO
#define DEKO3D_SCENE_SSBO_SKELETON 0 // Bone rows (vertex stage)
#define DEKO3D_SCENE_TEX_SCREEN 0 // SCREEN_TEXTURE
#define DEKO3D_SCENE_TEX_DEPTH 1 // DEPTH_TEXTURE
#define DEKO3D_SCENE_TEX_LIGHTMAP 2 // Baked lightmap
#define DEKO3D_SCENE_TEX_MATERIAL_BASE 3
#define DEKO3D_SCENE_MAX_MATERIAL_TEXTURES 24
#define DEKO3D_SCENE_VARYING_BASE 8
#define DEKO3D_SCENE_MAX_DIRECTIONAL 4
#define DEKO3D_SCENE_MAX_OMNI 64
#define DEKO3D_SCENE_MAX_SPOT 64
#define DEKO3D_SCENE_MAX_FORWARD 8 // Omni/spot lights per object.

struct Deko3dSceneUBO {
	float projection_matrix[16];
	float inv_projection_matrix[16];
	float camera_inverse_matrix[16];
	float camera_matrix[16];
	float ambient_light_color[4];
	float bg_color[4];
	float fog_color_enabled[4];
	float fog_sun_color_amount[4];
	float fog_depth[4]; // enabled, begin, end, curve
	float fog_misc[4]; // density, transmit enabled, transmit curve, -
	float fog_height[4]; // enabled, min, max, curve
	float params0[4]; // ambient energy, bg energy, time, z_far
	float params1[4]; // viewport size, screen pixel size
	float params2[4]; // clip Y sign, tonemapper, exposure, white
	float params3[4]; // directional count, keep 3D linear, opaque prepass threshold, -
	float adjustments[4]; // enabled, brightness, contrast, saturation
};

struct Deko3dLightData {
	float pos_inv_radius[4];
	float direction_attenuation[4];
	float color_energy[4];
	float params[4]; // spot attenuation, spot cutoff, specular, -
	float shadow_color_contact[4];
};

struct Deko3dLightsUBO {
	Deko3dLightData directional[DEKO3D_SCENE_MAX_DIRECTIONAL];
	Deko3dLightData omni[DEKO3D_SCENE_MAX_OMNI];
	Deko3dLightData spot[DEKO3D_SCENE_MAX_SPOT];
};

struct Deko3dInstanceUBO {
	float world_transform[16];
	int32_t omni_indices[DEKO3D_SCENE_MAX_FORWARD]; // GLSL: ivec4[2]
	int32_t spot_indices[DEKO3D_SCENE_MAX_FORWARD];
	int32_t counts[4]; // omni count, spot count, -, -
	float lightmap_uv_rect[4];
	float lightmap_params[4]; // energy, -, -, -
};

// Per-draw data of custom canvas shaders (std140, mirrors CanvasItemData).
struct Deko3dCanvasItemUBO {
	float projection_matrix[16];
	float modelview_matrix[16];
	float extra_matrix[16];
	float final_modulate[4];
	float color_texpixel_size[2];
	float screen_pixel_size[2];
	float time;
	float pad[3];
};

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
		// sRGB view of the same image, for 3D sampling of TEXTURE_FLAG_CONVERT_TO_LINEAR
		// textures (GLES3 decodes those in hardware too). Created on first use.
		uint32_t image_slot_srgb = UINT32_MAX;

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
		RID backbuffer; // Mipmapped copy for SCREEN_TEXTURE, allocated on demand.

		// Depth/stencil for 3D, allocated on demand (render_target_ensure_depth).
		bool depth_active = false;
		int depth_width = 0;
		int depth_height = 0;
		dk::Image depth;
		dk::ImageLayout depth_layout;
		Deko3dAlloc depth_mem;

		RenderTarget() {
			for (int i = 0; i < RENDER_TARGET_FLAG_MAX; i++) {
				flags[i] = false;
			}
		}
	};

	mutable RID_Owner<Texture> texture_owner_dk;
	mutable RID_Owner<RenderTarget> render_target_owner;

	RID white_texture;
	RID black_texture;
	RID normal_texture; // Flat normal (0.5, 0.5, 1).

	/* SHADERS / MATERIALS (stage 2b: canvas_item shaders only) */

	struct Shader : public RID_Data {
		enum BlendMode {
			BLEND_MIX,
			BLEND_ADD,
			BLEND_SUB,
			BLEND_MUL,
			BLEND_PMALPHA,
			BLEND_DISABLED,
		};
		enum LightMode {
			LIGHT_NORMAL,
			LIGHT_UNSHADED,
			LIGHT_ONLY,
		};
		enum ProgramState {
			PROGRAM_PENDING, // GLSL generated, not compiled for the GPU yet.
			PROGRAM_OK,
			PROGRAM_FAILED,
		};

		VS::ShaderMode mode = VS::SHADER_SPATIAL;
		String code;
		String path;
		bool dirty = true; // Code changed; regenerate GLSL.
		bool valid = false; // Canvas shader that translated successfully.
		uint32_t version = 0;

		Map<StringName, ShaderLanguage::ShaderNode::Uniform> uniforms;
		Map<StringName, RID> default_textures;
		Vector<uint32_t> ubo_offsets;
		uint32_t ubo_size = 0;
		Vector<StringName> texture_uniforms;
		Vector<ShaderLanguage::ShaderNode::Uniform::Hint> texture_hints;

		int blend_mode = BLEND_MIX;
		int light_mode = LIGHT_NORMAL;
		bool uses_screen_texture = false;
		bool uses_screen_uv = false;
		bool uses_time = false;
		bool uses_modulate = false;
		bool uses_color = false;
		bool uses_vertex = false;
		bool uses_world_matrix = false;
		bool uses_extra_matrix = false;
		bool uses_projection_matrix = false;
		bool uses_instance_custom = false;
		bool uses_vertex_time = false;
		bool uses_fragment_time = false;

		String vertex_glsl;
		String fragment_glsl;
		ProgramState program_state = PROGRAM_PENDING;
		dk::Shader vertex;
		dk::Shader fragment;
		Deko3dAlloc vertex_code;
		Deko3dAlloc fragment_code;

		/* Spatial (3D) shaders: one program per vertex-format variant. */
		enum DepthDrawMode {
			DEPTH_DRAW_OPAQUE,
			DEPTH_DRAW_ALWAYS,
			DEPTH_DRAW_NEVER,
			DEPTH_DRAW_ALPHA_PREPASS,
		};
		enum CullMode {
			CULL_FRONT,
			CULL_BACK,
			CULL_DISABLED,
		};
		struct Spatial {
			int depth_draw_mode = DEPTH_DRAW_OPAQUE;
			int cull_mode = CULL_BACK;
			bool unshaded = false;
			bool no_depth_test = false;
			bool uses_alpha = false;
			bool uses_alpha_scissor = false;
			bool uses_discard = false;
			bool uses_screen_texture = false;
			bool uses_depth_texture = false;
			bool uses_vertex_lighting = false;
			bool uses_world_coordinates = false;
			bool uses_ensure_correct_normals = false;
			bool uses_tangent = false;
			bool uses_sss = false;
			bool uses_vertex = false;
			bool writes_modelview_or_projection = false;
			int async_mode = 0; // Ignored (no async compilation here).

			// ShaderCompilerGLES3 output, wrapped per variant by the scene template.
			String defines;
			String uniforms;
			String vertex_globals;
			String fragment_globals;
			String vertex_code;
			String fragment_code;
			String light_code;
		} spatial;

		struct Program {
			ProgramState state = PROGRAM_PENDING;
			dk::Shader vertex;
			dk::Shader fragment;
			Deko3dAlloc vertex_code;
			Deko3dAlloc fragment_code;
		};
		Map<uint32_t, Program> programs; // Spatial variants, keyed by SCENE_VARIANT_* bits.
	};

	struct Material : public RID_Data {
		RID shader;
		Map<StringName, Variant> params;
		int render_priority = 0;
		float line_width = 1.0;
		RID next_pass;

		// Built from shader + params (see _update_material).
		uint32_t built_shader_version = UINT32_MAX;
		bool dirty = true;
		Vector<uint8_t> ubo;
		Vector<RID> textures;
	};

	mutable RID_Owner<Shader> shader_owner_dk;
	mutable RID_Owner<Material> material_owner_dk;

	ShaderCompilerGLES3 shader_compiler;
	ShaderCompilerGLES3::IdentifierActions canvas_actions;
	ShaderCompilerGLES3::IdentifierActions scene_actions;

	// Spatial program variants (bits of the vertex format / draw kind).
	enum SceneVariant {
		SCENE_VARIANT_NORMAL = 1 << 0,
		SCENE_VARIANT_OCTAHEDRAL = 1 << 1, // Normal (+tangent) octahedral-packed at location 2.
		SCENE_VARIANT_TANGENT = 1 << 2,
		SCENE_VARIANT_COLOR = 1 << 3,
		SCENE_VARIANT_UV = 1 << 4,
		SCENE_VARIANT_UV2 = 1 << 5,
		SCENE_VARIANT_SKELETON = 1 << 6,
		SCENE_VARIANT_INSTANCING = 1 << 7,
		SCENE_VARIANT_INSTANCE_2D = 1 << 8, // MultiMesh with 2D transforms (2 rows).
		SCENE_VARIANT_INSTANCE_COLOR = 1 << 9,
		SCENE_VARIANT_INSTANCE_CUSTOM = 1 << 10,
		SCENE_VARIANT_DEPTH_ONLY = 1 << 11, // Shadow / depth pass (no lighting).
		SCENE_VARIANT_LIGHTMAP = 1 << 12, // Baked lightmap (2D texture) via UV2.
	};
	// The spatial program for a variant, compiled (uam, SD-cached) on first use.
	Shader::Program *shader_get_spatial_program(Shader *p_shader, uint32_t p_variant);
	void _free_shader_programs(Shader *p_shader);
	// Material + spatial shader ready for drawing, or null (draw with the default).
	Shader *material_get_spatial_shader(RID p_material, Material **r_material);
	RID default_spatial_shader;
	RID default_spatial_material;
	RID get_default_spatial_material(); // Created on first use.

	// sRGB-decoding image descriptor for a texture (see Texture::image_slot_srgb).
	uint32_t texture_get_srgb_slot(Texture *p_tex);

	/* LIGHTS (data for the scene renderer) */

	struct Light : public Instantiable {
		VS::LightType type = VS::LIGHT_OMNI;
		float param[VS::LIGHT_PARAM_MAX];
		Color color = Color(1, 1, 1, 1);
		Color shadow_color;
		RID projector;
		bool shadow = false;
		bool negative = false;
		bool reverse_cull = false;
		VS::LightBakeMode bake_mode = VS::LIGHT_BAKE_INDIRECT;
		uint32_t cull_mask = 0xFFFFFFFF;
		VS::LightOmniShadowMode omni_shadow_mode = VS::LIGHT_OMNI_SHADOW_DUAL_PARABOLOID;
		VS::LightOmniShadowDetail omni_shadow_detail = VS::LIGHT_OMNI_SHADOW_DETAIL_VERTICAL;
		VS::LightDirectionalShadowMode directional_shadow_mode = VS::LIGHT_DIRECTIONAL_SHADOW_ORTHOGONAL;
		VS::LightDirectionalShadowDepthRangeMode directional_range_mode = VS::LIGHT_DIRECTIONAL_SHADOW_DEPTH_RANGE_STABLE;
		bool directional_blend_splits = false;
		uint64_t version = 0;
	};
	mutable RID_Owner<Light> light_owner_dk;

	RID light_create(VS::LightType p_type);
	void light_set_color(RID p_light, const Color &p_color);
	void light_set_param(RID p_light, VS::LightParam p_param, float p_value);
	void light_set_shadow(RID p_light, bool p_enabled);
	void light_set_shadow_color(RID p_light, const Color &p_color);
	void light_set_projector(RID p_light, RID p_texture);
	void light_set_negative(RID p_light, bool p_enable);
	void light_set_cull_mask(RID p_light, uint32_t p_mask);
	void light_set_reverse_cull_face_mode(RID p_light, bool p_enabled);
	void light_set_use_gi(RID p_light, bool p_enabled);
	void light_set_bake_mode(RID p_light, VS::LightBakeMode p_bake_mode);
	void light_omni_set_shadow_mode(RID p_light, VS::LightOmniShadowMode p_mode);
	void light_omni_set_shadow_detail(RID p_light, VS::LightOmniShadowDetail p_detail);
	void light_directional_set_shadow_mode(RID p_light, VS::LightDirectionalShadowMode p_mode);
	void light_directional_set_blend_splits(RID p_light, bool p_enable);
	bool light_directional_get_blend_splits(RID p_light) const;
	void light_directional_set_shadow_depth_range_mode(RID p_light, VS::LightDirectionalShadowDepthRangeMode p_range_mode);
	VS::LightDirectionalShadowDepthRangeMode light_directional_get_shadow_depth_range_mode(RID p_light) const;
	VS::LightDirectionalShadowMode light_directional_get_shadow_mode(RID p_light);
	VS::LightOmniShadowMode light_omni_get_shadow_mode(RID p_light);
	bool light_has_shadow(RID p_light) const;
	VS::LightType light_get_type(RID p_light) const;
	AABB light_get_aabb(RID p_light) const;
	float light_get_param(RID p_light, VS::LightParam p_param);
	Color light_get_color(RID p_light);
	bool light_get_use_gi(RID p_light);
	VS::LightBakeMode light_get_bake_mode(RID p_light);
	uint64_t light_get_version(RID p_light) const;

	/* SKY (panorama background) */

	struct Sky : public RID_Data {
		RID panorama;
		int radiance_size = 0;
		// Average panorama color, used as ambient/reflection light for ambient
		// sky contribution (no radiance maps here). Computed on first use.
		bool average_valid = false;
		Color average = Color(0, 0, 0, 1);
	};
	mutable RID_Owner<Sky> sky_owner_dk;

	RID sky_create();
	void sky_set_texture(RID p_sky, RID p_panorama, int p_radiance_size);
	Color sky_get_average_color(Sky *p_sky);

	Color frame_clear_color = Color(0, 0, 0, 1); // Last clear_render_target() color.

	// BakedLightmap energy (the dummy storage drops it).
	void lightmap_capture_set_energy(RID p_capture, float p_energy);
	float lightmap_capture_get_energy(RID p_capture) const;

	double frame_time = 0.0; // TIME, set by the rasterizer each frame.

	void _update_shader(Shader *p_shader);
	void _update_spatial_shader(Shader *p_shader);
	// Compiles the shader's GLSL on device (uam, SD-cached) on first use.
	bool shader_ensure_program(Shader *p_shader);
	void _update_material(Material *p_material);
	// The material's canvas shader if it's usable for drawing (also refreshes the
	// material's packed uniforms/textures). Null -> draw with the default shader.
	Shader *material_get_canvas_shader(RID p_material, Material **r_material);
	RID texture_for_hint(ShaderLanguage::ShaderNode::Uniform::Hint p_hint) const;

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
	// The render target's back-buffer texture (same size, full mip chain).
	Texture *render_target_get_backbuffer(RenderTarget *p_rt);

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

	/* SHADER API */

	RID shader_create();
	void shader_set_code(RID p_shader, const String &p_code);
	String shader_get_code(RID p_shader) const;
	void shader_get_param_list(RID p_shader, List<PropertyInfo> *p_param_list) const;
	void shader_set_default_texture_param(RID p_shader, const StringName &p_name, RID p_texture);
	RID shader_get_default_texture_param(RID p_shader, const StringName &p_name) const;

	/* MATERIAL API */

	RID material_create();
	void material_set_render_priority(RID p_material, int priority);
	void material_set_shader(RID p_shader_material, RID p_shader);
	RID material_get_shader(RID p_shader_material) const;
	void material_set_param(RID p_material, const StringName &p_param, const Variant &p_value);
	Variant material_get_param(RID p_material, const StringName &p_param) const;
	Variant material_get_param_default(RID p_material, const StringName &p_param) const;
	void material_set_line_width(RID p_material, float p_width);
	void material_set_next_pass(RID p_material, RID p_next_material);

	/* ------------------------------------------------------------------ */
	/* 3D GEOMETRY (stage 3a, rasterizer_storage_deko3d_mesh.cpp)          */
	/* Data lives in CPU-visible GPU memory (DEKO3D_MEM_BUFFER), so it is  */
	/* written with memcpy and read back the same way (no staging).        */
	/* ------------------------------------------------------------------ */

	struct Geometry : public Instantiable {
		enum Type {
			GEOMETRY_INVALID,
			GEOMETRY_SURFACE,
			GEOMETRY_IMMEDIATE,
			GEOMETRY_MULTISURFACE,
		};
		Type type = GEOMETRY_INVALID;
		RID material;
		uint64_t last_pass = 0;
		uint32_t index = 0;
	};

	// Vertex attribute locations shared with the scene shader (same as GLES3).
	enum {
		ATTRIB_INSTANCE_XFORM0 = 8, // MultiMesh rows: 8, 9, 10.
		ATTRIB_INSTANCE_COLOR = 11,
		ATTRIB_INSTANCE_CUSTOM = 12,
	};

	struct Mesh;
	struct Surface : public Geometry {
		struct Attrib {
			bool enabled = false;
			bool integer = false; // Bones: read as uvec4 in the shader.
			uint32_t location = 0;
			uint32_t stream = 0; // 0 = positions, 1 = other attributes (split stream).
			uint32_t offset = 0; // Within its stream's vertex.
			DkVtxAttribSize size = DkVtxAttribSize_4x32;
			DkVtxAttribType dk_type = DkVtxAttribType_Float;
		};

		Attrib attribs[VS::ARRAY_MAX - 1]; // ARRAY_INDEX excluded.
		// One or two vertex streams inside vertex_mem. With split streams the
		// positions are packed first, then all other attributes.
		uint32_t stream_count = 1;
		uint32_t stream_offset[2] = { 0, 0 };
		uint32_t stream_stride[2] = { 0, 0 };

		Mesh *mesh = nullptr;
		uint32_t format = 0;
		VS::PrimitiveType primitive = VS::PRIMITIVE_POINTS;

		Deko3dAlloc vertex_mem;
		Deko3dAlloc index_mem;
		DkIdxFormat index_format = DkIdxFormat_Uint16;
		Vector<Deko3dAlloc> blend_shapes; // Same layout as vertex_mem.

		Vector<AABB> skeleton_bone_aabb;
		Vector<bool> skeleton_bone_used;
		AABB aabb;

		int array_len = 0;
		int index_array_len = 0;
		int max_bone = 0;
		int array_byte_size = 0;
		int index_array_byte_size = 0;

		Surface() { type = GEOMETRY_SURFACE; }
	};

	struct MultiMesh;
	struct Mesh : public Instantiable {
		Vector<Surface *> surfaces;
		int blend_shape_count = 0;
		VS::BlendShapeMode blend_shape_mode = VS::BLEND_SHAPE_MODE_NORMALIZED;
		PoolRealArray blend_shape_values;
		AABB custom_aabb;
		mutable uint64_t last_pass = 0;
		SelfList<MultiMesh>::List multimeshes;

		void update_multimeshes();
	};

	struct MultiMesh : public Instantiable {
		RID mesh;
		int size = 0;
		VS::MultimeshTransformFormat transform_format = VS::MULTIMESH_TRANSFORM_2D;
		VS::MultimeshColorFormat color_format = VS::MULTIMESH_COLOR_NONE;
		VS::MultimeshCustomDataFormat custom_data_format = VS::MULTIMESH_CUSTOM_DATA_NONE;
		Vector<float> data; // CPU copy, GLES3 layout (xform rows, color, custom).
		AABB aabb;
		SelfList<MultiMesh> update_list;
		SelfList<MultiMesh> mesh_list;
		// GPU copy of `data`, replaced (old one freed deferred) on every change, so
		// frames in flight keep reading the version they were recorded with.
		Deko3dAlloc buffer;
		int visible_instances = -1;

		int xform_floats = 0;
		int color_floats = 0;
		int custom_data_floats = 0;

		bool dirty_aabb = true;
		bool dirty_data = true;

		MMInterpolator interpolator;
		LocalVector<RID> linked_canvas_items;

		int stride_floats() const { return xform_floats + color_floats + custom_data_floats; }

		MultiMesh() :
				update_list(this),
				mesh_list(this) {}
	};

	struct Immediate : public Geometry {
		struct Chunk {
			RID texture;
			VS::PrimitiveType primitive = VS::PRIMITIVE_POINTS;
			Vector<Vector3> vertices;
			Vector<Vector3> normals;
			Vector<Plane> tangents;
			Vector<Color> colors;
			Vector<Vector2> uvs;
			Vector<Vector2> uvs2;
		};

		List<Chunk> chunks; // Streamed through the frame ring when drawn.
		bool building = false;
		int mask = 0;
		AABB aabb;

		Immediate() { type = GEOMETRY_IMMEDIATE; }
	};

	struct Skeleton : public RID_Data {
		bool use_2d = false;
		int size = 0;
		uint32_t revision = 1;
		// GLES3 bone-texture layout: 256 bones per row block, 3 (3D) or 2 (2D) rows
		// of vec4 each. Kept as-is so the same indexing works on CPU and GPU.
		Vector<float> skel_texture;
		Deko3dAlloc buffer; // GPU copy, replaced on change like MultiMesh::buffer.
		SelfList<Skeleton> update_list;
		Set<RasterizerScene::InstanceBase *> instances;

		Transform2D base_transform_2d;
		LocalVector<RID> linked_canvas_items;

		Skeleton() :
				update_list(this) {}
	};

	mutable RID_Owner<Mesh> mesh_owner_dk;
	mutable RID_Owner<MultiMesh> multimesh_owner_dk;
	mutable RID_Owner<Immediate> immediate_owner_dk;
	mutable RID_Owner<Skeleton> skeleton_owner_dk;

	SelfList<MultiMesh>::List multimesh_update_list;
	SelfList<Skeleton>::List skeleton_update_list;

	Vector3 chunk_normal;
	Plane chunk_tangent;
	Color chunk_color;
	Vector2 chunk_uv;
	Vector2 chunk_uv2;

	struct GeometryInfo {
		uint64_t vertex_mem = 0;
		int surfaces = 0;
	} geometry_info;

	static DkPrimitive dk_primitive(VS::PrimitiveType p_primitive);
	void _surface_free(Surface *p_surface);
	// Copies a Deko3dAlloc into a fresh PoolVector (reads CPU-visible GPU memory).
	static PoolVector<uint8_t> _read_alloc(const Deko3dAlloc &p_alloc, int p_size);
	// Replaces r_alloc with a new allocation holding p_data (old one freed deferred).
	void _replace_buffer(Deko3dAlloc &r_alloc, const void *p_data, uint32_t p_size);

	void update_dirty_multimeshes();
	void update_dirty_skeletons();
	void update_dirty_resources();

	/* MESH API */

	RID mesh_create();
	void mesh_add_surface(RID p_mesh, uint32_t p_format, VS::PrimitiveType p_primitive, const PoolVector<uint8_t> &p_array, int p_vertex_count, const PoolVector<uint8_t> &p_index_array, int p_index_count, const AABB &p_aabb, const Vector<PoolVector<uint8_t>> &p_blend_shapes = Vector<PoolVector<uint8_t>>(), const Vector<AABB> &p_bone_aabbs = Vector<AABB>());
	void mesh_set_blend_shape_count(RID p_mesh, int p_amount);
	int mesh_get_blend_shape_count(RID p_mesh) const;
	void mesh_set_blend_shape_mode(RID p_mesh, VS::BlendShapeMode p_mode);
	VS::BlendShapeMode mesh_get_blend_shape_mode(RID p_mesh) const;
	void mesh_set_blend_shape_values(RID p_mesh, PoolVector<float> p_values);
	PoolVector<float> mesh_get_blend_shape_values(RID p_mesh) const;
	void mesh_surface_update_region(RID p_mesh, int p_surface, int p_offset, const PoolVector<uint8_t> &p_data);
	void mesh_surface_set_material(RID p_mesh, int p_surface, RID p_material);
	RID mesh_surface_get_material(RID p_mesh, int p_surface) const;
	int mesh_surface_get_array_len(RID p_mesh, int p_surface) const;
	int mesh_surface_get_array_index_len(RID p_mesh, int p_surface) const;
	PoolVector<uint8_t> mesh_surface_get_array(RID p_mesh, int p_surface) const;
	PoolVector<uint8_t> mesh_surface_get_index_array(RID p_mesh, int p_surface) const;
	uint32_t mesh_surface_get_format(RID p_mesh, int p_surface) const;
	VS::PrimitiveType mesh_surface_get_primitive_type(RID p_mesh, int p_surface) const;
	AABB mesh_surface_get_aabb(RID p_mesh, int p_surface) const;
	Vector<PoolVector<uint8_t>> mesh_surface_get_blend_shapes(RID p_mesh, int p_surface) const;
	Vector<AABB> mesh_surface_get_skeleton_aabb(RID p_mesh, int p_surface) const;
	void mesh_remove_surface(RID p_mesh, int p_surface);
	int mesh_get_surface_count(RID p_mesh) const;
	void mesh_set_custom_aabb(RID p_mesh, const AABB &p_aabb);
	AABB mesh_get_custom_aabb(RID p_mesh) const;
	AABB mesh_get_aabb(RID p_mesh, RID p_skeleton) const;
	void mesh_clear(RID p_mesh);

	/* MULTIMESH API */

	RID _multimesh_create();
	void _multimesh_allocate(RID p_multimesh, int p_instances, VS::MultimeshTransformFormat p_transform_format, VS::MultimeshColorFormat p_color_format, VS::MultimeshCustomDataFormat p_data_format = VS::MULTIMESH_CUSTOM_DATA_NONE);
	int _multimesh_get_instance_count(RID p_multimesh) const;
	void _multimesh_set_mesh(RID p_multimesh, RID p_mesh);
	void _multimesh_instance_set_transform(RID p_multimesh, int p_index, const Transform &p_transform);
	void _multimesh_instance_set_transform_2d(RID p_multimesh, int p_index, const Transform2D &p_transform);
	void _multimesh_instance_set_color(RID p_multimesh, int p_index, const Color &p_color);
	void _multimesh_instance_set_custom_data(RID p_multimesh, int p_index, const Color &p_custom_data);
	RID _multimesh_get_mesh(RID p_multimesh) const;
	Transform _multimesh_instance_get_transform(RID p_multimesh, int p_index) const;
	Transform2D _multimesh_instance_get_transform_2d(RID p_multimesh, int p_index) const;
	Color _multimesh_instance_get_color(RID p_multimesh, int p_index) const;
	Color _multimesh_instance_get_custom_data(RID p_multimesh, int p_index) const;
	void _multimesh_set_as_bulk_array(RID p_multimesh, const PoolVector<float> &p_array);
	void _multimesh_set_visible_instances(RID p_multimesh, int p_visible);
	int _multimesh_get_visible_instances(RID p_multimesh) const;
	AABB _multimesh_get_aabb(RID p_multimesh) const;
	MMInterpolator *_multimesh_get_interpolator(RID p_multimesh) const;
	void multimesh_attach_canvas_item(RID p_multimesh, RID p_canvas_item, bool p_attach);

	/* IMMEDIATE API */

	RID immediate_create();
	void immediate_begin(RID p_immediate, VS::PrimitiveType p_primitive, RID p_texture = RID());
	void immediate_vertex(RID p_immediate, const Vector3 &p_vertex);
	void immediate_normal(RID p_immediate, const Vector3 &p_normal);
	void immediate_tangent(RID p_immediate, const Plane &p_tangent);
	void immediate_color(RID p_immediate, const Color &p_color);
	void immediate_uv(RID p_immediate, const Vector2 &tex_uv);
	void immediate_uv2(RID p_immediate, const Vector2 &tex_uv);
	void immediate_end(RID p_immediate);
	void immediate_clear(RID p_immediate);
	void immediate_set_material(RID p_immediate, RID p_material);
	RID immediate_get_material(RID p_immediate) const;
	AABB immediate_get_aabb(RID p_immediate) const;

	/* SKELETON API */

	RID skeleton_create();
	void skeleton_allocate(RID p_skeleton, int p_bones, bool p_2d_skeleton = false);
	int skeleton_get_bone_count(RID p_skeleton) const;
	void skeleton_bone_set_transform(RID p_skeleton, int p_bone, const Transform &p_transform);
	Transform skeleton_bone_get_transform(RID p_skeleton, int p_bone) const;
	void skeleton_bone_set_transform_2d(RID p_skeleton, int p_bone, const Transform2D &p_transform);
	Transform2D skeleton_bone_get_transform_2d(RID p_skeleton, int p_bone) const;
	void skeleton_set_base_transform_2d(RID p_skeleton, const Transform2D &p_base_transform);
	uint32_t skeleton_get_revision(RID p_skeleton) const;
	void skeleton_attach_canvas_item(RID p_skeleton, RID p_canvas_item, bool p_attach);

	/* INSTANCES */

	void instance_add_skeleton(RID p_skeleton, RasterizerScene::InstanceBase *p_instance);
	void instance_remove_skeleton(RID p_skeleton, RasterizerScene::InstanceBase *p_instance);
	void instance_add_dependency(RID p_base, RasterizerScene::InstanceBase *p_instance);
	void instance_remove_dependency(RID p_base, RasterizerScene::InstanceBase *p_instance);
	VS::InstanceType get_base_type(RID p_rid) const;
	// Frees mesh/multimesh/immediate/skeleton RIDs; false if not one of those.
	bool _free_geometry(RID p_rid);

	/* RENDER TARGET DEPTH (for 3D) */

	// Allocated on first use, so 2D-only viewports never pay for one.
	bool render_target_ensure_depth(RenderTarget *p_rt);
	void _render_target_free_depth(RenderTarget *p_rt);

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
