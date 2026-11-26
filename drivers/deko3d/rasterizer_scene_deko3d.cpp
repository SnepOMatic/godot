/**************************************************************************/
/*  rasterizer_scene_deko3d.cpp                                           */
/**************************************************************************/
/* Stage 3: 3D rendering for the deko3d rasterizer (see the header).      */
/* Mirrors RasterizerSceneGLES3's forward path: render list building,     */
/* material selection, light/environment uniforms, sky.                   */
/**************************************************************************/

#ifdef DEKO3D_ENABLED

#include "rasterizer_scene_deko3d.h"

#include "deko3d_scene_glsl.h"
#include "rasterizer_canvas_deko3d.h"

#include "core/os/os.h"
#include "core/sort_array.h"
#include "servers/visual/visual_server_raster.h"

#include <string.h>

// Winding sense after the clip-space Y flip. Verified on hardware (Paint Gal
// Adventures title scene): with 0, meshes came out inside-out — back faces drawn,
// one-sided ground/backdrop meshes culled away entirely — so it's 1.
#define DEKO3D_SCENE_SWAP_FRONT_FACE 1

static void _store_transform(const Transform &p_mtx, float *p_array) {
	p_array[0] = p_mtx.basis.elements[0][0];
	p_array[1] = p_mtx.basis.elements[1][0];
	p_array[2] = p_mtx.basis.elements[2][0];
	p_array[3] = 0;
	p_array[4] = p_mtx.basis.elements[0][1];
	p_array[5] = p_mtx.basis.elements[1][1];
	p_array[6] = p_mtx.basis.elements[2][1];
	p_array[7] = 0;
	p_array[8] = p_mtx.basis.elements[0][2];
	p_array[9] = p_mtx.basis.elements[1][2];
	p_array[10] = p_mtx.basis.elements[2][2];
	p_array[11] = 0;
	p_array[12] = p_mtx.origin.x;
	p_array[13] = p_mtx.origin.y;
	p_array[14] = p_mtx.origin.z;
	p_array[15] = 1;
}

static void _store_camera(const CameraMatrix &p_mtx, float *p_array) {
	for (int i = 0; i < 4; i++) {
		for (int j = 0; j < 4; j++) {
			p_array[i * 4 + j] = p_mtx.matrix[i][j];
		}
	}
}

static void _store_color(const Color &p_color, float *p_array) {
	p_array[0] = p_color.r;
	p_array[1] = p_color.g;
	p_array[2] = p_color.b;
	p_array[3] = p_color.a;
}

/* ---------------------------------------------------------------------- */
/* Environment                                                            */
/* ---------------------------------------------------------------------- */

RID RasterizerSceneDeko3d::environment_create() {
	Environment *env = memnew(Environment);
	return environment_owner.make_rid(env);
}

#define ENV_GET                                               \
	Environment *env = environment_owner.getornull(p_env);    \
	ERR_FAIL_COND(!env)

void RasterizerSceneDeko3d::environment_set_background(RID p_env, VS::EnvironmentBG p_bg) {
	ENV_GET;
	env->bg_mode = p_bg;
}

void RasterizerSceneDeko3d::environment_set_sky(RID p_env, RID p_sky) {
	ENV_GET;
	env->sky = p_sky;
}

void RasterizerSceneDeko3d::environment_set_sky_custom_fov(RID p_env, float p_scale) {
	ENV_GET;
	env->sky_custom_fov = p_scale;
}

void RasterizerSceneDeko3d::environment_set_sky_orientation(RID p_env, const Basis &p_orientation) {
	ENV_GET;
	env->sky_orientation = p_orientation;
}

void RasterizerSceneDeko3d::environment_set_bg_color(RID p_env, const Color &p_color) {
	ENV_GET;
	env->bg_color = p_color;
}

void RasterizerSceneDeko3d::environment_set_bg_energy(RID p_env, float p_energy) {
	ENV_GET;
	env->bg_energy = p_energy;
}

void RasterizerSceneDeko3d::environment_set_canvas_max_layer(RID p_env, int p_max_layer) {
	ENV_GET;
	env->canvas_max_layer = p_max_layer;
}

void RasterizerSceneDeko3d::environment_set_ambient_light(RID p_env, const Color &p_color, float p_energy, float p_sky_contribution) {
	ENV_GET;
	env->ambient_color = p_color;
	env->ambient_energy = p_energy;
	env->ambient_sky_contribution = p_sky_contribution;
}

void RasterizerSceneDeko3d::environment_set_tonemap(RID p_env, VS::EnvironmentToneMapper p_tone_mapper, float p_exposure, float p_white, bool p_auto_exposure, float p_min_luminance, float p_max_luminance, float p_auto_exp_speed, float p_auto_exp_scale) {
	ENV_GET;
	env->tone_mapper = p_tone_mapper;
	env->tone_mapper_exposure = p_exposure;
	env->tone_mapper_exposure_white = p_white;
}

void RasterizerSceneDeko3d::environment_set_adjustment(RID p_env, bool p_enable, float p_brightness, float p_contrast, float p_saturation, RID p_ramp) {
	ENV_GET;
	env->adjustments_enabled = p_enable;
	env->adjustments_brightness = p_brightness;
	env->adjustments_contrast = p_contrast;
	env->adjustments_saturation = p_saturation;
}

void RasterizerSceneDeko3d::environment_set_fog(RID p_env, bool p_enable, const Color &p_color, const Color &p_sun_color, float p_sun_amount) {
	ENV_GET;
	env->fog_enabled = p_enable;
	env->fog_color = p_color;
	env->fog_sun_color = p_sun_color;
	env->fog_sun_amount = p_sun_amount;
}

void RasterizerSceneDeko3d::environment_set_fog_depth(RID p_env, bool p_enable, float p_depth_begin, float p_depth_end, float p_depth_curve, bool p_transmit, float p_transmit_curve) {
	ENV_GET;
	env->fog_depth_enabled = p_enable;
	env->fog_depth_begin = p_depth_begin;
	env->fog_depth_end = p_depth_end;
	env->fog_depth_curve = p_depth_curve;
	env->fog_transmit_enabled = p_transmit;
	env->fog_transmit_curve = p_transmit_curve;
}

void RasterizerSceneDeko3d::environment_set_fog_height(RID p_env, bool p_enable, float p_min_height, float p_max_height, float p_height_curve) {
	ENV_GET;
	env->fog_height_enabled = p_enable;
	env->fog_height_min = p_min_height;
	env->fog_height_max = p_max_height;
	env->fog_height_curve = p_height_curve;
}

#undef ENV_GET

bool RasterizerSceneDeko3d::is_environment(RID p_env) {
	return environment_owner.owns(p_env);
}

VS::EnvironmentBG RasterizerSceneDeko3d::environment_get_background(RID p_env) {
	const Environment *env = environment_owner.getornull(p_env);
	ERR_FAIL_COND_V(!env, VS::ENV_BG_MAX);
	return env->bg_mode;
}

int RasterizerSceneDeko3d::environment_get_canvas_max_layer(RID p_env) {
	const Environment *env = environment_owner.getornull(p_env);
	ERR_FAIL_COND_V(!env, -1);
	return env->canvas_max_layer;
}

/* ---------------------------------------------------------------------- */
/* Light instances                                                        */
/* ---------------------------------------------------------------------- */

RID RasterizerSceneDeko3d::light_instance_create(RID p_light) {
	LightInstance *li = memnew(LightInstance);
	li->light = p_light;
	li->light_ptr = storage->light_owner_dk.getornull(p_light);
	if (!li->light_ptr) {
		memdelete(li);
		ERR_FAIL_V_MSG(RID(), "deko3d: light instance for an unknown light.");
	}
	return light_instance_owner.make_rid(li);
}

void RasterizerSceneDeko3d::light_instance_set_transform(RID p_light_instance, const Transform &p_transform) {
	LightInstance *li = light_instance_owner.getornull(p_light_instance);
	ERR_FAIL_COND(!li);
	li->transform = p_transform;
}

/* ---------------------------------------------------------------------- */
/* Render list                                                            */
/* ---------------------------------------------------------------------- */

void RasterizerSceneDeko3d::_add_geometry(RasterizerStorageDeko3d::Geometry *p_geometry, InstanceBase *p_instance, RasterizerStorageDeko3d::MultiMesh *p_multimesh, RID p_material_src) {
	Material *m = nullptr;
	Shader *s = storage->material_get_spatial_shader(p_material_src, &m);
	if (!s) {
		s = storage->material_get_spatial_shader(storage->get_default_spatial_material(), &m);
	}
	if (!s) {
		return;
	}
	_add_geometry_with_material(p_geometry, p_instance, p_multimesh, s, m);

	// next_pass chain, then the overlay material and its chain (as GLES3).
	for (int chain = 0; chain < 2; chain++) {
		RID next = chain == 0 ? m->next_pass : p_instance->material_overlay;
		int guard = 0;
		while (next.is_valid() && guard++ < 8) {
			Material *nm = nullptr;
			Shader *ns = storage->material_get_spatial_shader(next, &nm);
			if (!ns) {
				break;
			}
			_add_geometry_with_material(p_geometry, p_instance, p_multimesh, ns, nm);
			next = nm->next_pass;
		}
	}
}

void RasterizerSceneDeko3d::_add_geometry_with_material(RasterizerStorageDeko3d::Geometry *p_geometry, InstanceBase *p_instance, RasterizerStorageDeko3d::MultiMesh *p_multimesh, Shader *p_shader, Material *p_material) {
	const Shader::Spatial &sp = p_shader->spatial;
	const bool has_base_alpha = (sp.uses_alpha && !sp.uses_alpha_scissor) || sp.uses_screen_texture || sp.uses_depth_texture;
	const bool has_blend_alpha = p_shader->blend_mode != Shader::BLEND_MIX;
	const bool has_alpha = has_base_alpha || has_blend_alpha || sp.no_depth_test;

	Element e;
	e.instance = p_instance;
	e.geometry = p_geometry;
	e.multimesh = p_multimesh;
	e.shader = p_shader;
	e.material = p_material;
	e.priority = p_material->render_priority;
	e.mirror = p_instance->mirror;
	if (sp.cull_mode == Shader::CULL_DISABLED) {
		e.no_cull = true;
		e.mirror = false;
	} else if (sp.cull_mode == Shader::CULL_FRONT) {
		e.mirror = !e.mirror;
	}
	if (sp.uses_screen_texture) {
		used_screen_texture = true;
	}
	if (p_shader->uses_time) {
		VisualServerRaster::redraw_request(false);
	}
	if (has_alpha) {
		alpha_list.push_back(e);
	} else {
		opaque_list.push_back(e);
	}
}

void RasterizerSceneDeko3d::_fill_render_list(InstanceBase **p_cull_result, int p_cull_count) {
	opaque_list.clear();
	alpha_list.clear();
	used_screen_texture = false;

	for (int i = 0; i < p_cull_count; i++) {
		InstanceBase *inst = p_cull_result[i];
		switch (inst->base_type) {
			case VS::INSTANCE_MESH: {
				RasterizerStorageDeko3d::Mesh *mesh = storage->mesh_owner_dk.getornull(inst->base);
				ERR_CONTINUE(!mesh);
				const int ssize = mesh->surfaces.size();
				for (int j = 0; j < ssize; j++) {
					RasterizerStorageDeko3d::Surface *s = mesh->surfaces[j];
					RID mat = inst->material_override.is_valid() ? inst->material_override : (j < inst->materials.size() && inst->materials[j].is_valid() ? inst->materials[j] : s->material);
					_add_geometry(s, inst, nullptr, mat);
				}
			} break;
			case VS::INSTANCE_MULTIMESH: {
				RasterizerStorageDeko3d::MultiMesh *mm = storage->multimesh_owner_dk.getornull(inst->base);
				ERR_CONTINUE(!mm);
				const int count = mm->visible_instances >= 0 ? MIN(mm->visible_instances, mm->size) : mm->size;
				if (count <= 0 || !mm->buffer.is_valid()) {
					continue;
				}
				RasterizerStorageDeko3d::Mesh *mesh = storage->mesh_owner_dk.getornull(mm->mesh);
				if (!mesh) {
					continue;
				}
				const int ssize = mesh->surfaces.size();
				for (int j = 0; j < ssize; j++) {
					RasterizerStorageDeko3d::Surface *s = mesh->surfaces[j];
					RID mat = inst->material_override.is_valid() ? inst->material_override : s->material;
					_add_geometry(s, inst, mm, mat);
				}
			} break;
			case VS::INSTANCE_IMMEDIATE: {
				RasterizerStorageDeko3d::Immediate *im = storage->immediate_owner_dk.getornull(inst->base);
				ERR_CONTINUE(!im);
				if (im->chunks.empty()) {
					continue;
				}
				RID mat = inst->material_override.is_valid() ? inst->material_override : im->material;
				_add_geometry(im, inst, nullptr, mat);
			} break;
			default: {
				// Particles, probes, etc.: not rendered (yet).
			} break;
		}
	}
}

struct _Deko3dOpaqueSort {
	_FORCE_INLINE_ bool operator()(const RasterizerSceneDeko3d::Element &A, const RasterizerSceneDeko3d::Element &B) const {
		if (A.priority != B.priority) {
			return A.priority < B.priority;
		}
		if (A.shader != B.shader) {
			return A.shader < B.shader;
		}
		if (A.material != B.material) {
			return A.material < B.material;
		}
		return A.geometry < B.geometry;
	}
};

struct _Deko3dAlphaSort {
	_FORCE_INLINE_ bool operator()(const RasterizerSceneDeko3d::Element &A, const RasterizerSceneDeko3d::Element &B) const {
		if (A.priority != B.priority) {
			return A.priority < B.priority;
		}
		return A.instance->depth > B.instance->depth; // Far to near.
	}
};

/* ---------------------------------------------------------------------- */
/* Lights + environment uniforms                                          */
/* ---------------------------------------------------------------------- */

void RasterizerSceneDeko3d::_setup_lights(RID *p_light_cull_result, int p_light_cull_count) {
	void *cpu = nullptr;
	lights_ubo = ctx->ring_alloc(sizeof(Deko3dLightsUBO), DK_UNIFORM_BUF_ALIGNMENT, &cpu);
	directional_count = 0;
	if (!cpu) {
		return;
	}
	Deko3dLightsUBO *ubo = (Deko3dLightsUBO *)cpu;
	int omni_count = 0;
	int spot_count = 0;

	for (int i = 0; i < p_light_cull_count; i++) {
		LightInstance *li = light_instance_owner.getornull(p_light_cull_result[i]);
		if (!li || !li->light_ptr) {
			continue;
		}
		const RasterizerStorageDeko3d::Light *light = li->light_ptr;
		Deko3dLightData d;
		memset(&d, 0, sizeof(d));

		// Same scaling as GLES3: linear color * energy * PI (the BRDF divides by PI).
		const float sign = light->negative ? -1.0 : 1.0;
		const Color lc = light->color.to_linear();
		const float energy = sign * light->param[VS::LIGHT_PARAM_ENERGY] * Math_PI;
		d.color_energy[0] = lc.r * energy;
		d.color_energy[1] = lc.g * energy;
		d.color_energy[2] = lc.b * energy;
		d.params[2] = light->param[VS::LIGHT_PARAM_SPECULAR];
		_store_color(light->shadow_color.to_linear(), d.shadow_color_contact);

		li->light_index = -1;
		switch (light->type) {
			case VS::LIGHT_DIRECTIONAL: {
				if (directional_count >= DEKO3D_SCENE_MAX_DIRECTIONAL) {
					break;
				}
				Vector3 dir = camera_inverse.basis.xform(li->transform.basis.xform(Vector3(0, 0, -1))).normalized();
				d.direction_attenuation[0] = dir.x;
				d.direction_attenuation[1] = dir.y;
				d.direction_attenuation[2] = dir.z;
				d.direction_attenuation[3] = 1.0;
				li->light_index = directional_count;
				ubo->directional[directional_count++] = d;
			} break;
			case VS::LIGHT_OMNI: {
				if (omni_count >= DEKO3D_SCENE_MAX_OMNI) {
					break;
				}
				Vector3 pos = camera_inverse.xform(li->transform.origin);
				d.pos_inv_radius[0] = pos.x;
				d.pos_inv_radius[1] = pos.y;
				d.pos_inv_radius[2] = pos.z;
				d.pos_inv_radius[3] = 1.0 / MAX(0.001, light->param[VS::LIGHT_PARAM_RANGE]);
				d.direction_attenuation[3] = light->param[VS::LIGHT_PARAM_ATTENUATION];
				li->light_index = omni_count;
				ubo->omni[omni_count++] = d;
			} break;
			case VS::LIGHT_SPOT: {
				if (spot_count >= DEKO3D_SCENE_MAX_SPOT) {
					break;
				}
				Vector3 pos = camera_inverse.xform(li->transform.origin);
				d.pos_inv_radius[0] = pos.x;
				d.pos_inv_radius[1] = pos.y;
				d.pos_inv_radius[2] = pos.z;
				d.pos_inv_radius[3] = 1.0 / MAX(0.001, light->param[VS::LIGHT_PARAM_RANGE]);
				Vector3 dir = camera_inverse.basis.xform(li->transform.basis.xform(Vector3(0, 0, -1))).normalized();
				d.direction_attenuation[0] = dir.x;
				d.direction_attenuation[1] = dir.y;
				d.direction_attenuation[2] = dir.z;
				d.direction_attenuation[3] = light->param[VS::LIGHT_PARAM_ATTENUATION];
				d.params[0] = light->param[VS::LIGHT_PARAM_SPOT_ATTENUATION];
				d.params[1] = Math::cos(Math::deg2rad(light->param[VS::LIGHT_PARAM_SPOT_ANGLE]));
				li->light_index = spot_count;
				ubo->spot[spot_count++] = d;
			} break;
		}
		li->last_pass = render_pass;
	}
}

void RasterizerSceneDeko3d::_setup_environment(Environment *p_env, const CameraMatrix &p_projection, const Transform &p_cam_transform) {
	void *cpu = nullptr;
	scene_ubo = ctx->ring_alloc(sizeof(Deko3dSceneUBO), DK_UNIFORM_BUF_ALIGNMENT, &cpu);
	if (!cpu) {
		return;
	}
	Deko3dSceneUBO *u = (Deko3dSceneUBO *)cpu;
	memset(u, 0, sizeof(*u));

	_store_camera(p_projection, u->projection_matrix);
	_store_camera(p_projection.inverse(), u->inv_projection_matrix);
	_store_transform(p_cam_transform, u->camera_matrix);
	_store_transform(camera_inverse, u->camera_inverse_matrix);

	const int w = current_rt ? current_rt->width : ctx->get_width();
	const int h = current_rt ? current_rt->height : ctx->get_height();
	u->params0[2] = storage->frame_time;
	u->params0[3] = p_projection.get_z_far();
	u->params1[0] = w;
	u->params1[1] = h;
	u->params1[2] = 1.0f / MAX(1, w);
	u->params1[3] = 1.0f / MAX(1, h);
	u->params2[0] = clip_y_sign;
	u->params2[1] = 0; // Linear tonemapper.
	u->params2[2] = 1.0;
	u->params2[3] = 1.0;
	u->params3[0] = directional_count;
	u->params3[1] = (current_rt && current_rt->flags[RasterizerStorage::RENDER_TARGET_KEEP_3D_LINEAR]) ? 1.0 : 0.0;

	if (p_env) {
		u->params0[0] = p_env->ambient_energy;
		u->params0[1] = p_env->bg_energy;

		Color ambient = p_env->ambient_color.to_linear();
		Color bg;
		switch (p_env->bg_mode) {
			case VS::ENV_BG_CLEAR_COLOR:
				bg = storage->frame_clear_color.to_linear();
				break;
			case VS::ENV_BG_COLOR:
				bg = p_env->bg_color.to_linear();
				break;
			case VS::ENV_BG_SKY:
			case VS::ENV_BG_COLOR_SKY: {
				RasterizerStorageDeko3d::Sky *sky = storage->sky_owner_dk.getornull(p_env->sky);
				if (sky) {
					// No radiance maps: the sky's average color stands in for both the
					// irradiance (ambient) and the reflected environment.
					Color avg = storage->sky_get_average_color(sky);
					ambient = ambient.linear_interpolate(avg * p_env->bg_energy, p_env->ambient_sky_contribution);
					bg = avg;
				}
				if (p_env->bg_mode == VS::ENV_BG_COLOR_SKY) {
					bg = p_env->bg_color.to_linear();
				}
			} break;
			default:
				bg = Color(0, 0, 0, 1);
				break;
		}
		_store_color(ambient, u->ambient_light_color);
		_store_color(bg, u->bg_color);

		const Color fog = p_env->fog_color.to_linear();
		u->fog_color_enabled[0] = fog.r;
		u->fog_color_enabled[1] = fog.g;
		u->fog_color_enabled[2] = fog.b;
		u->fog_color_enabled[3] = p_env->fog_enabled ? 1.0 : 0.0;
		const Color sun = p_env->fog_sun_color.to_linear();
		u->fog_sun_color_amount[0] = sun.r;
		u->fog_sun_color_amount[1] = sun.g;
		u->fog_sun_color_amount[2] = sun.b;
		u->fog_sun_color_amount[3] = p_env->fog_sun_amount;
		u->fog_depth[0] = p_env->fog_depth_enabled ? 1.0 : 0.0;
		u->fog_depth[1] = p_env->fog_depth_begin;
		u->fog_depth[2] = p_env->fog_depth_end;
		u->fog_depth[3] = p_env->fog_depth_curve;
		u->fog_misc[0] = fog.a; // Density (GLES3 uses the fog color's alpha).
		u->fog_misc[1] = p_env->fog_transmit_enabled ? 1.0 : 0.0;
		u->fog_misc[2] = p_env->fog_transmit_curve;
		u->fog_height[0] = p_env->fog_height_enabled ? 1.0 : 0.0;
		u->fog_height[1] = p_env->fog_height_min;
		u->fog_height[2] = p_env->fog_height_max;
		u->fog_height[3] = p_env->fog_height_curve;

		int tm = 0;
		switch (p_env->tone_mapper) {
			case VS::ENV_TONE_MAPPER_REINHARD:
				tm = 1;
				break;
			case VS::ENV_TONE_MAPPER_FILMIC:
				tm = 2;
				break;
			case VS::ENV_TONE_MAPPER_ACES:
			case VS::ENV_TONE_MAPPER_ACES_FITTED:
				tm = 3;
				break;
			default:
				tm = 0;
				break;
		}
		u->params2[1] = tm;
		u->params2[2] = p_env->tone_mapper_exposure;
		u->params2[3] = p_env->tone_mapper_exposure_white;
		u->adjustments[0] = p_env->adjustments_enabled ? 1.0 : 0.0;
		u->adjustments[1] = p_env->adjustments_brightness;
		u->adjustments[2] = p_env->adjustments_contrast;
		u->adjustments[3] = p_env->adjustments_saturation;
	} else {
		// No environment: GLES3 lights with the clear color.
		u->params0[0] = 1.0;
		u->params0[1] = 1.0;
		const Color c = storage->frame_clear_color.to_linear();
		_store_color(c, u->ambient_light_color);
		_store_color(c, u->bg_color);
	}
}

/* ---------------------------------------------------------------------- */
/* Pipeline state                                                         */
/* ---------------------------------------------------------------------- */

void RasterizerSceneDeko3d::_set_blend(int p_mode) {
	if (p_mode == bound_blend) {
		return;
	}
	bound_blend = p_mode;
	dk::CmdBuf &cmd = ctx->cmd();
	dk::ColorState cs;
	cs.setBlendEnable(0, p_mode >= 0);
	dkCmdBufBindColorState(cmd, &cs);
	if (p_mode < 0) {
		return; // Opaque.
	}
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

void RasterizerSceneDeko3d::_set_raster(int p_cull, bool p_cw) {
	if (p_cull == bound_cull && (int)p_cw == bound_front_face) {
		return;
	}
	bound_cull = p_cull;
	bound_front_face = p_cw;
	dk::RasterizerState rs;
	rs.setCullMode((DkFace)p_cull);
	rs.setFrontFace(p_cw ? DkFrontFace_CW : DkFrontFace_CCW);
	dkCmdBufBindRasterizerState(ctx->cmd(), &rs);
}

void RasterizerSceneDeko3d::_set_depth(bool p_test, bool p_write) {
	const int bits = (p_test ? 1 : 0) | (p_write ? 2 : 0);
	if (bits == bound_depth) {
		return;
	}
	bound_depth = bits;
	dk::DepthStencilState ds;
	ds.setDepthTestEnable(p_test);
	ds.setDepthWriteEnable(p_write);
	ds.setDepthCompareOp(DkCompareOp_Lequal);
	dkCmdBufBindDepthStencilState(ctx->cmd(), &ds);
}

bool RasterizerSceneDeko3d::_bind_targets(bool p_clear_depth) {
	RasterizerStorageDeko3d::Texture *t = storage->texture_owner_dk.getornull(current_rt->texture);
	if (!t || !t->active || !storage->render_target_ensure_depth(current_rt)) {
		return false;
	}
	dk::CmdBuf &cmd = ctx->cmd();
	dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Shader | DkInvalidateFlags_L2Cache);

	DkImageView color_view;
	dkImageViewDefaults(&color_view, &t->image);
	DkImageView depth_view;
	dkImageViewDefaults(&depth_view, &current_rt->depth);
	const DkImageView *colors[1] = { &color_view };
	dkCmdBufBindRenderTargets(cmd, colors, 1, &depth_view);

	DkViewport vp = { 0.0f, 0.0f, (float)current_rt->width, (float)current_rt->height, 0.0f, 1.0f };
	dkCmdBufSetViewports(cmd, 0, &vp, 1);
	DkScissor sc = { 0, 0, (uint32_t)current_rt->width, (uint32_t)current_rt->height };
	dkCmdBufSetScissors(cmd, 0, &sc, 1);

	if (p_clear_depth) {
		dkCmdBufClearDepthStencil(cmd, true, 1.0f, 0xFF, 0);
	}

	dk::ColorWriteState cws;
	cws.setMask(0, rt_transparent ? DkColorMask_RGBA : (DkColorMask_R | DkColorMask_G | DkColorMask_B));
	dkCmdBufBindColorWriteState(cmd, &cws);

	bound_program = nullptr;
	bound_material = nullptr;
	bound_blend = -2;
	bound_cull = -1;
	bound_front_face = -1;
	bound_depth = -1;
	ctx->flush_descriptors();
	return true;
}

void RasterizerSceneDeko3d::_draw_sky(Environment *p_env, const CameraMatrix &p_projection, const Transform &p_cam_transform) {
	if (!sky_shaders_ok || !p_env) {
		return;
	}
	RasterizerStorageDeko3d::Sky *sky = storage->sky_owner_dk.getornull(p_env->sky);
	if (!sky) {
		return;
	}
	RasterizerStorageDeko3d::Texture *tex = storage->get_texture(sky->panorama);
	if (!tex) {
		return;
	}
	dk::CmdBuf &cmd = ctx->cmd();

	struct SkyUBO {
		float inv_projection[16];
		float sky_basis[16];
		float params[4];
	};
	void *cpu = nullptr;
	DkGpuAddr addr = ctx->ring_alloc(sizeof(SkyUBO), DK_UNIFORM_BUF_ALIGNMENT, &cpu);
	if (!cpu) {
		return;
	}
	SkyUBO *u = (SkyUBO *)cpu;
	CameraMatrix camera = p_projection;
	if (p_env->sky_custom_fov > 0.0) {
		camera.set_perspective(p_env->sky_custom_fov, p_projection.get_aspect(), p_projection.get_z_near(), p_projection.get_z_far());
	}
	_store_camera(camera.inverse(), u->inv_projection);
	const Basis basis = p_env->sky_orientation.inverse() * p_cam_transform.basis;
	_store_transform(Transform(basis, Vector3()), u->sky_basis);
	u->params[0] = p_env->bg_energy;
	u->params[1] = clip_y_sign;
	u->params[2] = (current_rt->flags[RasterizerStorage::RENDER_TARGET_KEEP_3D_LINEAR]) ? 1.0 : 0.0;
	u->params[3] = 0.0;

	_set_blend(-1);
	_set_raster(DkFace_None, false);
	_set_depth(false, false);
	const DkShader *shaders[2] = { &sky_vertex, &sky_fragment };
	dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, shaders, 2);
	bound_program = nullptr;
	dkCmdBufBindUniformBuffer(cmd, DkStage_Vertex, 0, addr, sizeof(SkyUBO));
	dkCmdBufBindUniformBuffer(cmd, DkStage_Fragment, 0, addr, sizeof(SkyUBO));
	const uint32_t slot = (tex->flags & VS::TEXTURE_FLAG_CONVERT_TO_LINEAR) ? storage->texture_get_srgb_slot(tex) : tex->image_slot;
	ctx->flush_descriptors();
	DkResHandle h = dkMakeTextureHandle(slot, ctx->sampler_slot(Deko3dContext::SAMPLER_FILTER | Deko3dContext::SAMPLER_REPEAT));
	dkCmdBufBindTextures(cmd, DkStage_Fragment, 0, &h, 1);
	dkCmdBufBindVtxAttribState(cmd, nullptr, 0);
	dkCmdBufBindVtxBufferState(cmd, nullptr, 0);
	dkCmdBufDraw(cmd, DkPrimitive_Triangles, 3, 1, 0, 0);
}

void RasterizerSceneDeko3d::_bind_material(Shader *p_shader, Material *p_material) {
	if (p_material == bound_material) {
		return;
	}
	bound_material = p_material;
	dk::CmdBuf &cmd = ctx->cmd();
	static const DkStage stages[2] = { DkStage_Vertex, DkStage_Fragment };

	if (p_material->ubo.size()) {
		const uint32_t size = (p_material->ubo.size() + 15) & ~15u;
		void *cpu = nullptr;
		DkGpuAddr addr = ctx->ring_alloc(size, DK_UNIFORM_BUF_ALIGNMENT, &cpu);
		if (cpu) {
			memset(cpu, 0, size);
			memcpy(cpu, p_material->ubo.ptr(), p_material->ubo.size());
			for (int s = 0; s < 2; s++) {
				dkCmdBufBindUniformBuffer(cmd, stages[s], DEKO3D_SCENE_UBO_MATERIAL, addr, size);
			}
		}
	}

	// SCREEN_TEXTURE (back buffer), DEPTH_TEXTURE (not available: white = far),
	// a spare slot, then the material's textures.
	DkResHandle handles[3 + DEKO3D_SCENE_MAX_MATERIAL_TEXTURES];
	uint32_t count = 0;
	RasterizerStorageDeko3d::Texture *white = storage->get_texture(storage->white_texture);
	const uint32_t white_slot = white ? white->image_slot : 0;
	RasterizerStorageDeko3d::Texture *screen = nullptr;
	if (current_rt->backbuffer.is_valid()) {
		screen = storage->get_texture(current_rt->backbuffer);
	}
	handles[count++] = dkMakeTextureHandle(screen ? screen->image_slot : white_slot, ctx->sampler_slot(Deko3dContext::SAMPLER_FILTER | Deko3dContext::SAMPLER_MIPMAPS));
	handles[count++] = dkMakeTextureHandle(white_slot, ctx->sampler_slot(0));
	handles[count++] = dkMakeTextureHandle(white_slot, ctx->sampler_slot(0));
	for (int i = 0; i < p_material->textures.size() && i < DEKO3D_SCENE_MAX_MATERIAL_TEXTURES; i++) {
		RasterizerStorageDeko3d::Texture *t = storage->get_texture(p_material->textures[i]);
		if (!t) {
			t = white;
		}
		if (t && t->render_target) {
			t->render_target->used_in_frame = true;
		}
		uint32_t slot = white_slot;
		if (t) {
			slot = (t->flags & VS::TEXTURE_FLAG_CONVERT_TO_LINEAR) ? storage->texture_get_srgb_slot(t) : t->image_slot;
		}
		handles[count++] = dkMakeTextureHandle(slot, ctx->sampler_slot(t ? storage->texture_sampler_bits(t) : 0));
	}
	ctx->flush_descriptors(); // New sRGB descriptors, if any.
	for (int s = 0; s < 2; s++) {
		dkCmdBufBindTextures(cmd, stages[s], 0, handles, count);
	}
}

/* ---------------------------------------------------------------------- */
/* Drawing                                                                */
/* ---------------------------------------------------------------------- */

void RasterizerSceneDeko3d::_render_element(const Element &p_e, bool p_alpha_pass) {
	dk::CmdBuf &cmd = ctx->cmd();
	InstanceBase *inst = p_e.instance;
	const Shader::Spatial &sp = p_e.shader->spatial;

	RasterizerStorageDeko3d::Surface *surface = nullptr;
	RasterizerStorageDeko3d::Immediate *immediate = nullptr;
	if (p_e.geometry->type == RasterizerStorageDeko3d::Geometry::GEOMETRY_SURFACE) {
		surface = static_cast<RasterizerStorageDeko3d::Surface *>(p_e.geometry);
	} else if (p_e.geometry->type == RasterizerStorageDeko3d::Geometry::GEOMETRY_IMMEDIATE) {
		immediate = static_cast<RasterizerStorageDeko3d::Immediate *>(p_e.geometry);
	} else {
		return;
	}

	// --- Variant (from the vertex format) ---
	uint32_t variant = 0;
	RasterizerStorageDeko3d::Skeleton *skeleton = nullptr;
	RasterizerStorageDeko3d::Texture *lightmap_tex = nullptr;
	float lightmap_energy = 1.0;
	if (surface) {
		const uint32_t f = surface->format;
		if (f & VS::ARRAY_FORMAT_NORMAL) {
			variant |= (f & VS::ARRAY_FLAG_USE_OCTAHEDRAL_COMPRESSION) ? RasterizerStorageDeko3d::SCENE_VARIANT_OCTAHEDRAL : RasterizerStorageDeko3d::SCENE_VARIANT_NORMAL;
		}
		if ((f & VS::ARRAY_FORMAT_TANGENT) && !(f & VS::ARRAY_FLAG_USE_OCTAHEDRAL_COMPRESSION)) {
			variant |= RasterizerStorageDeko3d::SCENE_VARIANT_TANGENT;
		}
		if (f & VS::ARRAY_FORMAT_COLOR) {
			variant |= RasterizerStorageDeko3d::SCENE_VARIANT_COLOR;
		}
		if (f & VS::ARRAY_FORMAT_TEX_UV) {
			variant |= RasterizerStorageDeko3d::SCENE_VARIANT_UV;
		}
		if (f & VS::ARRAY_FORMAT_TEX_UV2) {
			variant |= RasterizerStorageDeko3d::SCENE_VARIANT_UV2;
		}
		if ((f & VS::ARRAY_FORMAT_BONES) && inst->skeleton.is_valid()) {
			skeleton = storage->skeleton_owner_dk.getornull(inst->skeleton);
			if (skeleton && skeleton->size && skeleton->buffer.is_valid() && !skeleton->use_2d) {
				variant |= RasterizerStorageDeko3d::SCENE_VARIANT_SKELETON;
			} else {
				skeleton = nullptr;
			}
		}
		// Baked lightmap: a plain 2D texture (or layer 0 of an atlas; texture arrays
		// only keep their first layer here).
		if ((f & VS::ARRAY_FORMAT_TEX_UV2) && inst->lightmap.is_valid() && inst->lightmap_slice <= 0 && inst->gi_probe_instances.size() == 0) {
			lightmap_tex = storage->get_texture(inst->lightmap);
			if (lightmap_tex) {
				variant |= RasterizerStorageDeko3d::SCENE_VARIANT_LIGHTMAP;
				if (inst->lightmap_capture) {
					lightmap_energy = storage->lightmap_capture_get_energy(inst->lightmap_capture->base);
				}
			}
		}
		if (surface->mesh && surface->mesh->blend_shape_count > 0) {
			ERR_PRINT_ONCE("deko3d: blend shapes aren't supported yet; drawing the base mesh.");
		}
	}
	RasterizerStorageDeko3d::MultiMesh *mm = p_e.multimesh;
	if (mm) {
		variant |= RasterizerStorageDeko3d::SCENE_VARIANT_INSTANCING;
		if (mm->transform_format == VS::MULTIMESH_TRANSFORM_2D) {
			variant |= RasterizerStorageDeko3d::SCENE_VARIANT_INSTANCE_2D;
		}
		if (mm->color_format != VS::MULTIMESH_COLOR_NONE) {
			variant |= RasterizerStorageDeko3d::SCENE_VARIANT_INSTANCE_COLOR;
		}
		if (mm->custom_data_format != VS::MULTIMESH_CUSTOM_DATA_NONE) {
			variant |= RasterizerStorageDeko3d::SCENE_VARIANT_INSTANCE_CUSTOM;
		}
	}

	// Immediate geometry: interleave this element's chunks into the ring first.
	struct ImmediateDraw {
		DkGpuAddr addr;
		uint32_t size;
		uint32_t count;
		DkPrimitive prim;
	};
	LocalVector<ImmediateDraw> im_draws;
	uint32_t im_stride = 0;
	uint32_t im_ofs[VS::ARRAY_MAX] = {};
	if (immediate) {
		const int mask = [&]() {
			int m = VS::ARRAY_FORMAT_VERTEX;
			for (const List<RasterizerStorageDeko3d::Immediate::Chunk>::Element *E = immediate->chunks.front(); E; E = E->next()) {
				const RasterizerStorageDeko3d::Immediate::Chunk &c = E->get();
				const int n = c.vertices.size();
				if (n && c.normals.size() == n) {
					m |= VS::ARRAY_FORMAT_NORMAL;
				}
				if (n && c.tangents.size() == n) {
					m |= VS::ARRAY_FORMAT_TANGENT;
				}
				if (n && c.colors.size() == n) {
					m |= VS::ARRAY_FORMAT_COLOR;
				}
				if (n && c.uvs.size() == n) {
					m |= VS::ARRAY_FORMAT_TEX_UV;
				}
				if (n && c.uvs2.size() == n) {
					m |= VS::ARRAY_FORMAT_TEX_UV2;
				}
			}
			return m;
		}();
		im_stride = 12;
		if (mask & VS::ARRAY_FORMAT_NORMAL) {
			im_ofs[VS::ARRAY_NORMAL] = im_stride;
			im_stride += 12;
			variant |= RasterizerStorageDeko3d::SCENE_VARIANT_NORMAL;
		}
		if (mask & VS::ARRAY_FORMAT_TANGENT) {
			im_ofs[VS::ARRAY_TANGENT] = im_stride;
			im_stride += 16;
			variant |= RasterizerStorageDeko3d::SCENE_VARIANT_TANGENT;
		}
		if (mask & VS::ARRAY_FORMAT_COLOR) {
			im_ofs[VS::ARRAY_COLOR] = im_stride;
			im_stride += 16;
			variant |= RasterizerStorageDeko3d::SCENE_VARIANT_COLOR;
		}
		if (mask & VS::ARRAY_FORMAT_TEX_UV) {
			im_ofs[VS::ARRAY_TEX_UV] = im_stride;
			im_stride += 8;
			variant |= RasterizerStorageDeko3d::SCENE_VARIANT_UV;
		}
		if (mask & VS::ARRAY_FORMAT_TEX_UV2) {
			im_ofs[VS::ARRAY_TEX_UV2] = im_stride;
			im_stride += 8;
			variant |= RasterizerStorageDeko3d::SCENE_VARIANT_UV2;
		}
		for (const List<RasterizerStorageDeko3d::Immediate::Chunk>::Element *E = immediate->chunks.front(); E; E = E->next()) {
			const RasterizerStorageDeko3d::Immediate::Chunk &c = E->get();
			const int n = c.vertices.size();
			if (n == 0) {
				continue;
			}
			void *cpu = nullptr;
			const uint32_t size = n * im_stride;
			DkGpuAddr addr = ctx->ring_alloc(size, 16, &cpu);
			if (!cpu) {
				break;
			}
			uint8_t *w = (uint8_t *)cpu;
			for (int i = 0; i < n; i++) {
				float *v = (float *)(w + i * im_stride);
				v[0] = c.vertices[i].x;
				v[1] = c.vertices[i].y;
				v[2] = c.vertices[i].z;
				if (variant & RasterizerStorageDeko3d::SCENE_VARIANT_NORMAL) {
					float *o = (float *)(w + i * im_stride + im_ofs[VS::ARRAY_NORMAL]);
					const Vector3 nv = c.normals.size() == n ? c.normals[i] : Vector3(0, 0, 1);
					o[0] = nv.x;
					o[1] = nv.y;
					o[2] = nv.z;
				}
				if (variant & RasterizerStorageDeko3d::SCENE_VARIANT_TANGENT) {
					float *o = (float *)(w + i * im_stride + im_ofs[VS::ARRAY_TANGENT]);
					const Plane tv = c.tangents.size() == n ? c.tangents[i] : Plane(1, 0, 0, 1);
					o[0] = tv.normal.x;
					o[1] = tv.normal.y;
					o[2] = tv.normal.z;
					o[3] = tv.d;
				}
				if (variant & RasterizerStorageDeko3d::SCENE_VARIANT_COLOR) {
					float *o = (float *)(w + i * im_stride + im_ofs[VS::ARRAY_COLOR]);
					const Color cv = c.colors.size() == n ? c.colors[i] : Color(1, 1, 1, 1);
					o[0] = cv.r;
					o[1] = cv.g;
					o[2] = cv.b;
					o[3] = cv.a;
				}
				if (variant & RasterizerStorageDeko3d::SCENE_VARIANT_UV) {
					float *o = (float *)(w + i * im_stride + im_ofs[VS::ARRAY_TEX_UV]);
					const Vector2 uv = c.uvs.size() == n ? c.uvs[i] : Vector2();
					o[0] = uv.x;
					o[1] = uv.y;
				}
				if (variant & RasterizerStorageDeko3d::SCENE_VARIANT_UV2) {
					float *o = (float *)(w + i * im_stride + im_ofs[VS::ARRAY_TEX_UV2]);
					const Vector2 uv = c.uvs2.size() == n ? c.uvs2[i] : Vector2();
					o[0] = uv.x;
					o[1] = uv.y;
				}
			}
			ImmediateDraw d;
			d.addr = addr;
			d.size = size;
			d.count = n;
			d.prim = RasterizerStorageDeko3d::dk_primitive(c.primitive);
			im_draws.push_back(d);
		}
		if (im_draws.empty()) {
			return;
		}
	}

	// --- Program (fall back to the default material if this one won't compile) ---
	Shader *shader = p_e.shader;
	Material *material = p_e.material;
	RasterizerStorageDeko3d::Shader::Program *prog = storage->shader_get_spatial_program(shader, variant);
	if (!prog) {
		shader = storage->material_get_spatial_shader(storage->get_default_spatial_material(), &material);
		prog = shader ? storage->shader_get_spatial_program(shader, variant) : nullptr;
		if (!prog) {
			return;
		}
	}
	if (prog != bound_program) {
		const DkShader *shaders[2] = { &prog->vertex, &prog->fragment };
		dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, shaders, 2);
		bound_program = prog;
		// Scene + light uniforms are per pass; rebinding them with the program is cheap.
		static const DkStage stages[2] = { DkStage_Vertex, DkStage_Fragment };
		for (int s = 0; s < 2; s++) {
			dkCmdBufBindUniformBuffer(cmd, stages[s], DEKO3D_SCENE_UBO_SCENE, scene_ubo, sizeof(Deko3dSceneUBO));
			dkCmdBufBindUniformBuffer(cmd, stages[s], DEKO3D_SCENE_UBO_LIGHTS, lights_ubo, sizeof(Deko3dLightsUBO));
		}
		bound_material = nullptr;
	}
	_bind_material(shader, material);

	// --- Fixed-function state ---
	const Shader::Spatial &ssp = shader->spatial;
	if (p_alpha_pass) {
		_set_blend(shader->blend_mode);
		_set_depth(!ssp.no_depth_test, ssp.depth_draw_mode == Shader::DEPTH_DRAW_ALWAYS);
	} else {
		_set_blend(-1);
		_set_depth(!ssp.no_depth_test, ssp.depth_draw_mode != Shader::DEPTH_DRAW_NEVER);
	}
	(void)sp;
	bool cw = clip_y_sign < 0.0f;
	if (DEKO3D_SCENE_SWAP_FRONT_FACE) {
		cw = !cw;
	}
	if (p_e.mirror) {
		cw = !cw;
	}
	_set_raster(p_e.no_cull ? DkFace_None : DkFace_Back, cw);

	// --- Per-draw instance data ---
	{
		void *cpu = nullptr;
		DkGpuAddr addr = ctx->ring_alloc(sizeof(Deko3dInstanceUBO), DK_UNIFORM_BUF_ALIGNMENT, &cpu);
		if (!cpu) {
			return;
		}
		Deko3dInstanceUBO *u = (Deko3dInstanceUBO *)cpu;
		memset(u, 0, sizeof(*u));
		_store_transform(inst->transform, u->world_transform);
		int omni = 0;
		int spot = 0;
		if (!ssp.unshaded) {
			for (int i = 0; i < inst->light_instances.size(); i++) {
				LightInstance *li = light_instance_owner.getornull(inst->light_instances[i]);
				if (!li || li->last_pass != render_pass || li->light_index < 0 || !(inst->layer_mask & li->light_ptr->cull_mask)) {
					continue;
				}
				if (li->light_ptr->type == VS::LIGHT_OMNI && omni < DEKO3D_SCENE_MAX_FORWARD) {
					u->omni_indices[omni++] = li->light_index;
				} else if (li->light_ptr->type == VS::LIGHT_SPOT && spot < DEKO3D_SCENE_MAX_FORWARD) {
					u->spot_indices[spot++] = li->light_index;
				}
			}
		}
		u->counts[0] = omni;
		u->counts[1] = spot;
		const Rect2 &uvr = inst->lightmap_uv_rect;
		u->lightmap_uv_rect[0] = uvr.position.x;
		u->lightmap_uv_rect[1] = uvr.position.y;
		u->lightmap_uv_rect[2] = uvr.size.x;
		u->lightmap_uv_rect[3] = uvr.size.y;
		u->lightmap_params[0] = lightmap_energy;
		dkCmdBufBindUniformBuffer(cmd, DkStage_Vertex, DEKO3D_SCENE_UBO_INSTANCE, addr, sizeof(Deko3dInstanceUBO));
		dkCmdBufBindUniformBuffer(cmd, DkStage_Fragment, DEKO3D_SCENE_UBO_INSTANCE, addr, sizeof(Deko3dInstanceUBO));
	}

	if (lightmap_tex) {
		if (lightmap_tex->render_target) {
			lightmap_tex->render_target->used_in_frame = true;
		}
		DkResHandle h = dkMakeTextureHandle(lightmap_tex->image_slot, ctx->sampler_slot(Deko3dContext::SAMPLER_FILTER));
		dkCmdBufBindTextures(cmd, DkStage_Fragment, DEKO3D_SCENE_TEX_LIGHTMAP, &h, 1);
		bound_material = nullptr; // Slot 2 now differs from what the material bound.
	}

	if (skeleton) {
		dkCmdBufBindStorageBuffer(cmd, DkStage_Vertex, DEKO3D_SCENE_SSBO_SKELETON, skeleton->buffer.gpu_addr(), skeleton->buffer.size);
	}

	// --- Vertex input ---
	DkVtxAttribState attribs[13];
	for (int i = 0; i < 13; i++) {
		memset(&attribs[i], 0, sizeof(DkVtxAttribState));
		attribs[i].isFixed = 1;
		attribs[i].size = DkVtxAttribSize_4x32;
		attribs[i].type = DkVtxAttribType_Float;
	}
	DkVtxBufferState buffers[3];
	memset(buffers, 0, sizeof(buffers));
	uint32_t buffer_count = 0;
	uint32_t attrib_count = 1;

	if (surface) {
		for (int i = 0; i < VS::ARRAY_MAX - 1; i++) {
			const RasterizerStorageDeko3d::Surface::Attrib &a = surface->attribs[i];
			if (!a.enabled) {
				continue;
			}
			DkVtxAttribState &s = attribs[a.location];
			s.bufferId = a.stream;
			s.isFixed = 0;
			s.offset = a.offset;
			s.size = a.size;
			s.type = a.dk_type;
			attrib_count = MAX(attrib_count, a.location + 1);
		}
		for (uint32_t b = 0; b < surface->stream_count; b++) {
			buffers[b].stride = surface->stream_stride[b];
			buffers[b].divisor = 0;
			dkCmdBufBindVtxBuffer(cmd, b, surface->vertex_mem.gpu_addr() + surface->stream_offset[b], surface->vertex_mem.size - surface->stream_offset[b]);
		}
		buffer_count = surface->stream_count;
	} else {
		const struct {
			uint32_t bit;
			int loc;
			int array;
			DkVtxAttribSize size;
		} im_attribs[] = {
			{ RasterizerStorageDeko3d::SCENE_VARIANT_NORMAL, VS::ARRAY_NORMAL, VS::ARRAY_NORMAL, DkVtxAttribSize_3x32 },
			{ RasterizerStorageDeko3d::SCENE_VARIANT_TANGENT, VS::ARRAY_TANGENT, VS::ARRAY_TANGENT, DkVtxAttribSize_4x32 },
			{ RasterizerStorageDeko3d::SCENE_VARIANT_COLOR, VS::ARRAY_COLOR, VS::ARRAY_COLOR, DkVtxAttribSize_4x32 },
			{ RasterizerStorageDeko3d::SCENE_VARIANT_UV, VS::ARRAY_TEX_UV, VS::ARRAY_TEX_UV, DkVtxAttribSize_2x32 },
			{ RasterizerStorageDeko3d::SCENE_VARIANT_UV2, VS::ARRAY_TEX_UV2, VS::ARRAY_TEX_UV2, DkVtxAttribSize_2x32 },
		};
		attribs[0].isFixed = 0;
		attribs[0].bufferId = 0;
		attribs[0].offset = 0;
		attribs[0].size = DkVtxAttribSize_3x32;
		for (uint32_t k = 0; k < sizeof(im_attribs) / sizeof(im_attribs[0]); k++) {
			if (!(variant & im_attribs[k].bit)) {
				continue;
			}
			DkVtxAttribState &s = attribs[im_attribs[k].loc];
			s.isFixed = 0;
			s.bufferId = 0;
			s.offset = im_ofs[im_attribs[k].array];
			s.size = im_attribs[k].size;
			s.type = DkVtxAttribType_Float;
			attrib_count = MAX(attrib_count, (uint32_t)im_attribs[k].loc + 1);
		}
		buffers[0].stride = im_stride;
		buffer_count = 1;
	}

	uint32_t instances = 1;
	if (mm) {
		const uint32_t ib = buffer_count;
		const uint32_t stride = mm->stride_floats() * 4;
		buffers[ib].stride = stride;
		buffers[ib].divisor = 1;
		dkCmdBufBindVtxBuffer(cmd, ib, mm->buffer.gpu_addr(), mm->buffer.size);
		buffer_count++;
		const int rows = mm->transform_format == VS::MULTIMESH_TRANSFORM_2D ? 2 : 3;
		for (int r = 0; r < rows; r++) {
			DkVtxAttribState &s = attribs[RasterizerStorageDeko3d::ATTRIB_INSTANCE_XFORM0 + r];
			s.isFixed = 0;
			s.bufferId = ib;
			s.offset = r * 16;
			s.size = DkVtxAttribSize_4x32;
			s.type = DkVtxAttribType_Float;
		}
		uint32_t ofs = mm->xform_floats * 4;
		attrib_count = MAX(attrib_count, (uint32_t)RasterizerStorageDeko3d::ATTRIB_INSTANCE_XFORM0 + rows);
		const bool col8 = mm->color_format == VS::MULTIMESH_COLOR_8BIT;
		if (mm->color_format != VS::MULTIMESH_COLOR_NONE) {
			DkVtxAttribState &s = attribs[RasterizerStorageDeko3d::ATTRIB_INSTANCE_COLOR];
			s.isFixed = 0;
			s.bufferId = ib;
			s.offset = ofs;
			s.size = col8 ? DkVtxAttribSize_4x8 : DkVtxAttribSize_4x32;
			s.type = col8 ? DkVtxAttribType_Unorm : DkVtxAttribType_Float;
			ofs += mm->color_floats * 4;
			attrib_count = MAX(attrib_count, (uint32_t)RasterizerStorageDeko3d::ATTRIB_INSTANCE_COLOR + 1);
		}
		if (mm->custom_data_format != VS::MULTIMESH_CUSTOM_DATA_NONE) {
			const bool cd8 = mm->custom_data_format == VS::MULTIMESH_CUSTOM_DATA_8BIT;
			DkVtxAttribState &s = attribs[RasterizerStorageDeko3d::ATTRIB_INSTANCE_CUSTOM];
			s.isFixed = 0;
			s.bufferId = ib;
			s.offset = ofs;
			s.size = cd8 ? DkVtxAttribSize_4x8 : DkVtxAttribSize_4x32;
			s.type = cd8 ? DkVtxAttribType_Unorm : DkVtxAttribType_Float;
			attrib_count = MAX(attrib_count, (uint32_t)RasterizerStorageDeko3d::ATTRIB_INSTANCE_CUSTOM + 1);
		}
		instances = mm->visible_instances >= 0 ? MIN(mm->visible_instances, mm->size) : mm->size;
	}

	dkCmdBufBindVtxAttribState(cmd, attribs, attrib_count);
	dkCmdBufBindVtxBufferState(cmd, buffers, buffer_count);

	// --- Draw ---
	if (surface) {
		const DkPrimitive prim = RasterizerStorageDeko3d::dk_primitive(surface->primitive);
		if (surface->index_array_len > 0 && surface->index_mem.is_valid()) {
			dkCmdBufBindIdxBuffer(cmd, surface->index_format, surface->index_mem.gpu_addr());
			dkCmdBufDrawIndexed(cmd, prim, surface->index_array_len, instances, 0, 0, 0);
		} else {
			dkCmdBufDraw(cmd, prim, surface->array_len, instances, 0, 0);
		}
	} else {
		for (uint32_t i = 0; i < im_draws.size(); i++) {
			dkCmdBufBindVtxBuffer(cmd, 0, im_draws[i].addr, im_draws[i].size);
			dkCmdBufDraw(cmd, im_draws[i].prim, im_draws[i].count, 1, 0, 0);
		}
	}
}

void RasterizerSceneDeko3d::_render_list(LocalVector<Element> &p_list, bool p_alpha_pass) {
	for (uint32_t i = 0; i < p_list.size(); i++) {
		_render_element(p_list[i], p_alpha_pass);
	}
}

void RasterizerSceneDeko3d::render_scene(const Transform &p_cam_transform, const CameraMatrix &p_cam_projection, const int p_eye, bool p_cam_ortogonal, InstanceBase **p_cull_result, int p_cull_count, RID *p_light_cull_result, int p_light_cull_count, RID *p_reflection_probe_cull_result, int p_reflection_probe_cull_count, RID p_environment, RID p_shadow_atlas, RID p_reflection_atlas, RID p_reflection_probe, int p_reflection_probe_pass) {
	if (!ctx->is_in_frame() || !canvas) {
		return;
	}
	current_rt = canvas->current_rt;
	if (!current_rt || current_rt->width <= 0 || current_rt->height <= 0) {
		return; // 3D straight to the screen isn't a thing in Godot 3 (viewports have targets).
	}
	if (p_reflection_probe.is_valid()) {
		return; // Reflection probes aren't supported.
	}

	// Finish pending 2D work on this target (and apply a pending clear).
	canvas->finish_target();
	canvas->target_bound = false;

	Environment *env = environment_owner.getornull(p_environment);
	rt_transparent = current_rt->flags[RasterizerStorage::RENDER_TARGET_TRANSPARENT];
	const bool top_is_row0 = !RasterizerStorageDeko3d::render_target_is_gl_flipped(current_rt);
	clip_y_sign = (top_is_row0 == (DEKO3D_NDC_POS_Y_IS_ROW0 != 0)) ? 1.0f : -1.0f;
	camera_inverse = p_cam_transform.affine_inverse();

	if (!_bind_targets(true)) {
		return;
	}
	current_rt->used_in_frame = true;
	dk::CmdBuf &cmd = ctx->cmd();

	// Background.
	const VS::EnvironmentBG bg = env ? env->bg_mode : VS::ENV_BG_CLEAR_COLOR;
	switch (bg) {
		case VS::ENV_BG_CLEAR_COLOR: {
			Color c = storage->frame_clear_color;
			if (rt_transparent) {
				c = Color(0, 0, 0, 0);
			}
			cmd.clearColor(0, DkColorMask_RGBA, c.r, c.g, c.b, rt_transparent ? c.a : 1.0f);
		} break;
		case VS::ENV_BG_COLOR:
		case VS::ENV_BG_COLOR_SKY: {
			Color c = (env->bg_color.to_linear() * env->bg_energy).to_srgb();
			cmd.clearColor(0, DkColorMask_RGBA, c.r, c.g, c.b, 1.0f);
		} break;
		case VS::ENV_BG_SKY: {
			cmd.clearColor(0, DkColorMask_RGBA, 0.0f, 0.0f, 0.0f, 1.0f);
		} break;
		default: {
			// KEEP / CANVAS: leave the color buffer as it is.
		} break;
	}

	_setup_lights(p_light_cull_result, p_light_cull_count);
	_setup_environment(env, p_cam_projection, p_cam_transform);
	if (!scene_ubo || !lights_ubo) {
		canvas->target_bound = false;
		return;
	}

	if (bg == VS::ENV_BG_SKY) {
		_draw_sky(env, p_cam_projection, p_cam_transform);
	}

	_fill_render_list(p_cull_result, p_cull_count);

	if (opaque_list.size()) {
		SortArray<Element, _Deko3dOpaqueSort> sorter;
		sorter.sort(opaque_list.ptr(), opaque_list.size());
		_render_list(opaque_list, false);
	}

	if (alpha_list.size()) {
		if (used_screen_texture) {
			// SCREEN_TEXTURE: copy what's been drawn so far into the back buffer
			// (the canvas does the copy + mips), then come back to the 3D targets.
			canvas->target_bound = true;
			canvas->_copy_screen();
			canvas->target_bound = false;
			_bind_targets(false);
		}
		SortArray<Element, _Deko3dAlphaSort> sorter;
		sorter.sort(alpha_list.ptr(), alpha_list.size());
		_render_list(alpha_list, true);
	}

	// The canvas rebinds its own (color-only) target and state for whatever it
	// draws on top.
	canvas->target_bound = false;
	canvas->pipeline_valid = false;
}

bool RasterizerSceneDeko3d::free(RID p_rid) {
	if (environment_owner.owns(p_rid)) {
		Environment *env = environment_owner.getornull(p_rid);
		environment_owner.free(p_rid);
		memdelete(env);
		return true;
	}
	if (light_instance_owner.owns(p_rid)) {
		LightInstance *li = light_instance_owner.getornull(p_rid);
		light_instance_owner.free(p_rid);
		memdelete(li);
		return true;
	}
	return false;
}

void RasterizerSceneDeko3d::initialize(RasterizerStorageDeko3d *p_storage, Deko3dContext *p_ctx, RasterizerCanvasDeko3d *p_canvas) {
	storage = p_storage;
	ctx = p_ctx;
	canvas = p_canvas;
	String log;
	sky_shaders_ok = ctx->compile_shader(DkStage_Vertex, DEKO3D_SKY_VERTEX, sky_vertex, sky_vertex_code, &log) &&
			ctx->compile_shader(DkStage_Fragment, DEKO3D_SKY_FRAGMENT, sky_fragment, sky_fragment_code, &log);
	if (!sky_shaders_ok) {
		ERR_PRINT("deko3d: sky shader failed to compile; skies will be black.");
	}
}

void RasterizerSceneDeko3d::finalize() {
	if (sky_shaders_ok) {
		ctx->free_deferred(sky_vertex_code);
		ctx->free_deferred(sky_fragment_code);
		sky_shaders_ok = false;
	}
}

#endif // DEKO3D_ENABLED
