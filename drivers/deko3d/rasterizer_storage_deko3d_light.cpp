/**************************************************************************/
/*  rasterizer_storage_deko3d_light.cpp                                   */
/**************************************************************************/
/* Stage 3: light and sky storage for the deko3d rasterizer. Data only;  */
/* the scene renderer (rasterizer_scene_deko3d.cpp) turns it into UBOs.  */
/* Ported from RasterizerStorageGLES3.                                    */
/**************************************************************************/

#ifdef DEKO3D_ENABLED

#include "rasterizer_storage_deko3d.h"

/* ---------------------------------------------------------------------- */
/* Lights                                                                 */
/* ---------------------------------------------------------------------- */

RID RasterizerStorageDeko3d::light_create(VS::LightType p_type) {
	Light *light = memnew(Light);
	light->type = p_type;
	for (int i = 0; i < VS::LIGHT_PARAM_MAX; i++) {
		light->param[i] = 0.0;
	}
	light->param[VS::LIGHT_PARAM_ENERGY] = 1.0;
	light->param[VS::LIGHT_PARAM_INDIRECT_ENERGY] = 1.0;
	light->param[VS::LIGHT_PARAM_SIZE] = 0.0;
	light->param[VS::LIGHT_PARAM_SPECULAR] = 0.5;
	light->param[VS::LIGHT_PARAM_RANGE] = 1.0;
	light->param[VS::LIGHT_PARAM_SPOT_ANGLE] = 45;
	light->param[VS::LIGHT_PARAM_CONTACT_SHADOW_SIZE] = 45;
	light->param[VS::LIGHT_PARAM_SHADOW_MAX_DISTANCE] = 0;
	light->param[VS::LIGHT_PARAM_SHADOW_SPLIT_1_OFFSET] = 0.1;
	light->param[VS::LIGHT_PARAM_SHADOW_SPLIT_2_OFFSET] = 0.3;
	light->param[VS::LIGHT_PARAM_SHADOW_SPLIT_3_OFFSET] = 0.6;
	light->param[VS::LIGHT_PARAM_SHADOW_NORMAL_BIAS] = 0.1;
	light->param[VS::LIGHT_PARAM_SHADOW_BIAS_SPLIT_SCALE] = 0.1;
	light->param[VS::LIGHT_PARAM_SHADOW_FADE_START] = 0.8;
	return light_owner_dk.make_rid(light);
}

#define LIGHT_GET(m_ret)                                  \
	Light *light = light_owner_dk.getornull(p_light);     \
	ERR_FAIL_COND_V(!light, m_ret)

#define LIGHT_GET_VOID                                    \
	Light *light = light_owner_dk.getornull(p_light);     \
	ERR_FAIL_COND(!light)

#define LIGHT_CHANGED              \
	light->version++;              \
	light->instance_change_notify(true, false)

void RasterizerStorageDeko3d::light_set_color(RID p_light, const Color &p_color) {
	LIGHT_GET_VOID;
	light->color = p_color;
}

void RasterizerStorageDeko3d::light_set_param(RID p_light, VS::LightParam p_param, float p_value) {
	LIGHT_GET_VOID;
	ERR_FAIL_INDEX(p_param, VS::LIGHT_PARAM_MAX);
	switch (p_param) {
		case VS::LIGHT_PARAM_RANGE:
		case VS::LIGHT_PARAM_SPOT_ANGLE:
		case VS::LIGHT_PARAM_SHADOW_MAX_DISTANCE:
		case VS::LIGHT_PARAM_SHADOW_SPLIT_1_OFFSET:
		case VS::LIGHT_PARAM_SHADOW_SPLIT_2_OFFSET:
		case VS::LIGHT_PARAM_SHADOW_SPLIT_3_OFFSET:
		case VS::LIGHT_PARAM_SHADOW_NORMAL_BIAS:
		case VS::LIGHT_PARAM_SHADOW_BIAS:
		case VS::LIGHT_PARAM_SHADOW_FADE_START: {
			LIGHT_CHANGED;
		} break;
		default: {
		}
	}
	light->param[p_param] = p_value;
}

void RasterizerStorageDeko3d::light_set_shadow(RID p_light, bool p_enabled) {
	LIGHT_GET_VOID;
	light->shadow = p_enabled;
	LIGHT_CHANGED;
}

void RasterizerStorageDeko3d::light_set_shadow_color(RID p_light, const Color &p_color) {
	LIGHT_GET_VOID;
	light->shadow_color = p_color;
}

void RasterizerStorageDeko3d::light_set_projector(RID p_light, RID p_texture) {
	LIGHT_GET_VOID;
	light->projector = p_texture;
}

void RasterizerStorageDeko3d::light_set_negative(RID p_light, bool p_enable) {
	LIGHT_GET_VOID;
	light->negative = p_enable;
}

void RasterizerStorageDeko3d::light_set_cull_mask(RID p_light, uint32_t p_mask) {
	LIGHT_GET_VOID;
	light->cull_mask = p_mask;
	LIGHT_CHANGED;
}

void RasterizerStorageDeko3d::light_set_reverse_cull_face_mode(RID p_light, bool p_enabled) {
	LIGHT_GET_VOID;
	light->reverse_cull = p_enabled;
	LIGHT_CHANGED;
}

void RasterizerStorageDeko3d::light_set_use_gi(RID p_light, bool p_enabled) {
	light_set_bake_mode(p_light, p_enabled ? VS::LIGHT_BAKE_INDIRECT : VS::LIGHT_BAKE_DISABLED);
}

void RasterizerStorageDeko3d::light_set_bake_mode(RID p_light, VS::LightBakeMode p_bake_mode) {
	LIGHT_GET_VOID;
	light->bake_mode = p_bake_mode;
	LIGHT_CHANGED;
}

void RasterizerStorageDeko3d::light_omni_set_shadow_mode(RID p_light, VS::LightOmniShadowMode p_mode) {
	LIGHT_GET_VOID;
	light->omni_shadow_mode = p_mode;
	LIGHT_CHANGED;
}

VS::LightOmniShadowMode RasterizerStorageDeko3d::light_omni_get_shadow_mode(RID p_light) {
	LIGHT_GET(VS::LIGHT_OMNI_SHADOW_CUBE);
	return light->omni_shadow_mode;
}

void RasterizerStorageDeko3d::light_omni_set_shadow_detail(RID p_light, VS::LightOmniShadowDetail p_detail) {
	LIGHT_GET_VOID;
	light->omni_shadow_detail = p_detail;
	LIGHT_CHANGED;
}

void RasterizerStorageDeko3d::light_directional_set_shadow_mode(RID p_light, VS::LightDirectionalShadowMode p_mode) {
	LIGHT_GET_VOID;
	light->directional_shadow_mode = p_mode;
	LIGHT_CHANGED;
}

void RasterizerStorageDeko3d::light_directional_set_blend_splits(RID p_light, bool p_enable) {
	LIGHT_GET_VOID;
	light->directional_blend_splits = p_enable;
	LIGHT_CHANGED;
}

bool RasterizerStorageDeko3d::light_directional_get_blend_splits(RID p_light) const {
	const Light *light = light_owner_dk.getornull(p_light);
	ERR_FAIL_COND_V(!light, false);
	return light->directional_blend_splits;
}

VS::LightDirectionalShadowMode RasterizerStorageDeko3d::light_directional_get_shadow_mode(RID p_light) {
	LIGHT_GET(VS::LIGHT_DIRECTIONAL_SHADOW_ORTHOGONAL);
	return light->directional_shadow_mode;
}

void RasterizerStorageDeko3d::light_directional_set_shadow_depth_range_mode(RID p_light, VS::LightDirectionalShadowDepthRangeMode p_range_mode) {
	LIGHT_GET_VOID;
	light->directional_range_mode = p_range_mode;
}

VS::LightDirectionalShadowDepthRangeMode RasterizerStorageDeko3d::light_directional_get_shadow_depth_range_mode(RID p_light) const {
	const Light *light = light_owner_dk.getornull(p_light);
	ERR_FAIL_COND_V(!light, VS::LIGHT_DIRECTIONAL_SHADOW_DEPTH_RANGE_STABLE);
	return light->directional_range_mode;
}

bool RasterizerStorageDeko3d::light_has_shadow(RID p_light) const {
	// Shadow maps aren't implemented yet. Reporting "no shadow" keeps
	// VisualServerScene from culling and issuing shadow passes for nothing.
	return false;
}

VS::LightType RasterizerStorageDeko3d::light_get_type(RID p_light) const {
	const Light *light = light_owner_dk.getornull(p_light);
	ERR_FAIL_COND_V(!light, VS::LIGHT_DIRECTIONAL);
	return light->type;
}

float RasterizerStorageDeko3d::light_get_param(RID p_light, VS::LightParam p_param) {
	LIGHT_GET(0.0);
	ERR_FAIL_INDEX_V(p_param, VS::LIGHT_PARAM_MAX, 0.0);
	return light->param[p_param];
}

Color RasterizerStorageDeko3d::light_get_color(RID p_light) {
	LIGHT_GET(Color());
	return light->color;
}

bool RasterizerStorageDeko3d::light_get_use_gi(RID p_light) {
	return light_get_bake_mode(p_light) != VS::LIGHT_BAKE_DISABLED;
}

VS::LightBakeMode RasterizerStorageDeko3d::light_get_bake_mode(RID p_light) {
	LIGHT_GET(VS::LIGHT_BAKE_DISABLED);
	return light->bake_mode;
}

uint64_t RasterizerStorageDeko3d::light_get_version(RID p_light) const {
	const Light *light = light_owner_dk.getornull(p_light);
	ERR_FAIL_COND_V(!light, 0);
	return light->version;
}

AABB RasterizerStorageDeko3d::light_get_aabb(RID p_light) const {
	const Light *light = light_owner_dk.getornull(p_light);
	ERR_FAIL_COND_V(!light, AABB());
	switch (light->type) {
		case VS::LIGHT_SPOT: {
			float len = light->param[VS::LIGHT_PARAM_RANGE];
			float size = Math::tan(Math::deg2rad(light->param[VS::LIGHT_PARAM_SPOT_ANGLE])) * len;
			return AABB(Vector3(-size, -size, -len), Vector3(size * 2, size * 2, len));
		}
		case VS::LIGHT_OMNI: {
			float r = light->param[VS::LIGHT_PARAM_RANGE];
			return AABB(-Vector3(r, r, r), Vector3(r, r, r) * 2);
		}
		case VS::LIGHT_DIRECTIONAL:
		default:
			return AABB();
	}
}

#undef LIGHT_GET
#undef LIGHT_GET_VOID
#undef LIGHT_CHANGED

/* ---------------------------------------------------------------------- */
/* Lightmap capture                                                       */
/* ---------------------------------------------------------------------- */

void RasterizerStorageDeko3d::lightmap_capture_set_energy(RID p_capture, float p_energy) {
	LightmapCapture *capture = lightmap_capture_data_owner.getornull(p_capture);
	ERR_FAIL_COND(!capture);
	capture->energy = p_energy;
}

float RasterizerStorageDeko3d::lightmap_capture_get_energy(RID p_capture) const {
	const LightmapCapture *capture = lightmap_capture_data_owner.getornull(p_capture);
	ERR_FAIL_COND_V(!capture, 0);
	return capture->energy;
}

/* ---------------------------------------------------------------------- */
/* Sky                                                                    */
/* ---------------------------------------------------------------------- */

RID RasterizerStorageDeko3d::sky_create() {
	Sky *sky = memnew(Sky);
	return sky_owner_dk.make_rid(sky);
}

void RasterizerStorageDeko3d::sky_set_texture(RID p_sky, RID p_panorama, int p_radiance_size) {
	Sky *sky = sky_owner_dk.getornull(p_sky);
	ERR_FAIL_COND(!sky);
	sky->panorama = p_panorama;
	sky->radiance_size = p_radiance_size;
	sky->average_valid = false;
}

Color RasterizerStorageDeko3d::sky_get_average_color(Sky *p_sky) {
	if (p_sky->average_valid) {
		return p_sky->average;
	}
	p_sky->average_valid = true;
	p_sky->average = Color(0, 0, 0, 1);

	// ProceduralSky/PanoramaSky both end up as a panorama texture. Average a
	// small downscaled copy of its CPU data (kept by texture_set_data).
	Texture *t = texture_owner_dk.getornull(p_sky->panorama);
	if (!t || t->data.is_null() || t->data->empty()) {
		return p_sky->average;
	}
	Ref<Image> img = t->data->duplicate();
	if (img->is_compressed() && img->decompress() != OK) {
		return p_sky->average;
	}
	if (img->get_format() != Image::FORMAT_RGBA8) {
		img->convert(Image::FORMAT_RGBA8);
	}
	img->clear_mipmaps();
	img->resize(16, 8, Image::INTERPOLATE_BILINEAR);
	img->lock();
	Color sum(0, 0, 0, 0);
	float wsum = 0.0;
	for (int y = 0; y < 8; y++) {
		// Weight rows by solid angle (equirectangular), and favor the upper half
		// a little less than a true irradiance integral would - close enough.
		const float lat = Math_PI * (0.5 - (y + 0.5) / 8.0);
		const float w = Math::cos(lat);
		for (int x = 0; x < 16; x++) {
			Color c = img->get_pixel(x, y);
			if (t->flags & VS::TEXTURE_FLAG_CONVERT_TO_LINEAR) {
				c = c.to_linear();
			}
			sum += c * w;
			wsum += w;
		}
	}
	img->unlock();
	if (wsum > 0.0) {
		p_sky->average = Color(sum.r / wsum, sum.g / wsum, sum.b / wsum, 1.0); // Linear.
	}
	return p_sky->average;
}

#endif // DEKO3D_ENABLED
