/**************************************************************************/
/*  rasterizer_storage_deko3d_shaders.cpp                                 */
/**************************************************************************/
/* Shader + material storage for the deko3d rasterizer (stage 2b).        */
/*                                                                        */
/* canvas_item shaders are translated by Godot's own ShaderCompilerGLES3  */
/* (same renames/builtins as the GL renderer), then wrapped in a deko3d   */
/* GLSL template: uniforms move into UBOs, samplers and varyings get the  */
/* explicit bindings/locations uam needs, and the result is compiled on   */
/* device by uam on first use (cached on the SD card).                    */
/**************************************************************************/

#ifdef DEKO3D_ENABLED

#include "rasterizer_storage_deko3d.h"

#include "deko3d_scene_glsl.h"
#include "deko3d_std140.h"

#include "core/print_string.h"
#include "core/variant.h"

/* ---------------------------------------------------------------------- */
/* GLSL templates                                                         */
/* ---------------------------------------------------------------------- */

static const char *CANVAS_COMMON = R"(
layout(std140, binding = 0) uniform CanvasItemData {
	highp mat4 projection_matrix;
	highp mat4 modelview_matrix;
	highp mat4 extra_matrix;
	highp vec4 final_modulate;
	highp vec2 color_texpixel_size;
	highp vec2 screen_pixel_size;
	highp float time;
};
#define final_modulate_alias final_modulate
const bool at_light_pass = false;
#ifdef USE_MATERIAL
layout(std140, binding = 2) uniform MaterialUniforms {
@MATERIAL_UNIFORMS@
};
#endif
)";

static const char *CANVAS_VERTEX_TEMPLATE = R"(#version 460
@DEFINES@
layout(location = 0) in highp vec2 vertex;
layout(location = 1) in highp vec2 uv_attrib;
layout(location = 2) in highp vec4 color_attrib;
layout(location = 0) out highp vec2 uv_interp;
layout(location = 1) out highp vec4 color_interp;
@COMMON@
@GLOBALS@
void main() {
	vec4 color = color_attrib;
	vec4 instance_custom = vec4(0.0);
	uv_interp = uv_attrib;
	highp vec4 outvec = vec4(vertex, 0.0, 1.0);
	float point_size = 1.0;
	vec2 uv = uv_interp;
	{
@CODE@
	}
	gl_PointSize = point_size;
	uv_interp = uv;
#if !defined(SKIP_TRANSFORM_USED)
	outvec = extra_matrix * outvec;
	outvec = modelview_matrix * outvec;
#endif
	color_interp = color;
	gl_Position = projection_matrix * outvec;
}
)";

static const char *CANVAS_FRAGMENT_TEMPLATE = R"(#version 460
@DEFINES@
layout(location = 0) in highp vec2 uv_interp;
layout(location = 1) in highp vec4 color_interp;
layout(location = 0) out highp vec4 frag_color;
layout(binding = 0) uniform sampler2D color_texture;
layout(binding = 1) uniform sampler2D normal_texture;
layout(binding = 2) uniform sampler2D screen_texture;
@COMMON@
@GLOBALS@
void main() {
	vec4 color = color_interp;
	vec2 uv = uv_interp;
#if !defined(COLOR_USED)
	color *= texture(color_texture, uv);
#endif
	vec3 normal = vec3(0.0, 0.0, 1.0);
	vec2 screen_uv = gl_FragCoord.xy * screen_pixel_size;
	{
		float normal_depth = 1.0;
		vec3 normal_map = vec3(0.0, 0.0, 1.0);
@CODE@
	}
#if !defined(MODULATE_USED)
	color *= final_modulate;
#endif
	frag_color = color;
}
)";

/* ---------------------------------------------------------------------- */
/* GLSL post-processing for uam                                           */
/* ---------------------------------------------------------------------- */

// `uniform <prec> samplerX m_name;` -> `layout(binding = N) uniform ...`.
static String _bind_texture_uniforms(const String &p_globals, const Vector<StringName> &p_textures, int p_base = DEKO3D_CANVAS_TEX_MATERIAL_BASE) {
	Vector<String> lines = p_globals.split("\n");
	for (int i = 0; i < lines.size(); i++) {
		String l = lines[i].strip_edges();
		if (!l.begins_with("uniform ") || !l.ends_with(";")) {
			continue;
		}
		const String name = l.substr(0, l.length() - 1).get_slice(" ", l.get_slice_count(" ") - 1);
		for (int t = 0; t < p_textures.size(); t++) {
			if (String(p_textures[t]) == name) {
				lines.write[i] = "layout(binding = " + itos(p_base + t) + ") " + l;
				break;
			}
		}
	}
	return String("\n").join(lines);
}

static int _varying_slots(const String &p_type) {
	if (p_type == "mat2") {
		return 2;
	} else if (p_type == "mat3") {
		return 3;
	} else if (p_type == "mat4") {
		return 4;
	}
	return 1;
}

// Separately compiled stages only link varyings by location: give each
// `out`/`in` declaration (in the order the compiler emitted them, which is the
// same for both stages) an explicit location.
static String _locate_varyings(const String &p_globals, const String &p_direction, int p_base = DEKO3D_CANVAS_VARYING_BASE) {
	Vector<String> lines = p_globals.split("\n");
	int location = p_base;
	for (int i = 0; i < lines.size(); i++) {
		const String l = lines[i].strip_edges();
		if (!l.ends_with(";")) {
			continue;
		}
		Vector<String> tokens = l.substr(0, l.length() - 1).split(" ", false);
		if (tokens.size() < 3) {
			continue;
		}
		int q = 0;
		if (tokens[0] == "flat" || tokens[0] == "noperspective" || tokens[0] == "smooth") {
			q = 1;
		}
		if (tokens[q] != p_direction) {
			continue;
		}
		String name = tokens[tokens.size() - 1];
		const String type = tokens[tokens.size() - 2];
		int count = 1;
		if (name.find("[") != -1) {
			count = MAX(1, name.get_slice("[", 1).get_slice("]", 0).to_int());
		}
		lines.write[i] = "layout(location = " + itos(location) + ") " + l;
		location += _varying_slots(type) * count;
	}
	return String("\n").join(lines);
}

static String _fill_template(const char *p_template, const String &p_defines, const String &p_material_uniforms, const String &p_globals, const String &p_code) {
	String common = String(CANVAS_COMMON).replace("@MATERIAL_UNIFORMS@", p_material_uniforms);
	String s = p_template;
	s = s.replace("@DEFINES@", p_defines);
	s = s.replace("@COMMON@", common);
	s = s.replace("@GLOBALS@", p_globals);
	s = s.replace("@CODE@", p_code);
	return s;
}

/* ---------------------------------------------------------------------- */
/* Shaders                                                                */
/* ---------------------------------------------------------------------- */

void RasterizerStorageDeko3d::_update_shader(Shader *p_shader) {
	p_shader->dirty = false;
	p_shader->valid = false;
	p_shader->uniforms.clear();
	p_shader->ubo_size = 0;
	p_shader->ubo_offsets.clear();
	p_shader->texture_uniforms.clear();
	p_shader->texture_hints.clear();
	p_shader->version++;

	if (p_shader->program_state == Shader::PROGRAM_OK) {
		ctx->free_deferred(p_shader->vertex_code);
		ctx->free_deferred(p_shader->fragment_code);
	}
	p_shader->program_state = Shader::PROGRAM_PENDING;
	_free_shader_programs(p_shader);

	if (p_shader->code.empty()) {
		return;
	}
	if (p_shader->mode == VS::SHADER_SPATIAL) {
		_update_spatial_shader(p_shader);
		return;
	}
	if (p_shader->mode != VS::SHADER_CANVAS_ITEM) {
		return; // Particles shaders: not supported (no GPU particles).
	}

	p_shader->blend_mode = Shader::BLEND_MIX;
	p_shader->light_mode = Shader::LIGHT_NORMAL;
	p_shader->uses_screen_texture = false;
	p_shader->uses_screen_uv = false;
	p_shader->uses_time = false;
	p_shader->uses_modulate = false;
	p_shader->uses_color = false;
	p_shader->uses_vertex = false;
	p_shader->uses_world_matrix = false;
	p_shader->uses_extra_matrix = false;
	p_shader->uses_projection_matrix = false;
	p_shader->uses_instance_custom = false;

	ShaderCompilerGLES3::IdentifierActions &a = canvas_actions;
	a.render_mode_values.clear();
	a.render_mode_flags.clear();
	a.usage_flag_pointers.clear();
	a.write_flag_pointers.clear();
	a.render_mode_values["blend_add"] = Pair<int *, int>(&p_shader->blend_mode, Shader::BLEND_ADD);
	a.render_mode_values["blend_mix"] = Pair<int *, int>(&p_shader->blend_mode, Shader::BLEND_MIX);
	a.render_mode_values["blend_sub"] = Pair<int *, int>(&p_shader->blend_mode, Shader::BLEND_SUB);
	a.render_mode_values["blend_mul"] = Pair<int *, int>(&p_shader->blend_mode, Shader::BLEND_MUL);
	a.render_mode_values["blend_premul_alpha"] = Pair<int *, int>(&p_shader->blend_mode, Shader::BLEND_PMALPHA);
	a.render_mode_values["blend_disabled"] = Pair<int *, int>(&p_shader->blend_mode, Shader::BLEND_DISABLED);
	a.render_mode_values["unshaded"] = Pair<int *, int>(&p_shader->light_mode, Shader::LIGHT_UNSHADED);
	a.render_mode_values["light_only"] = Pair<int *, int>(&p_shader->light_mode, Shader::LIGHT_ONLY);
	a.usage_flag_pointers["SCREEN_UV"] = &p_shader->uses_screen_uv;
	a.usage_flag_pointers["SCREEN_PIXEL_SIZE"] = &p_shader->uses_screen_uv;
	a.usage_flag_pointers["SCREEN_TEXTURE"] = &p_shader->uses_screen_texture;
	a.usage_flag_pointers["TIME"] = &p_shader->uses_time;
	a.usage_flag_pointers["MODULATE"] = &p_shader->uses_modulate;
	a.usage_flag_pointers["COLOR"] = &p_shader->uses_color;
	a.usage_flag_pointers["VERTEX"] = &p_shader->uses_vertex;
	a.usage_flag_pointers["WORLD_MATRIX"] = &p_shader->uses_world_matrix;
	a.usage_flag_pointers["EXTRA_MATRIX"] = &p_shader->uses_extra_matrix;
	a.usage_flag_pointers["PROJECTION_MATRIX"] = &p_shader->uses_projection_matrix;
	a.usage_flag_pointers["INSTANCE_CUSTOM"] = &p_shader->uses_instance_custom;
	a.uniforms = &p_shader->uniforms;

	ShaderCompilerGLES3::GeneratedCode gen;
	Error err = shader_compiler.compile(p_shader->mode, p_shader->code, &a, p_shader->path, gen);
	if (err != OK) {
		return; // ShaderLanguage already printed the error.
	}

	p_shader->ubo_size = gen.uniform_total_size;
	p_shader->ubo_offsets = gen.uniform_offsets;
	p_shader->texture_uniforms = gen.texture_uniforms;
	p_shader->texture_hints = gen.texture_hints;
	p_shader->uses_vertex_time = gen.uses_vertex_time;
	p_shader->uses_fragment_time = gen.uses_fragment_time;

	if (gen.texture_uniforms.size() > DEKO3D_CANVAS_MAX_MATERIAL_TEXTURES) {
		ERR_PRINT(vformat("deko3d: canvas shader uses %d textures (max %d).", gen.texture_uniforms.size(), DEKO3D_CANVAS_MAX_MATERIAL_TEXTURES));
		return;
	}

	String defines;
	for (int i = 0; i < gen.defines.size(); i++) {
		defines += String(gen.defines[i].get_data());
	}

	const String vertex_globals = _locate_varyings(_bind_texture_uniforms(gen.vertex_global, gen.texture_uniforms), "out");
	const String fragment_globals = _locate_varyings(_bind_texture_uniforms(gen.fragment_global, gen.texture_uniforms), "in");

	p_shader->vertex_glsl = _fill_template(CANVAS_VERTEX_TEMPLATE, defines, gen.uniforms, vertex_globals, gen.vertex);
	p_shader->fragment_glsl = _fill_template(CANVAS_FRAGMENT_TEMPLATE, defines, gen.uniforms, fragment_globals, gen.fragment);
	p_shader->valid = true;
}

bool RasterizerStorageDeko3d::shader_ensure_program(Shader *p_shader) {
	if (p_shader->dirty) {
		_update_shader(p_shader);
	}
	if (!p_shader->valid) {
		return false;
	}
	if (p_shader->program_state == Shader::PROGRAM_PENDING) {
		String log;
		bool ok = ctx->compile_shader(DkStage_Vertex, p_shader->vertex_glsl, p_shader->vertex, p_shader->vertex_code, &log);
		if (ok) {
			ok = ctx->compile_shader(DkStage_Fragment, p_shader->fragment_glsl, p_shader->fragment, p_shader->fragment_code, &log);
		}
		if (ok) {
			p_shader->program_state = Shader::PROGRAM_OK;
		} else {
			p_shader->program_state = Shader::PROGRAM_FAILED;
			ctx->free_deferred(p_shader->vertex_code);
			ERR_PRINT(vformat("deko3d: canvas shader '%s' failed to compile; drawing it with the default shader.\n--- vertex ---\n%s\n--- fragment ---\n%s",
					p_shader->path, p_shader->vertex_glsl, p_shader->fragment_glsl));
		}
	}
	return p_shader->program_state == Shader::PROGRAM_OK;
}

/* ---------------------------------------------------------------------- */
/* Spatial (3D) shaders                                                   */
/* ---------------------------------------------------------------------- */

void RasterizerStorageDeko3d::_free_shader_programs(Shader *p_shader) {
	for (Map<uint32_t, Shader::Program>::Element *E = p_shader->programs.front(); E; E = E->next()) {
		if (E->get().state == Shader::PROGRAM_OK) {
			ctx->free_deferred(E->get().vertex_code);
			ctx->free_deferred(E->get().fragment_code);
		}
	}
	p_shader->programs.clear();
}

void RasterizerStorageDeko3d::_update_spatial_shader(Shader *p_shader) {
	Shader::Spatial &sp = p_shader->spatial;
	sp = Shader::Spatial();
	p_shader->blend_mode = Shader::BLEND_MIX;
	p_shader->uses_time = false;

	// Same render modes / usage flags as RasterizerStorageGLES3::_update_shader.
	ShaderCompilerGLES3::IdentifierActions &a = scene_actions;
	a.render_mode_values.clear();
	a.render_mode_flags.clear();
	a.usage_flag_pointers.clear();
	a.write_flag_pointers.clear();
	a.render_mode_values["blend_add"] = Pair<int *, int>(&p_shader->blend_mode, Shader::BLEND_ADD);
	a.render_mode_values["blend_mix"] = Pair<int *, int>(&p_shader->blend_mode, Shader::BLEND_MIX);
	a.render_mode_values["blend_sub"] = Pair<int *, int>(&p_shader->blend_mode, Shader::BLEND_SUB);
	a.render_mode_values["blend_mul"] = Pair<int *, int>(&p_shader->blend_mode, Shader::BLEND_MUL);
	a.render_mode_values["depth_draw_opaque"] = Pair<int *, int>(&sp.depth_draw_mode, Shader::DEPTH_DRAW_OPAQUE);
	a.render_mode_values["depth_draw_always"] = Pair<int *, int>(&sp.depth_draw_mode, Shader::DEPTH_DRAW_ALWAYS);
	a.render_mode_values["depth_draw_never"] = Pair<int *, int>(&sp.depth_draw_mode, Shader::DEPTH_DRAW_NEVER);
	a.render_mode_values["depth_draw_alpha_prepass"] = Pair<int *, int>(&sp.depth_draw_mode, Shader::DEPTH_DRAW_ALPHA_PREPASS);
	a.render_mode_values["cull_front"] = Pair<int *, int>(&sp.cull_mode, Shader::CULL_FRONT);
	a.render_mode_values["cull_back"] = Pair<int *, int>(&sp.cull_mode, Shader::CULL_BACK);
	a.render_mode_values["cull_disabled"] = Pair<int *, int>(&sp.cull_mode, Shader::CULL_DISABLED);
	a.render_mode_values["async_visible"] = Pair<int *, int>(&sp.async_mode, 0);
	a.render_mode_values["async_hidden"] = Pair<int *, int>(&sp.async_mode, 1);
	a.render_mode_flags["unshaded"] = &sp.unshaded;
	a.render_mode_flags["depth_test_disable"] = &sp.no_depth_test;
	a.render_mode_flags["vertex_lighting"] = &sp.uses_vertex_lighting;
	a.render_mode_flags["world_vertex_coords"] = &sp.uses_world_coordinates;
	a.render_mode_flags["ensure_correct_normals"] = &sp.uses_ensure_correct_normals;
	a.usage_flag_pointers["ALPHA"] = &sp.uses_alpha;
	a.usage_flag_pointers["ALPHA_SCISSOR"] = &sp.uses_alpha_scissor;
	a.usage_flag_pointers["SSS_STRENGTH"] = &sp.uses_sss;
	a.usage_flag_pointers["DISCARD"] = &sp.uses_discard;
	a.usage_flag_pointers["SCREEN_TEXTURE"] = &sp.uses_screen_texture;
	a.usage_flag_pointers["DEPTH_TEXTURE"] = &sp.uses_depth_texture;
	a.usage_flag_pointers["TIME"] = &p_shader->uses_time;
	a.usage_flag_pointers["TANGENT"] = &sp.uses_tangent;
	a.usage_flag_pointers["NORMALMAP"] = &sp.uses_tangent;
	a.write_flag_pointers["MODELVIEW_MATRIX"] = &sp.writes_modelview_or_projection;
	a.write_flag_pointers["PROJECTION_MATRIX"] = &sp.writes_modelview_or_projection;
	a.write_flag_pointers["VERTEX"] = &sp.uses_vertex;
	a.uniforms = &p_shader->uniforms;

	ShaderCompilerGLES3::GeneratedCode gen;
	Error err = shader_compiler.compile(p_shader->mode, p_shader->code, &a, p_shader->path, gen);
	if (err != OK) {
		return;
	}

	p_shader->ubo_size = gen.uniform_total_size;
	p_shader->ubo_offsets = gen.uniform_offsets;
	p_shader->texture_uniforms = gen.texture_uniforms;
	p_shader->texture_hints = gen.texture_hints;
	p_shader->uses_vertex_time = gen.uses_vertex_time;
	p_shader->uses_fragment_time = gen.uses_fragment_time;

	if (gen.texture_uniforms.size() > DEKO3D_SCENE_MAX_MATERIAL_TEXTURES) {
		ERR_PRINT(vformat("deko3d: spatial shader uses %d textures (max %d).", gen.texture_uniforms.size(), DEKO3D_SCENE_MAX_MATERIAL_TEXTURES));
		return;
	}
	for (int i = 0; i < gen.texture_types.size(); i++) {
		const ShaderLanguage::DataType t = gen.texture_types[i];
		if (t != ShaderLanguage::TYPE_SAMPLER2D && t != ShaderLanguage::TYPE_ISAMPLER2D && t != ShaderLanguage::TYPE_USAMPLER2D && t != ShaderLanguage::TYPE_SAMPLEREXT) {
			// Only 2D textures exist here; a cube/3D/array sampler bound to a 2D
			// image would fault the GPU.
			ERR_PRINT_ONCE(vformat("deko3d: spatial shader '%s' samples a cubemap/3D/array texture, which isn't supported yet; drawing it with the default material.", p_shader->path));
			return;
		}
	}

	String defines;
	for (int i = 0; i < gen.defines.size(); i++) {
		defines += String(gen.defines[i].get_data());
	}
	if (sp.unshaded) {
		defines += "#define SHADELESS\n";
	}

	sp.defines = defines;
	sp.uniforms = gen.uniforms;
	sp.vertex_globals = _locate_varyings(_bind_texture_uniforms(gen.vertex_global, gen.texture_uniforms, DEKO3D_SCENE_TEX_MATERIAL_BASE), "out", DEKO3D_SCENE_VARYING_BASE);
	sp.fragment_globals = _locate_varyings(_bind_texture_uniforms(gen.fragment_global, gen.texture_uniforms, DEKO3D_SCENE_TEX_MATERIAL_BASE), "in", DEKO3D_SCENE_VARYING_BASE);
	sp.vertex_code = gen.vertex;
	sp.fragment_code = gen.fragment;
	sp.light_code = gen.light;
	p_shader->valid = true;
}

static String _variant_defines(uint32_t p_variant) {
	static const struct {
		uint32_t bit;
		const char *define;
	} names[] = {
		{ RasterizerStorageDeko3d::SCENE_VARIANT_NORMAL, "VAR_NORMAL" },
		{ RasterizerStorageDeko3d::SCENE_VARIANT_OCTAHEDRAL, "VAR_OCTAHEDRAL" },
		{ RasterizerStorageDeko3d::SCENE_VARIANT_TANGENT, "VAR_TANGENT" },
		{ RasterizerStorageDeko3d::SCENE_VARIANT_COLOR, "VAR_COLOR" },
		{ RasterizerStorageDeko3d::SCENE_VARIANT_UV, "VAR_UV" },
		{ RasterizerStorageDeko3d::SCENE_VARIANT_UV2, "VAR_UV2" },
		{ RasterizerStorageDeko3d::SCENE_VARIANT_SKELETON, "VAR_SKELETON" },
		{ RasterizerStorageDeko3d::SCENE_VARIANT_INSTANCING, "VAR_INSTANCING" },
		{ RasterizerStorageDeko3d::SCENE_VARIANT_INSTANCE_2D, "VAR_INSTANCE_2D" },
		{ RasterizerStorageDeko3d::SCENE_VARIANT_INSTANCE_COLOR, "VAR_INSTANCE_COLOR" },
		{ RasterizerStorageDeko3d::SCENE_VARIANT_INSTANCE_CUSTOM, "VAR_INSTANCE_CUSTOM" },
		{ RasterizerStorageDeko3d::SCENE_VARIANT_DEPTH_ONLY, "VAR_DEPTH_ONLY" },
		{ RasterizerStorageDeko3d::SCENE_VARIANT_LIGHTMAP, "VAR_LIGHTMAP" },
	};
	String s;
	for (uint32_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		if (p_variant & names[i].bit) {
			s += String("#define ") + names[i].define + "\n";
		}
	}
	return s;
}

RasterizerStorageDeko3d::Shader::Program *RasterizerStorageDeko3d::shader_get_spatial_program(Shader *p_shader, uint32_t p_variant) {
	if (p_shader->dirty) {
		_update_shader(p_shader);
	}
	if (!p_shader->valid || p_shader->mode != VS::SHADER_SPATIAL) {
		return nullptr;
	}
	Map<uint32_t, Shader::Program>::Element *E = p_shader->programs.find(p_variant);
	if (!E) {
		E = p_shader->programs.insert(p_variant, Shader::Program());
	}
	Shader::Program &prog = E->get();
	if (prog.state == Shader::PROGRAM_PENDING) {
		const Shader::Spatial &sp = p_shader->spatial;
		String defines = _variant_defines(p_variant) + sp.defines;
		if (p_shader->ubo_size) {
			defines += "#define USE_MATERIAL\n";
		}
		const String common = String(DEKO3D_SCENE_COMMON).replace("@MATERIAL_UNIFORMS@", sp.uniforms);

		String vs = String(DEKO3D_SCENE_VERTEX);
		vs = vs.replace("@DEFINES@", defines).replace("@COMMON@", common).replace("@GLOBALS@", sp.vertex_globals).replace("@CODE@", sp.vertex_code);
		String fs = String(DEKO3D_SCENE_FRAGMENT);
		fs = fs.replace("@DEFINES@", defines).replace("@COMMON@", common).replace("@GLOBALS@", sp.fragment_globals).replace("@LIGHT_CODE@", sp.light_code).replace("@CODE@", sp.fragment_code);

		String log;
		bool ok = ctx->compile_shader(DkStage_Vertex, vs, prog.vertex, prog.vertex_code, &log);
		if (ok) {
			ok = ctx->compile_shader(DkStage_Fragment, fs, prog.fragment, prog.fragment_code, &log);
			if (!ok) {
				ctx->free_deferred(prog.vertex_code);
			}
		}
		prog.state = ok ? Shader::PROGRAM_OK : Shader::PROGRAM_FAILED;
		if (!ok) {
			ERR_PRINT(vformat("deko3d: spatial shader '%s' (variant 0x%x) failed to compile; using the default material.\n--- vertex ---\n%s", p_shader->path, (int)p_variant, vs));
			ERR_PRINT(vformat("--- fragment ---\n%s", fs));
		}
	}
	return prog.state == Shader::PROGRAM_OK ? &prog : nullptr;
}

RasterizerStorageDeko3d::Shader *RasterizerStorageDeko3d::material_get_spatial_shader(RID p_material, Material **r_material) {
	Material *material = material_owner_dk.getornull(p_material);
	if (!material) {
		return nullptr;
	}
	Shader *shader = shader_owner_dk.getornull(material->shader);
	if (!shader || shader->mode != VS::SHADER_SPATIAL) {
		return nullptr;
	}
	if (shader->dirty) {
		_update_shader(shader);
	}
	if (!shader->valid) {
		return nullptr;
	}
	if (material->dirty || material->built_shader_version != shader->version) {
		_update_material(material);
	}
	if (r_material) {
		*r_material = material;
	}
	return shader;
}

RID RasterizerStorageDeko3d::shader_create() {
	Shader *shader = memnew(Shader);
	return shader_owner_dk.make_rid(shader);
}

void RasterizerStorageDeko3d::shader_set_code(RID p_shader, const String &p_code) {
	Shader *shader = shader_owner_dk.getornull(p_shader);
	ERR_FAIL_COND(!shader);
	shader->code = p_code;
	const String mode_string = ShaderLanguage::get_shader_type(p_code);
	if (mode_string == "canvas_item") {
		shader->mode = VS::SHADER_CANVAS_ITEM;
	} else if (mode_string == "particles") {
		shader->mode = VS::SHADER_PARTICLES;
	} else {
		shader->mode = VS::SHADER_SPATIAL;
	}
	shader->dirty = true;
	_update_shader(shader); // Cheap (no GPU compile); keeps the uniform list current.
}

String RasterizerStorageDeko3d::shader_get_code(RID p_shader) const {
	const Shader *shader = shader_owner_dk.getornull(p_shader);
	ERR_FAIL_COND_V(!shader, String());
	return shader->code;
}

void RasterizerStorageDeko3d::shader_set_default_texture_param(RID p_shader, const StringName &p_name, RID p_texture) {
	Shader *shader = shader_owner_dk.getornull(p_shader);
	ERR_FAIL_COND(!shader);
	if (p_texture.is_valid()) {
		shader->default_textures[p_name] = p_texture;
	} else {
		shader->default_textures.erase(p_name);
	}
	shader->version++; // Materials re-resolve their textures.
}

RID RasterizerStorageDeko3d::shader_get_default_texture_param(RID p_shader, const StringName &p_name) const {
	const Shader *shader = shader_owner_dk.getornull(p_shader);
	ERR_FAIL_COND_V(!shader, RID());
	const Map<StringName, RID>::Element *E = shader->default_textures.find(p_name);
	return E ? E->get() : RID();
}

/* ---------------------------------------------------------------------- */
/* Materials                                                              */
/* ---------------------------------------------------------------------- */

RID RasterizerStorageDeko3d::texture_for_hint(ShaderLanguage::ShaderNode::Uniform::Hint p_hint) const {
	switch (p_hint) {
		case ShaderLanguage::ShaderNode::Uniform::HINT_BLACK:
		case ShaderLanguage::ShaderNode::Uniform::HINT_BLACK_ALBEDO:
		case ShaderLanguage::ShaderNode::Uniform::HINT_TRANSPARENT:
			return black_texture;
		case ShaderLanguage::ShaderNode::Uniform::HINT_NORMAL:
		case ShaderLanguage::ShaderNode::Uniform::HINT_ANISO:
			return normal_texture;
		default:
			return white_texture;
	}
}

void RasterizerStorageDeko3d::_update_material(Material *p_material) {
	Shader *shader = shader_owner_dk.getornull(p_material->shader);
	p_material->dirty = false;
	if (!shader || !shader->valid) {
		p_material->ubo.clear();
		p_material->textures.clear();
		return;
	}
	p_material->built_shader_version = shader->version;

	p_material->ubo.resize(shader->ubo_size);
	if (shader->ubo_size) {
		uint8_t *ubo = p_material->ubo.ptrw();
		memset(ubo, 0, shader->ubo_size);
		for (Map<StringName, ShaderLanguage::ShaderNode::Uniform>::Element *E = shader->uniforms.front(); E; E = E->next()) {
			if (E->get().order < 0 || E->get().order >= shader->ubo_offsets.size()) {
				continue; // Texture.
			}
			uint8_t *data = &ubo[shader->ubo_offsets[E->get().order]];
			Map<StringName, Variant>::Element *V = p_material->params.find(E->key());
			if (V) {
				_fill_std140_variant_ubo_value(E->get().type, V->get(), data, shader->mode == VS::SHADER_SPATIAL);
			} else if (E->get().default_value.size()) {
				_fill_std140_ubo_value(E->get().type, E->get().default_value, data);
			} else if (E->get().type == ShaderLanguage::TYPE_VEC4 && E->get().hint == ShaderLanguage::ShaderNode::Uniform::HINT_COLOR) {
				_fill_std140_variant_ubo_value(E->get().type, Color(0, 0, 0, 1), data, false);
			} else {
				_fill_std140_ubo_empty(E->get().type, data);
			}
		}
	}

	p_material->textures.resize(shader->texture_uniforms.size());
	for (Map<StringName, ShaderLanguage::ShaderNode::Uniform>::Element *E = shader->uniforms.front(); E; E = E->next()) {
		const int order = E->get().texture_order;
		if (order < 0 || order >= p_material->textures.size()) {
			continue;
		}
		RID texture;
		Map<StringName, Variant>::Element *V = p_material->params.find(E->key());
		if (V) {
			texture = V->get();
		}
		if (!texture.is_valid()) {
			Map<StringName, RID>::Element *W = shader->default_textures.find(E->key());
			if (W) {
				texture = W->get();
			}
		}
		if (!texture.is_valid()) {
			texture = texture_for_hint(E->get().hint);
		}
		p_material->textures.write[order] = texture;
	}
}

RasterizerStorageDeko3d::Shader *RasterizerStorageDeko3d::material_get_canvas_shader(RID p_material, Material **r_material) {
	Material *material = material_owner_dk.getornull(p_material);
	if (!material) {
		return nullptr;
	}
	Shader *shader = shader_owner_dk.getornull(material->shader);
	if (!shader || shader->mode != VS::SHADER_CANVAS_ITEM) {
		return nullptr;
	}
	if (!shader_ensure_program(shader)) {
		return nullptr;
	}
	if (material->dirty || material->built_shader_version != shader->version) {
		_update_material(material);
	}
	if (r_material) {
		*r_material = material;
	}
	return shader;
}

RID RasterizerStorageDeko3d::material_create() {
	Material *material = memnew(Material);
	return material_owner_dk.make_rid(material);
}

void RasterizerStorageDeko3d::material_set_render_priority(RID p_material, int priority) {
	Material *material = material_owner_dk.getornull(p_material);
	ERR_FAIL_COND(!material);
	material->render_priority = priority;
}

void RasterizerStorageDeko3d::material_set_shader(RID p_shader_material, RID p_shader) {
	Material *material = material_owner_dk.getornull(p_shader_material);
	ERR_FAIL_COND(!material);
	material->shader = p_shader;
	material->dirty = true;
}

RID RasterizerStorageDeko3d::material_get_shader(RID p_shader_material) const {
	const Material *material = material_owner_dk.getornull(p_shader_material);
	ERR_FAIL_COND_V(!material, RID());
	return material->shader;
}

void RasterizerStorageDeko3d::material_set_param(RID p_material, const StringName &p_param, const Variant &p_value) {
	Material *material = material_owner_dk.getornull(p_material);
	ERR_FAIL_COND(!material);
	if (p_value.get_type() == Variant::NIL) {
		material->params.erase(p_param);
	} else {
		material->params[p_param] = p_value;
	}
	material->dirty = true;
}

Variant RasterizerStorageDeko3d::material_get_param(RID p_material, const StringName &p_param) const {
	const Material *material = material_owner_dk.getornull(p_material);
	ERR_FAIL_COND_V(!material, Variant());
	if (material->params.has(p_param)) {
		return material->params[p_param];
	}
	return material_get_param_default(p_material, p_param);
}

Variant RasterizerStorageDeko3d::material_get_param_default(RID p_material, const StringName &p_param) const {
	const Material *material = material_owner_dk.getornull(p_material);
	ERR_FAIL_COND_V(!material, Variant());
	const Shader *shader = shader_owner_dk.getornull(material->shader);
	if (shader && shader->uniforms.has(p_param)) {
		ShaderLanguage::ShaderNode::Uniform uniform = shader->uniforms[p_param];
		return ShaderLanguage::constant_value_to_variant(uniform.default_value, uniform.type, uniform.hint);
	}
	return Variant();
}

void RasterizerStorageDeko3d::material_set_line_width(RID p_material, float p_width) {
	Material *material = material_owner_dk.getornull(p_material);
	ERR_FAIL_COND(!material);
	material->line_width = p_width;
}

void RasterizerStorageDeko3d::material_set_next_pass(RID p_material, RID p_next_material) {
	Material *material = material_owner_dk.getornull(p_material);
	ERR_FAIL_COND(!material);
	material->next_pass = p_next_material;
}

/* ---------------------------------------------------------------------- */
/* Param list (copied from RasterizerStorageGLES3)                        */
/* ---------------------------------------------------------------------- */

void RasterizerStorageDeko3d::shader_get_param_list(RID p_shader, List<PropertyInfo> *p_param_list) const {
	Shader *shader = shader_owner_dk.getornull(p_shader);
	ERR_FAIL_COND(!shader);

	if (shader->dirty) {
		const_cast<RasterizerStorageDeko3d *>(this)->_update_shader(shader);
	}

	Map<int, StringName> order;

	for (Map<StringName, ShaderLanguage::ShaderNode::Uniform>::Element *E = shader->uniforms.front(); E; E = E->next()) {
		if (E->get().texture_order >= 0) {
			order[E->get().texture_order + 100000] = E->key();
		} else {
			order[E->get().order] = E->key();
		}
	}

	for (Map<int, StringName>::Element *E = order.front(); E; E = E->next()) {
		PropertyInfo pi;
		ShaderLanguage::ShaderNode::Uniform &u = shader->uniforms[E->get()];
		pi.name = E->get();
		switch (u.type) {
			case ShaderLanguage::TYPE_STRUCT:
				pi.type = Variant::ARRAY;
				break;
			case ShaderLanguage::TYPE_VOID:
				pi.type = Variant::NIL;
				break;
			case ShaderLanguage::TYPE_BOOL:
				pi.type = Variant::BOOL;
				break;
			case ShaderLanguage::TYPE_BVEC2:
				pi.type = Variant::INT;
				pi.hint = PROPERTY_HINT_FLAGS;
				pi.hint_string = "x,y";
				break;
			case ShaderLanguage::TYPE_BVEC3:
				pi.type = Variant::INT;
				pi.hint = PROPERTY_HINT_FLAGS;
				pi.hint_string = "x,y,z";
				break;
			case ShaderLanguage::TYPE_BVEC4:
				pi.type = Variant::INT;
				pi.hint = PROPERTY_HINT_FLAGS;
				pi.hint_string = "x,y,z,w";
				break;
			case ShaderLanguage::TYPE_UINT:
			case ShaderLanguage::TYPE_INT: {
				pi.type = Variant::INT;
				if (u.hint == ShaderLanguage::ShaderNode::Uniform::HINT_RANGE) {
					pi.hint = PROPERTY_HINT_RANGE;
					pi.hint_string = rtos(u.hint_range[0]) + "," + rtos(u.hint_range[1]) + "," + rtos(u.hint_range[2]);
				}

			} break;
			case ShaderLanguage::TYPE_IVEC2:
			case ShaderLanguage::TYPE_IVEC3:
			case ShaderLanguage::TYPE_IVEC4:
			case ShaderLanguage::TYPE_UVEC2:
			case ShaderLanguage::TYPE_UVEC3:
			case ShaderLanguage::TYPE_UVEC4: {
				pi.type = Variant::POOL_INT_ARRAY;
			} break;
			case ShaderLanguage::TYPE_FLOAT: {
				pi.type = Variant::REAL;
				if (u.hint == ShaderLanguage::ShaderNode::Uniform::HINT_RANGE) {
					pi.hint = PROPERTY_HINT_RANGE;
					pi.hint_string = rtos(u.hint_range[0]) + "," + rtos(u.hint_range[1]) + "," + rtos(u.hint_range[2]);
				}

			} break;
			case ShaderLanguage::TYPE_VEC2:
				pi.type = Variant::VECTOR2;
				break;
			case ShaderLanguage::TYPE_VEC3:
				pi.type = Variant::VECTOR3;
				break;
			case ShaderLanguage::TYPE_VEC4: {
				if (u.hint == ShaderLanguage::ShaderNode::Uniform::HINT_COLOR) {
					pi.type = Variant::COLOR;
				} else {
					pi.type = Variant::PLANE;
				}
			} break;
			case ShaderLanguage::TYPE_MAT2:
				pi.type = Variant::TRANSFORM2D;
				break;
			case ShaderLanguage::TYPE_MAT3:
				pi.type = Variant::BASIS;
				break;
			case ShaderLanguage::TYPE_MAT4:
				pi.type = Variant::TRANSFORM;
				break;
			case ShaderLanguage::TYPE_SAMPLER2D:
			case ShaderLanguage::TYPE_SAMPLEREXT:
			case ShaderLanguage::TYPE_ISAMPLER2D:
			case ShaderLanguage::TYPE_USAMPLER2D: {
				pi.type = Variant::OBJECT;
				pi.hint = PROPERTY_HINT_RESOURCE_TYPE;
				pi.hint_string = "Texture";
			} break;
			case ShaderLanguage::TYPE_SAMPLER2DARRAY:
			case ShaderLanguage::TYPE_ISAMPLER2DARRAY:
			case ShaderLanguage::TYPE_USAMPLER2DARRAY: {
				pi.type = Variant::OBJECT;
				pi.hint = PROPERTY_HINT_RESOURCE_TYPE;
				pi.hint_string = "TextureArray";
			} break;
			case ShaderLanguage::TYPE_SAMPLER3D:
			case ShaderLanguage::TYPE_ISAMPLER3D:
			case ShaderLanguage::TYPE_USAMPLER3D: {
				pi.type = Variant::OBJECT;
				pi.hint = PROPERTY_HINT_RESOURCE_TYPE;
				pi.hint_string = "Texture3D";
			} break;
			case ShaderLanguage::TYPE_SAMPLERCUBE: {
				pi.type = Variant::OBJECT;
				pi.hint = PROPERTY_HINT_RESOURCE_TYPE;
				pi.hint_string = "CubeMap";
			} break;
			default: {
			}
		};

		p_param_list->push_back(pi);
	}
}

#endif // DEKO3D_ENABLED
