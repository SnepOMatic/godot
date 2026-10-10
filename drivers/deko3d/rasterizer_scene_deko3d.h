/**************************************************************************/
/*  rasterizer_scene_deko3d.h                                             */
/**************************************************************************/
/* Stage 3: 3D scene renderer for the deko3d rasterizer. Single forward   */
/* pass straight into the viewport's render target (+ depth): sky/clear,  */
/* opaque list, transparent list. Environment: background, ambient, fog,  */
/* tonemap/adjustments. Lights: directional (4), omni/spot (8 per object). */
/* Not yet: shadows, reflection probes, GI, glow/DOF/SSAO/SSR, particles. */
/**************************************************************************/

#ifndef RASTERIZER_SCENE_DEKO3D_H
#define RASTERIZER_SCENE_DEKO3D_H

#ifdef DEKO3D_ENABLED

#include "rasterizer_storage_deko3d.h"

class RasterizerCanvasDeko3d;

class RasterizerSceneDeko3d : public RasterizerSceneDummy {
public:
	typedef RasterizerStorageDeko3d::Shader Shader;
	typedef RasterizerStorageDeko3d::Material Material;

	RasterizerStorageDeko3d *storage = nullptr;
	Deko3dContext *ctx = nullptr;
	RasterizerCanvasDeko3d *canvas = nullptr;

	uint64_t render_pass = 0;

	/* ENVIRONMENT */

	struct Environment : public RID_Data {
		VS::EnvironmentBG bg_mode = VS::ENV_BG_CLEAR_COLOR;
		RID sky;
		float sky_custom_fov = 0.0;
		Basis sky_orientation;
		Color bg_color;
		float bg_energy = 1.0;
		int canvas_max_layer = 0;
		Color ambient_color;
		float ambient_energy = 1.0;
		float ambient_sky_contribution = 0.0;

		VS::EnvironmentToneMapper tone_mapper = VS::ENV_TONE_MAPPER_LINEAR;
		float tone_mapper_exposure = 1.0;
		float tone_mapper_exposure_white = 1.0;

		bool adjustments_enabled = false;
		float adjustments_brightness = 1.0;
		float adjustments_contrast = 1.0;
		float adjustments_saturation = 1.0;

		bool fog_enabled = false;
		Color fog_color = Color(0.5, 0.5, 0.5);
		Color fog_sun_color = Color(0.8, 0.8, 0.0);
		float fog_sun_amount = 0.0;
		bool fog_depth_enabled = true;
		float fog_depth_begin = 10.0;
		float fog_depth_end = 0.0;
		float fog_depth_curve = 1.0;
		bool fog_transmit_enabled = true;
		float fog_transmit_curve = 1.0;
		bool fog_height_enabled = false;
		float fog_height_min = 0.0;
		float fog_height_max = 100.0;
		float fog_height_curve = 1.0;
	};
	mutable RID_Owner<Environment> environment_owner;

	RID environment_create();
	void environment_set_background(RID p_env, VS::EnvironmentBG p_bg);
	void environment_set_sky(RID p_env, RID p_sky);
	void environment_set_sky_custom_fov(RID p_env, float p_scale);
	void environment_set_sky_orientation(RID p_env, const Basis &p_orientation);
	void environment_set_bg_color(RID p_env, const Color &p_color);
	void environment_set_bg_energy(RID p_env, float p_energy);
	void environment_set_canvas_max_layer(RID p_env, int p_max_layer);
	void environment_set_ambient_light(RID p_env, const Color &p_color, float p_energy = 1.0, float p_sky_contribution = 0.0);
	void environment_set_tonemap(RID p_env, VS::EnvironmentToneMapper p_tone_mapper, float p_exposure, float p_white, bool p_auto_exposure, float p_min_luminance, float p_max_luminance, float p_auto_exp_speed, float p_auto_exp_scale);
	void environment_set_adjustment(RID p_env, bool p_enable, float p_brightness, float p_contrast, float p_saturation, RID p_ramp);
	void environment_set_fog(RID p_env, bool p_enable, const Color &p_color, const Color &p_sun_color, float p_sun_amount);
	void environment_set_fog(RID p_env, bool p_enable, float p_begin, float p_end, RID p_gradient_texture) {}
	void environment_set_fog_depth(RID p_env, bool p_enable, float p_depth_begin, float p_depth_end, float p_depth_curve, bool p_transmit, float p_transmit_curve);
	void environment_set_fog_height(RID p_env, bool p_enable, float p_min_height, float p_max_height, float p_height_curve);
	bool is_environment(RID p_env);
	VS::EnvironmentBG environment_get_background(RID p_env);
	int environment_get_canvas_max_layer(RID p_env);

	/* LIGHT INSTANCES */

	struct LightInstance : public RID_Data {
		RID light;
		RasterizerStorageDeko3d::Light *light_ptr = nullptr;
		Transform transform;
		int light_index = -1; // Index in its UBO array for this pass.
		uint64_t last_pass = 0;
	};
	mutable RID_Owner<LightInstance> light_instance_owner;

	RID light_instance_create(RID p_light);
	void light_instance_set_transform(RID p_light_instance, const Transform &p_transform);
	void light_instance_set_shadow_transform(RID p_light_instance, const CameraMatrix &p_projection, const Transform &p_transform, float p_far, float p_split, int p_pass, float p_bias_scale = 1.0) {}
	void light_instance_mark_visible(RID p_light_instance) {}

	/* RENDERING */

	struct Element {
		InstanceBase *instance = nullptr;
		RasterizerStorageDeko3d::Geometry *geometry = nullptr; // Surface or Immediate.
		RasterizerStorageDeko3d::MultiMesh *multimesh = nullptr;
		Shader *shader = nullptr;
		Material *material = nullptr;
		bool mirror = false;
		bool no_cull = false;
		int priority = 0;
	};
	LocalVector<Element> opaque_list;
	LocalVector<Element> alpha_list;

	// Pass state.
	RasterizerStorageDeko3d::RenderTarget *current_rt = nullptr;
	float clip_y_sign = 1.0f;
	bool rt_transparent = false;
	bool used_screen_texture = false;
	DkGpuAddr scene_ubo = 0;
	DkGpuAddr lights_ubo = 0;
	Transform camera_inverse;
	int directional_count = 0;

	// Bound-state cache (reset when targets are (re)bound).
	const Shader::Program *bound_program = nullptr;
	const Material *bound_material = nullptr;
	int bound_blend = -2;
	int bound_cull = -1; // DkFace
	int bound_front_face = -1;
	int bound_depth = -1; // bits: test | write << 1

	// Sky.
	bool sky_shaders_ok = false;
	dk::Shader sky_vertex;
	dk::Shader sky_fragment;
	Deko3dAlloc sky_vertex_code;
	Deko3dAlloc sky_fragment_code;

	void _add_geometry(RasterizerStorageDeko3d::Geometry *p_geometry, InstanceBase *p_instance, RasterizerStorageDeko3d::MultiMesh *p_multimesh, RID p_material_src);
	void _add_geometry_with_material(RasterizerStorageDeko3d::Geometry *p_geometry, InstanceBase *p_instance, RasterizerStorageDeko3d::MultiMesh *p_multimesh, Shader *p_shader, Material *p_material);
	void _fill_render_list(InstanceBase **p_cull_result, int p_cull_count);
	void _setup_lights(RID *p_light_cull_result, int p_light_cull_count);
	void _setup_environment(Environment *p_env, const CameraMatrix &p_projection, const Transform &p_cam_transform);
	bool _bind_targets(bool p_clear_depth);
	void _draw_sky(Environment *p_env, const CameraMatrix &p_projection, const Transform &p_cam_transform);
	void _render_list(LocalVector<Element> &p_list, bool p_alpha_pass);
	void _render_element(const Element &p_e, bool p_alpha_pass);
	void _set_blend(int p_mode);
	void _set_raster(int p_cull, bool p_cw);
	void _set_depth(bool p_test, bool p_write);
	void _bind_material(Shader *p_shader, Material *p_material);

	void render_scene(const Transform &p_cam_transform, const CameraMatrix &p_cam_projection, const int p_eye, bool p_cam_ortogonal, InstanceBase **p_cull_result, int p_cull_count, RID *p_light_cull_result, int p_light_cull_count, RID *p_reflection_probe_cull_result, int p_reflection_probe_cull_count, RID p_environment, RID p_shadow_atlas, RID p_reflection_atlas, RID p_reflection_probe, int p_reflection_probe_pass);
	void set_scene_pass(uint64_t p_pass) { render_pass = p_pass; }

	bool free(RID p_rid);

	void initialize(RasterizerStorageDeko3d *p_storage, Deko3dContext *p_ctx, RasterizerCanvasDeko3d *p_canvas);
	void finalize();
};

#endif // DEKO3D_ENABLED

#endif // RASTERIZER_SCENE_DEKO3D_H
