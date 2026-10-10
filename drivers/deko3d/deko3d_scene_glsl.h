/**************************************************************************/
/*  deko3d_scene_glsl.h                                                   */
/**************************************************************************/
/* GLSL templates for spatial (3D) shaders on deko3d. A trimmed port of   */
/* drivers/gles3/shaders/scene.glsl: same variable names (so the code     */
/* ShaderCompilerGLES3 generates drops straight in), same BRDF, forward   */
/* lighting with directional/omni/spot lights. Not ported (yet): shadow   */
/* maps, radiance/irradiance maps (ambient comes from a sky average),     */
/* reflection probes, GI probes, lightmaps, SSS, MRT post effects.        */
/* Output is tonemapped and converted to sRGB in the fragment shader      */
/* (GLES3 does that in a separate pass).                                  */
/*                                                                        */
/* Bindings: see DEKO3D_SCENE_* in rasterizer_storage_deko3d.h.           */
/**************************************************************************/

#ifndef DEKO3D_SCENE_GLSL_H
#define DEKO3D_SCENE_GLSL_H

static const char *DEKO3D_SCENE_COMMON = R"(
#define M_PI 3.14159265359
#define SHADER_IS_SRGB false

layout(std140, binding = 0) uniform SceneData {
	highp mat4 projection_matrix;
	highp mat4 inv_projection_matrix;
	highp mat4 camera_inverse_matrix;
	highp mat4 camera_matrix;
	highp vec4 ambient_light_color;
	highp vec4 bg_color;
	highp vec4 fog_color_enabled;
	highp vec4 fog_sun_color_amount;
	highp vec4 fog_depth_params;
	highp vec4 fog_misc_params;
	highp vec4 fog_height_params;
	highp vec4 scene_params0;
	highp vec4 scene_params1;
	highp vec4 scene_params2;
	highp vec4 scene_params3;
	highp vec4 scene_adjustments;
};
#define ambient_energy (scene_params0.x)
#define bg_energy (scene_params0.y)
#define time (scene_params0.z)
#define z_far (scene_params0.w)
#define viewport_size (scene_params1.xy)
#define screen_pixel_size (scene_params1.zw)
#define view_index 0

layout(std140, binding = 1) uniform InstanceData {
	highp mat4 world_transform;
	ivec4 omni_light_indices[2];
	ivec4 spot_light_indices[2];
	ivec4 instance_light_counts;
	highp vec4 lightmap_uv_rect;
	highp vec4 lightmap_params; // energy
};

#ifdef USE_MATERIAL
layout(std140, binding = 2) uniform MaterialUniforms {
@MATERIAL_UNIFORMS@
};
#endif
)";

static const char *DEKO3D_SCENE_VERTEX = R"(#version 460
@DEFINES@
layout(location = 0) in highp vec4 vertex_attrib;
#if defined(VAR_OCTAHEDRAL)
layout(location = 2) in vec4 normal_tangent_attrib;
#else
#if defined(VAR_NORMAL)
layout(location = 1) in vec3 normal_attrib;
#endif
#if defined(VAR_TANGENT)
layout(location = 2) in vec4 normal_tangent_attrib;
#endif
#endif
#if defined(VAR_COLOR)
layout(location = 3) in vec4 color_attrib;
#endif
#if defined(VAR_UV)
layout(location = 4) in vec2 uv_attrib;
#endif
#if defined(VAR_UV2)
layout(location = 5) in vec2 uv2_attrib;
#endif
#if defined(VAR_SKELETON)
layout(location = 6) in uvec4 bone_indices;
layout(location = 7) in highp vec4 bone_weights;
layout(std430, binding = 0) readonly buffer SkeletonData {
	highp vec4 skeleton_rows[];
};
highp mat4 skeleton_bone(int b) {
	int base = (b / 256) * 768 + (b % 256);
	return mat4(skeleton_rows[base], skeleton_rows[base + 256], skeleton_rows[base + 512], vec4(0.0, 0.0, 0.0, 1.0));
}
#endif
#if defined(VAR_INSTANCING)
layout(location = 8) in highp vec4 instance_xform0;
layout(location = 9) in highp vec4 instance_xform1;
#if !defined(VAR_INSTANCE_2D)
layout(location = 10) in highp vec4 instance_xform2;
#endif
#if defined(VAR_INSTANCE_COLOR)
layout(location = 11) in vec4 instance_color_attrib;
#endif
#if defined(VAR_INSTANCE_CUSTOM)
layout(location = 12) in highp vec4 instance_custom_attrib;
#endif
#endif

@COMMON@

layout(location = 0) out highp vec3 vertex_interp;
layout(location = 1) out vec3 normal_interp;
#if defined(ENABLE_COLOR_INTERP)
layout(location = 2) out vec4 color_interp;
#endif
#if defined(ENABLE_UV_INTERP)
layout(location = 3) out vec2 uv_interp;
#endif
#if defined(ENABLE_UV2_INTERP) || defined(VAR_LIGHTMAP)
layout(location = 4) out vec2 uv2_interp;
#endif
#if defined(ENABLE_TANGENT_INTERP) || defined(ENABLE_NORMALMAP) || defined(LIGHT_USE_ANISOTROPY)
layout(location = 5) out vec3 tangent_interp;
layout(location = 6) out vec3 binormal_interp;
#endif

@GLOBALS@

vec3 oct_to_vec3(vec2 e) {
	vec3 v = vec3(e.xy, 1.0 - abs(e.x) - abs(e.y));
	float t = max(-v.z, 0.0);
	v.xy += t * -sign(v.xy);
	return normalize(v);
}

void main() {
	highp vec4 vertex = vec4(vertex_attrib.xyz, 1.0);
	highp mat4 world_matrix = world_transform;

#if defined(VAR_INSTANCING)
	{
#if defined(VAR_INSTANCE_2D)
		highp vec4 ix2 = vec4(0.0, 0.0, 1.0, 0.0);
#else
		highp vec4 ix2 = instance_xform2;
#endif
		highp mat4 m = mat4(instance_xform0, instance_xform1, ix2, vec4(0.0, 0.0, 0.0, 1.0));
		world_matrix = world_matrix * transpose(m);
	}
#endif

	vec3 normal;
#if defined(VAR_OCTAHEDRAL)
	normal = oct_to_vec3(normal_tangent_attrib.xy);
#elif defined(VAR_NORMAL)
	normal = normal_attrib;
#else
	normal = vec3(0.0, 0.0, 1.0);
#endif

#if defined(ENABLE_TANGENT_INTERP) || defined(ENABLE_NORMALMAP) || defined(LIGHT_USE_ANISOTROPY)
	vec3 tangent;
	float binormalf;
#if defined(VAR_OCTAHEDRAL)
	tangent = oct_to_vec3(vec2(normal_tangent_attrib.z, abs(normal_tangent_attrib.w) * 2.0 - 1.0));
	binormalf = sign(normal_tangent_attrib.w);
#elif defined(VAR_TANGENT)
	tangent = normal_tangent_attrib.xyz;
	binormalf = normal_tangent_attrib.a;
#else
	tangent = vec3(1.0, 0.0, 0.0);
	binormalf = 1.0;
#endif
	vec3 binormal = normalize(cross(normal, tangent) * binormalf);
#endif

#if defined(ENABLE_COLOR_INTERP)
#if defined(VAR_COLOR)
	color_interp = color_attrib;
#else
	color_interp = vec4(1.0);
#endif
#if defined(VAR_INSTANCING) && defined(VAR_INSTANCE_COLOR)
	color_interp *= instance_color_attrib;
#endif
#endif

#if defined(ENABLE_UV_INTERP)
#if defined(VAR_UV)
	uv_interp = uv_attrib;
#else
	uv_interp = vec2(0.0);
#endif
#endif

#if defined(VAR_LIGHTMAP)
	uv2_interp = lightmap_uv_rect.zw * uv2_attrib + lightmap_uv_rect.xy;
#elif defined(ENABLE_UV2_INTERP)
#if defined(VAR_UV2)
	uv2_interp = uv2_attrib;
#else
	uv2_interp = vec2(0.0);
#endif
#endif

#if defined(OVERRIDE_POSITION)
	highp vec4 position;
#endif

	vec4 instance_custom = vec4(0.0);
#if defined(VAR_INSTANCING) && defined(VAR_INSTANCE_CUSTOM)
	instance_custom = instance_custom_attrib;
#endif

	highp mat4 local_projection = projection_matrix;

#if !defined(SKIP_TRANSFORM_USED) && defined(VERTEX_WORLD_COORDS_USED)
	vertex = world_matrix * vertex;
#if defined(ENSURE_CORRECT_NORMALS)
	mat3 normal_matrix = mat3(transpose(inverse(world_matrix)));
	normal = normal_matrix * normal;
#else
	normal = normalize((world_matrix * vec4(normal, 0.0)).xyz);
#endif
#if defined(ENABLE_TANGENT_INTERP) || defined(ENABLE_NORMALMAP) || defined(LIGHT_USE_ANISOTROPY)
	tangent = normalize((world_matrix * vec4(tangent, 0.0)).xyz);
	binormal = normalize((world_matrix * vec4(binormal, 0.0)).xyz);
#endif
#endif

	float roughness = 1.0;

#define projection_matrix local_projection
#define world_transform world_matrix

#if defined(VAR_SKELETON)
	{
		ivec4 bi = ivec4(bone_indices);
		highp mat4 m = skeleton_bone(bi.x) * bone_weights.x;
		m += skeleton_bone(bi.y) * bone_weights.y;
		m += skeleton_bone(bi.z) * bone_weights.z;
		m += skeleton_bone(bi.w) * bone_weights.w;
		world_matrix = world_matrix * transpose(m);
	}
#endif

	float point_size = 1.0;
	highp mat4 modelview = camera_inverse_matrix * world_matrix;
	{
@CODE@
	}
	gl_PointSize = point_size;

#if !defined(SKIP_TRANSFORM_USED) && !defined(VERTEX_WORLD_COORDS_USED)
	vertex = modelview * vertex;
#if defined(ENSURE_CORRECT_NORMALS)
	mat3 normal_matrix = mat3(transpose(inverse(modelview)));
	normal = normal_matrix * normal;
#else
	normal = normalize((modelview * vec4(normal, 0.0)).xyz);
#endif
#if defined(ENABLE_TANGENT_INTERP) || defined(ENABLE_NORMALMAP) || defined(LIGHT_USE_ANISOTROPY)
	tangent = normalize((modelview * vec4(tangent, 0.0)).xyz);
	binormal = normalize((modelview * vec4(binormal, 0.0)).xyz);
#endif
#endif

#if !defined(SKIP_TRANSFORM_USED) && defined(VERTEX_WORLD_COORDS_USED)
	vertex = camera_inverse_matrix * vertex;
	normal = normalize((camera_inverse_matrix * vec4(normal, 0.0)).xyz);
#if defined(ENABLE_TANGENT_INTERP) || defined(ENABLE_NORMALMAP) || defined(LIGHT_USE_ANISOTROPY)
	tangent = normalize((camera_inverse_matrix * vec4(tangent, 0.0)).xyz);
	binormal = normalize((camera_inverse_matrix * vec4(binormal, 0.0)).xyz);
#endif
#endif

	vertex_interp = vertex.xyz;
	normal_interp = normal;
#if defined(ENABLE_TANGENT_INTERP) || defined(ENABLE_NORMALMAP) || defined(LIGHT_USE_ANISOTROPY)
	tangent_interp = tangent;
	binormal_interp = binormal;
#endif

#if defined(OVERRIDE_POSITION)
	gl_Position = position;
#else
	gl_Position = projection_matrix * vec4(vertex_interp, 1.0);
#endif
	// Godot 3 uses GL clip space: flip Y for the target's row order and remap
	// z from [-1, 1] to deko3d's [0, 1].
	gl_Position.y *= scene_params2.x;
	gl_Position.z = (gl_Position.z + gl_Position.w) * 0.5;
}
)";

static const char *DEKO3D_SCENE_FRAGMENT = R"(#version 460
@DEFINES@
layout(location = 0) in highp vec3 vertex_interp;
layout(location = 1) in vec3 normal_interp;
#if defined(ENABLE_COLOR_INTERP)
layout(location = 2) in vec4 color_interp;
#endif
#if defined(ENABLE_UV_INTERP)
layout(location = 3) in vec2 uv_interp;
#endif
#if defined(ENABLE_UV2_INTERP) || defined(VAR_LIGHTMAP)
layout(location = 4) in vec2 uv2_interp;
#endif
#if defined(ENABLE_TANGENT_INTERP) || defined(ENABLE_NORMALMAP) || defined(LIGHT_USE_ANISOTROPY)
layout(location = 5) in vec3 tangent_interp;
layout(location = 6) in vec3 binormal_interp;
#endif

layout(location = 0) out vec4 frag_color_final;

@COMMON@

struct LightData {
	highp vec4 light_pos_inv_radius;
	highp vec4 light_direction_attenuation;
	highp vec4 light_color_energy;
	highp vec4 light_params; // spot attenuation, spot cutoff, specular, -
	highp vec4 shadow_color_contact;
};

layout(std140, binding = 3) uniform LightBlock {
	LightData directional_lights[4];
	LightData omni_lights[64];
	LightData spot_lights[64];
};

layout(binding = 0) uniform highp sampler2D screen_texture;
layout(binding = 1) uniform highp sampler2D depth_buffer;
#if defined(VAR_LIGHTMAP)
layout(binding = 2) uniform highp sampler2D lightmap;
#endif

@GLOBALS@

float G_GGX_2cos(float cos_theta_m, float alpha) {
	float k = 0.5 * alpha;
	return 0.5 / (cos_theta_m * (1.0 - k) + k);
}

float D_GGX(float cos_theta_m, float alpha) {
	float alpha2 = alpha * alpha;
	float d = 1.0 + (alpha2 - 1.0) * cos_theta_m * cos_theta_m;
	return alpha2 / (M_PI * d * d);
}

float G_GGX_anisotropic_2cos(float cos_theta_m, float alpha_x, float alpha_y, float cos_phi, float sin_phi) {
	float cos2 = cos_theta_m * cos_theta_m;
	float sin2 = (1.0 - cos2);
	float s_x = alpha_x * cos_phi;
	float s_y = alpha_y * sin_phi;
	return 1.0 / max(cos_theta_m + sqrt(cos2 + (s_x * s_x + s_y * s_y) * sin2), 0.001);
}

float D_GGX_anisotropic(float cos_theta_m, float alpha_x, float alpha_y, float cos_phi, float sin_phi) {
	float cos2 = cos_theta_m * cos_theta_m;
	float sin2 = (1.0 - cos2);
	float r_x = cos_phi / alpha_x;
	float r_y = sin_phi / alpha_y;
	float d = cos2 + sin2 * (r_x * r_x + r_y * r_y);
	return 1.0 / max(M_PI * alpha_x * alpha_y * d * d, 0.001);
}

float SchlickFresnel(float u) {
	float m = 1.0 - u;
	float m2 = m * m;
	return m2 * m2 * m;
}

float GTR1(float NdotH, float a) {
	if (a >= 1.0)
		return 1.0 / M_PI;
	float a2 = a * a;
	float t = 1.0 + (a2 - 1.0) * NdotH * NdotH;
	return (a2 - 1.0) / (M_PI * log(a2) * t);
}

vec3 F0(float metallic, float specular, vec3 albedo) {
	float dielectric = 0.16 * specular * specular;
	return mix(vec3(dielectric), albedo, vec3(metallic));
}

void light_compute(vec3 N, vec3 L, vec3 V, vec3 B, vec3 T, vec3 light_color, vec3 attenuation, vec3 diffuse_color, vec3 transmission, float specular_blob_intensity, float roughness, float metallic, float specular, float rim, float rim_tint, float clearcoat, float clearcoat_gloss, float anisotropy, inout vec3 diffuse_light, inout vec3 specular_light, inout float alpha) {
#if defined(USE_LIGHT_SHADER_CODE)
	vec3 normal = N;
	vec3 albedo = diffuse_color;
	vec3 light = L;
	vec3 view = V;
	{
@LIGHT_CODE@
	}
#else
	float NdotL = dot(N, L);
	float cNdotL = max(NdotL, 0.0);
	float NdotV = dot(N, V);
	float cNdotV = max(NdotV, 0.0);

#if !defined(SPECULAR_DISABLED) && !defined(SPECULAR_SCHLICK_GGX) && !defined(SPECULAR_BLINN) && !defined(SPECULAR_PHONG) && !defined(SPECULAR_TOON)
#define SPECULAR_SCHLICK_GGX
#endif

#if defined(DIFFUSE_BURLEY) || defined(SPECULAR_BLINN) || defined(SPECULAR_SCHLICK_GGX) || defined(LIGHT_USE_CLEARCOAT)
	vec3 H = normalize(V + L);
#endif
#if defined(SPECULAR_BLINN) || defined(SPECULAR_SCHLICK_GGX) || defined(LIGHT_USE_CLEARCOAT)
	float cNdotH = max(dot(N, H), 0.0);
#endif
#if defined(DIFFUSE_BURLEY) || defined(SPECULAR_SCHLICK_GGX) || defined(LIGHT_USE_CLEARCOAT)
	float cLdotH = max(dot(L, H), 0.0);
#endif

	if (metallic < 1.0) {
#if defined(DIFFUSE_OREN_NAYAR)
		vec3 diffuse_brdf_NL;
#else
		float diffuse_brdf_NL;
#endif

#if defined(DIFFUSE_LAMBERT_WRAP)
		diffuse_brdf_NL = max(0.0, (NdotL + roughness) / ((1.0 + roughness) * (1.0 + roughness)));
#elif defined(DIFFUSE_OREN_NAYAR)
		{
			float LdotV = dot(L, V);
			float s = LdotV - NdotL * NdotV;
			float t = mix(1.0, max(NdotL, NdotV), step(0.0, s));
			float sigma2 = roughness * roughness;
			vec3 A = 1.0 + sigma2 * (-0.5 / (sigma2 + 0.33) + 0.17 * diffuse_color / (sigma2 + 0.13));
			float B = 0.45 * sigma2 / (sigma2 + 0.09);
			diffuse_brdf_NL = cNdotL * (A + vec3(B) * s / t) * (1.0 / M_PI);
		}
#elif defined(DIFFUSE_TOON)
		diffuse_brdf_NL = smoothstep(-roughness, max(roughness, 0.01), NdotL);
#elif defined(DIFFUSE_BURLEY)
		{
			float FD90_minus_1 = 2.0 * cLdotH * cLdotH * roughness - 0.5;
			float FdV = 1.0 + FD90_minus_1 * SchlickFresnel(cNdotV);
			float FdL = 1.0 + FD90_minus_1 * SchlickFresnel(cNdotL);
			diffuse_brdf_NL = (1.0 / M_PI) * FdV * FdL * cNdotL;
		}
#else
		diffuse_brdf_NL = cNdotL * (1.0 / M_PI);
#endif

		diffuse_light += light_color * diffuse_color * diffuse_brdf_NL * attenuation;

#if defined(TRANSMISSION_USED)
		diffuse_light += light_color * diffuse_color * (vec3(1.0 / M_PI) - diffuse_brdf_NL) * transmission * attenuation;
#endif

#if defined(LIGHT_USE_RIM)
		float rim_light = pow(max(0.0, 1.0 - cNdotV), max(0.0, (1.0 - roughness) * 16.0));
		diffuse_light += rim_light * rim * mix(vec3(1.0), diffuse_color, rim_tint) * light_color;
#endif
	}

	if (roughness > 0.0) {
#if defined(SPECULAR_BLINN)
		float shininess = exp2(15.0 * (1.0 - roughness) + 1.0) * 0.25;
		float blinn = pow(cNdotH, shininess);
		blinn *= (shininess + 2.0) * (1.0 / (8.0 * M_PI));
		specular_light += light_color * blinn * specular_blob_intensity * attenuation * diffuse_color * specular;
#elif defined(SPECULAR_PHONG)
		vec3 R = normalize(-reflect(L, N));
		float cRdotV = max(0.0, dot(R, V));
		float shininess = exp2(15.0 * (1.0 - roughness) + 1.0) * 0.25;
		float phong = pow(cRdotV, shininess);
		phong *= (shininess + 1.0) * (1.0 / (8.0 * M_PI));
		specular_light += light_color * phong * specular_blob_intensity * attenuation * diffuse_color * specular;
#elif defined(SPECULAR_TOON)
		vec3 R = normalize(-reflect(L, N));
		float RdotV = dot(R, V);
		float mid = 1.0 - roughness;
		mid *= mid;
		float intensity = smoothstep(mid - roughness * 0.5, mid + roughness * 0.5, RdotV) * mid;
		diffuse_light += light_color * intensity * specular_blob_intensity * attenuation;
#elif defined(SPECULAR_DISABLED)
#elif defined(SPECULAR_SCHLICK_GGX)
#if defined(LIGHT_USE_ANISOTROPY)
		float alpha_ggx = roughness * roughness;
		float aspect = sqrt(1.0 - anisotropy * 0.9);
		float ax = alpha_ggx / aspect;
		float ay = alpha_ggx * aspect;
		float XdotH = dot(T, H);
		float YdotH = dot(B, H);
		float D = D_GGX_anisotropic(cNdotH, ax, ay, XdotH, YdotH);
		float G = G_GGX_anisotropic_2cos(cNdotL, ax, ay, XdotH, YdotH) * G_GGX_anisotropic_2cos(cNdotV, ax, ay, XdotH, YdotH);
#else
		float alpha_ggx = roughness * roughness;
		float D = D_GGX(cNdotH, alpha_ggx);
		float G = G_GGX_2cos(cNdotL, alpha_ggx) * G_GGX_2cos(cNdotV, alpha_ggx);
#endif
		vec3 f0 = F0(metallic, specular, diffuse_color);
		float cLdotH5 = SchlickFresnel(cLdotH);
		vec3 F = mix(vec3(cLdotH5), vec3(1.0), f0);
		vec3 specular_brdf_NL = cNdotL * D * F * G;
		specular_light += specular_brdf_NL * light_color * specular_blob_intensity * attenuation;
#endif

#if defined(LIGHT_USE_CLEARCOAT)
#if !defined(SPECULAR_SCHLICK_GGX)
		float cLdotH5 = SchlickFresnel(cLdotH);
#endif
		float Dr = GTR1(cNdotH, mix(.1, .001, clearcoat_gloss));
		float Fr = mix(.04, 1.0, cLdotH5);
		float Gr = G_GGX_2cos(cNdotL, .25) * G_GGX_2cos(cNdotV, .25);
		float clearcoat_specular_brdf_NL = 0.25 * clearcoat * Gr * Fr * Dr * cNdotL;
		specular_light += clearcoat_specular_brdf_NL * light_color * specular_blob_intensity * attenuation;
#endif
	}

#if defined(USE_SHADOW_TO_OPACITY)
	alpha = min(alpha, clamp(1.0 - length(attenuation), 0.0, 1.0));
#endif
#endif
}

void light_process_omni(int idx, vec3 vertex, vec3 eye_vec, vec3 normal, vec3 binormal, vec3 tangent, vec3 albedo, vec3 transmission, float roughness, float metallic, float specular, float rim, float rim_tint, float clearcoat, float clearcoat_gloss, float anisotropy, float p_blob_intensity, inout vec3 diffuse_light, inout vec3 specular_light, inout float alpha) {
	vec3 light_rel_vec = omni_lights[idx].light_pos_inv_radius.xyz - vertex;
	float light_length = length(light_rel_vec);
	float normalized_distance = light_length * omni_lights[idx].light_pos_inv_radius.w;
	float omni_attenuation = 0.0;
	if (normalized_distance < 1.0) {
		omni_attenuation = pow(1.0 - normalized_distance, omni_lights[idx].light_direction_attenuation.w);
	}
	vec3 light_attenuation = vec3(omni_attenuation);
	light_compute(normal, normalize(light_rel_vec), eye_vec, binormal, tangent, omni_lights[idx].light_color_energy.rgb, light_attenuation, albedo, transmission, omni_lights[idx].light_params.z * p_blob_intensity, roughness, metallic, specular, rim * omni_attenuation, rim_tint, clearcoat, clearcoat_gloss, anisotropy, diffuse_light, specular_light, alpha);
}

void light_process_spot(int idx, vec3 vertex, vec3 eye_vec, vec3 normal, vec3 binormal, vec3 tangent, vec3 albedo, vec3 transmission, float roughness, float metallic, float specular, float rim, float rim_tint, float clearcoat, float clearcoat_gloss, float anisotropy, float p_blob_intensity, inout vec3 diffuse_light, inout vec3 specular_light, inout float alpha) {
	vec3 light_rel_vec = spot_lights[idx].light_pos_inv_radius.xyz - vertex;
	float light_length = length(light_rel_vec);
	float normalized_distance = light_length * spot_lights[idx].light_pos_inv_radius.w;
	float spot_attenuation = 0.0;
	if (normalized_distance < 1.0) {
		spot_attenuation = pow(1.0 - normalized_distance, spot_lights[idx].light_direction_attenuation.w);
	}
	vec3 spot_dir = spot_lights[idx].light_direction_attenuation.xyz;
	float spot_cutoff = spot_lights[idx].light_params.y;
	float scos = max(dot(-normalize(light_rel_vec), spot_dir), spot_cutoff);
	float spot_rim = max(0.0001, (1.0 - scos) / (1.0 - spot_cutoff));
	spot_attenuation *= 1.0 - pow(spot_rim, spot_lights[idx].light_params.x);
	vec3 light_attenuation = vec3(spot_attenuation);
	light_compute(normal, normalize(light_rel_vec), eye_vec, binormal, tangent, spot_lights[idx].light_color_energy.rgb, light_attenuation, albedo, transmission, spot_lights[idx].light_params.z * p_blob_intensity, roughness, metallic, specular, rim * spot_attenuation, rim_tint, clearcoat, clearcoat_gloss, anisotropy, diffuse_light, specular_light, alpha);
}

vec3 tonemap_filmic(vec3 color, float white) {
	const float exposure_bias = 2.0f;
	const float A = 0.22f * exposure_bias * exposure_bias;
	const float B = 0.30f * exposure_bias;
	const float C = 0.10f;
	const float D = 0.20f;
	const float E = 0.01f;
	const float F = 0.30f;
	vec3 color_tonemapped = ((color * (A * color + C * B) + D * E) / (color * (A * color + B) + D * F)) - E / F;
	float white_tonemapped = ((white * (A * white + C * B) + D * E) / (white * (A * white + B) + D * F)) - E / F;
	return clamp(color_tonemapped / white_tonemapped, vec3(0.0f), vec3(1.0f));
}

vec3 tonemap_aces(vec3 color, float white) {
	const float exposure_bias = 0.85f;
	const float A = 2.51f * exposure_bias * exposure_bias;
	const float B = 0.03f * exposure_bias;
	const float C = 2.43f * exposure_bias * exposure_bias;
	const float D = 0.59f * exposure_bias;
	const float E = 0.14f;
	vec3 color_tonemapped = (color * (A * color + B)) / (color * (C * color + D) + E);
	float white_tonemapped = (white * (A * white + B)) / (white * (C * white + D) + E);
	return clamp(color_tonemapped / white_tonemapped, vec3(0.0f), vec3(1.0f));
}

vec3 tonemap_reinhard(vec3 color, float white) {
	return clamp((white * color + color) / (color * white + white), vec3(0.0f), vec3(1.0f));
}

vec3 linear_to_srgb(vec3 color) {
	const vec3 a = vec3(0.055f);
	return mix((vec3(1.0f) + a) * pow(color.rgb, vec3(1.0f / 2.4f)) - a, 12.92f * color.rgb, lessThan(color.rgb, vec3(0.0031308f)));
}

// GLES3's tonemap pass, done per fragment: exposure, tone mapper, -> sRGB,
// brightness/contrast/saturation adjustment.
vec3 finish_color(vec3 color) {
	color *= scene_params2.z;
	int tonemapper = int(scene_params2.y);
	float white = scene_params2.w;
	if (tonemapper != 0) {
		color = max(vec3(0.0), color);
		if (tonemapper == 1) {
			color = tonemap_reinhard(color, white);
		} else if (tonemapper == 2) {
			color = tonemap_filmic(color, white);
		} else {
			color = tonemap_aces(color, white);
		}
	}
	if (scene_params3.y < 0.5) {
		color = linear_to_srgb(clamp(color, vec3(0.0), vec3(1.0)));
	}
	if (scene_adjustments.x > 0.5) {
		color = mix(vec3(0.0), color, scene_adjustments.y);
		color = mix(vec3(0.5), color, scene_adjustments.z);
		color = mix(vec3(dot(vec3(1.0), color) * 0.33333), color, scene_adjustments.w);
	}
	return color;
}

void main() {
	highp vec3 vertex = vertex_interp;
	vec3 view = -normalize(vertex_interp);
	vec3 albedo = vec3(1.0);
	vec3 transmission = vec3(0.0);
	float metallic = 0.0;
	float specular = 0.5;
	vec3 emission = vec3(0.0);
	float roughness = 1.0;
	float rim = 0.0;
	float rim_tint = 0.0;
	float clearcoat = 0.0;
	float clearcoat_gloss = 0.0;
	float anisotropy = 0.0;
	vec2 anisotropy_flow = vec2(1.0, 0.0);
#if defined(ENABLE_AO)
	float ao = 1.0;
	float ao_light_affect = 0.0;
#endif
	float alpha = 1.0;
#if defined(ALPHA_SCISSOR_USED)
	float alpha_scissor = 0.5;
#endif
#if defined(ENABLE_TANGENT_INTERP) || defined(ENABLE_NORMALMAP) || defined(LIGHT_USE_ANISOTROPY)
	vec3 binormal = normalize(binormal_interp);
	vec3 tangent = normalize(tangent_interp);
#else
	vec3 binormal = vec3(0.0);
	vec3 tangent = vec3(0.0);
#endif
	vec3 normal = normalize(normal_interp);
#if defined(DO_SIDE_CHECK)
	if (!gl_FrontFacing) {
		normal = -normal;
	}
#endif
#if defined(ENABLE_UV_INTERP)
	vec2 uv = uv_interp;
#endif
#if defined(ENABLE_UV2_INTERP)
	vec2 uv2 = uv2_interp;
#endif
#if defined(ENABLE_COLOR_INTERP)
	vec4 color = color_interp;
#endif
#if defined(ENABLE_NORMALMAP)
	vec3 normalmap = vec3(0.5);
#endif
	float normaldepth = 1.0;
#if defined(SCREEN_UV_USED)
	vec2 screen_uv = gl_FragCoord.xy * screen_pixel_size;
#endif
#if defined(ENABLE_SSS)
	float sss_strength = 0.0;
#endif

	{
@CODE@
	}

#if !defined(USE_SHADOW_TO_OPACITY)
#if defined(ALPHA_SCISSOR_USED)
	if (alpha < alpha_scissor) {
		discard;
	}
#endif
#endif

#if defined(ENABLE_NORMALMAP)
	normalmap.xy = normalmap.xy * 2.0 - 1.0;
	normalmap.z = sqrt(max(0.0, 1.0 - dot(normalmap.xy, normalmap.xy)));
	normal = normalize(mix(normal, tangent * normalmap.x + binormal * normalmap.y + normal * normalmap.z, normaldepth));
#endif

#if defined(LIGHT_USE_ANISOTROPY)
	if (anisotropy > 0.01) {
		mat3 rot = mat3(tangent, binormal, normal);
		tangent = normalize(rot * vec3(anisotropy_flow.x, anisotropy_flow.y, 0.0));
		binormal = normalize(rot * vec3(-anisotropy_flow.y, anisotropy_flow.x, 0.0));
	}
#endif

	vec4 frag_color;

#if defined(SHADELESS)
	frag_color = vec4(albedo, alpha);
#else
	vec3 specular_light = vec3(0.0);
	vec3 diffuse_light = vec3(0.0);
	vec3 ambient_light;
	vec3 env_reflection_light = vec3(0.0);
	vec3 eye_vec = view;

	float ndotv = clamp(dot(normal, eye_vec), 0.0, 1.0);
	vec3 f0 = F0(metallic, specular, albedo);
	vec3 F = f0 + (max(vec3(1.0 - roughness), f0) - f0) * pow(1.0 - ndotv, 5.0);

#if defined(AMBIENT_LIGHT_DISABLED)
	ambient_light = vec3(0.0);
#else
	ambient_light = ambient_light_color.rgb;
	env_reflection_light = bg_color.rgb * bg_energy;
#endif
	ambient_light *= ambient_energy;
#if defined(VAR_LIGHTMAP)
	ambient_light = texture(lightmap, uv2_interp).rgb * lightmap_params.x;
#endif

	float specular_blob_intensity = 1.0;
#if defined(SPECULAR_TOON)
	specular_blob_intensity *= specular * 2.0;
#endif

	specular_light += env_reflection_light;

	{
#if defined(DIFFUSE_TOON)
		specular_light *= specular * metallic * albedo * 2.0;
#else
		const vec4 c0 = vec4(-1.0, -0.0275, -0.572, 0.022);
		const vec4 c1 = vec4(1.0, 0.0425, 1.04, -0.04);
		vec4 r = roughness * c0 + c1;
		float a004 = min(r.x * r.x, exp2(-9.28 * ndotv)) * r.x + r.y;
		vec2 env = vec2(-1.04, 1.04) * a004 + r.zw;
		specular_light *= env.x * F + env.y;
#endif
	}

	int directional_count = int(scene_params3.x);
	for (int i = 0; i < 4; i++) {
		if (i >= directional_count) {
			break;
		}
		light_compute(normal, -directional_lights[i].light_direction_attenuation.xyz, eye_vec, binormal, tangent, directional_lights[i].light_color_energy.rgb, vec3(1.0), albedo, transmission, directional_lights[i].light_params.z * specular_blob_intensity, roughness, metallic, specular, rim, rim_tint, clearcoat, clearcoat_gloss, anisotropy, diffuse_light, specular_light, alpha);
	}

	for (int i = 0; i < 8; i++) {
		if (i >= instance_light_counts.x) {
			break;
		}
		light_process_omni(omni_light_indices[i >> 2][i & 3], vertex, eye_vec, normal, binormal, tangent, albedo, transmission, roughness, metallic, specular, rim, rim_tint, clearcoat, clearcoat_gloss, anisotropy, specular_blob_intensity, diffuse_light, specular_light, alpha);
	}
	for (int i = 0; i < 8; i++) {
		if (i >= instance_light_counts.y) {
			break;
		}
		light_process_spot(spot_light_indices[i >> 2][i & 3], vertex, eye_vec, normal, binormal, tangent, albedo, transmission, roughness, metallic, specular, rim, rim_tint, clearcoat, clearcoat_gloss, anisotropy, specular_blob_intensity, diffuse_light, specular_light, alpha);
	}

#if defined(USE_SHADOW_TO_OPACITY)
	alpha = min(alpha, clamp(length(ambient_light), 0.0, 1.0));
#if defined(ALPHA_SCISSOR_USED)
	if (alpha < alpha_scissor) {
		discard;
	}
#endif
#endif

	ambient_light *= albedo;
#if defined(ENABLE_AO)
	ambient_light *= ao;
	ao_light_affect = mix(1.0, ao, ao_light_affect);
	specular_light *= ao_light_affect;
	diffuse_light *= ao_light_affect;
#endif
	diffuse_light *= 1.0 - metallic;
	ambient_light *= 1.0 - metallic;

	if (fog_color_enabled.a > 0.5) {
		float fog_amount = 0.0;
		vec3 fog_color = fog_color_enabled.rgb;
		if (directional_count > 0) {
			fog_color = mix(fog_color_enabled.rgb, fog_sun_color_amount.rgb, fog_sun_color_amount.a * pow(max(dot(normalize(vertex), -directional_lights[0].light_direction_attenuation.xyz), 0.0), 8.0));
		}
		if (fog_depth_params.x > 0.5) {
			float fog_far = fog_depth_params.z > 0.0 ? fog_depth_params.z : z_far;
			float fog_z = smoothstep(fog_depth_params.y, fog_far, length(vertex));
			fog_amount = pow(fog_z, fog_depth_params.w) * fog_misc_params.x;
			if (fog_misc_params.y > 0.5) {
				vec3 total_light = emission + ambient_light + specular_light + diffuse_light;
				float transmit = pow(fog_z, fog_misc_params.z);
				fog_color = mix(max(total_light, fog_color), fog_color, transmit);
			}
		}
		if (fog_height_params.x > 0.5) {
			float y = (camera_matrix * vec4(vertex, 1.0)).y;
			fog_amount = max(fog_amount, pow(smoothstep(fog_height_params.y, fog_height_params.z, y), fog_height_params.w));
		}
		float rev_amount = 1.0 - fog_amount;
		emission = emission * rev_amount + fog_color * fog_amount;
		ambient_light *= rev_amount;
		specular_light *= rev_amount;
		diffuse_light *= rev_amount;
	}

	frag_color = vec4(ambient_light + diffuse_light + specular_light + emission, alpha);
#endif

	frag_color.rgb = finish_color(frag_color.rgb);
	frag_color_final = frag_color;
}
)";

// Sky / background: a full-screen triangle sampling an equirectangular
// panorama (GLES3 copy.glsl USE_PANORAMA), drawn before opaque geometry.
static const char *DEKO3D_SKY_VERTEX = R"(#version 460
layout(location = 0) out highp vec2 ndc;
layout(std140, binding = 0) uniform SkyData {
	highp mat4 inv_projection;
	highp mat4 sky_basis; // camera basis, then inverse sky orientation
	highp vec4 sky_params; // energy, clip Y sign, -, -
};
void main() {
	vec2 p = vec2(float((gl_VertexID & 1) << 2) - 1.0, float((gl_VertexID & 2) << 1) - 1.0);
	ndc = p;
	gl_Position = vec4(p.x, p.y * sky_params.y, 1.0, 1.0);
}
)";

static const char *DEKO3D_SKY_FRAGMENT = R"(#version 460
#define M_PI 3.14159265359
layout(location = 0) in highp vec2 ndc;
layout(location = 0) out vec4 frag_color;
layout(std140, binding = 0) uniform SkyData {
	highp mat4 inv_projection;
	highp mat4 sky_basis;
	highp vec4 sky_params;
};
layout(binding = 0) uniform highp sampler2D panorama;

vec3 linear_to_srgb(vec3 color) {
	const vec3 a = vec3(0.055f);
	return mix((vec3(1.0f) + a) * pow(color.rgb, vec3(1.0f / 2.4f)) - a, 12.92f * color.rgb, lessThan(color.rgb, vec3(0.0031308f)));
}

void main() {
	highp vec4 ray = inv_projection * vec4(ndc, 1.0, 1.0);
	highp vec3 dir = normalize(mat3(sky_basis) * normalize(ray.xyz / ray.w));
	dir.z = -dir.z;
	vec2 st = vec2(atan(dir.x, dir.z), acos(clamp(dir.y, -1.0, 1.0)));
	if (st.x < 0.0) {
		st.x += M_PI * 2.0;
	}
	st /= vec2(M_PI * 2.0, M_PI);
	vec3 c = textureLod(panorama, st, 0.0).rgb * sky_params.x;
	// The panorama is sampled through an sRGB view when it is sRGB, so c is
	// linear here; bring it back to the target's sRGB encoding.
	if (sky_params.z < 0.5) {
		c = linear_to_srgb(clamp(c, vec3(0.0), vec3(1.0)));
	}
	frag_color = vec4(c, 1.0);
}
)";

#endif // DEKO3D_SCENE_GLSL_H
