/**************************************************************************/
/*  rendering_shader_container_deko3d_baker.cpp                           */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

// Host-only shader bake path for deko3d. Compiled only when DEKO3D_SHADER_BAKER
// is defined (the desktop bake tool / linux editor build), never in the on-device
// Switch template. Turns Godot's SPIR-V into a DKSH module by transpiling to GLSL
// with SPIRV-Cross and invoking devkitPro's `uam` compiler.
//
// NOT YET VALIDATED against a real uam toolchain. The two things most likely to
// need iteration on the host are marked TODO(uam): (1) the exact uam CLI, and
// (2) the GLSL binding model uam/deko3d expects vs. what SPIRV-Cross emits.

#if defined(DEKO3D_SHADER_BAKER) || defined(DEKO3D_RUNTIME_SHADER_COMPILE)

#include "rendering_shader_container_deko3d.h"

#ifdef DEKO3D_RUNTIME_SHADER_COMPILE
#include "deko3d_uam.h"
#endif

#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/os/os.h"
#include "core/os/time.h"
#include "core/string/char_utils.h"
#include "core/templates/hash_map.h"
#include "core/templates/hash_set.h"
#include "core/templates/local_vector.h"
#include "core/templates/safe_refcount.h"

#include "spirv_glsl.hpp"
#include "spirv_parser.hpp"

// Maps a Godot shader stage to uam's `-s` stage token.
static const char *_uam_stage_arg(RenderingDeviceCommons::ShaderStage p_stage) {
	switch (p_stage) {
		case RenderingDeviceCommons::SHADER_STAGE_VERTEX:
			return "vert";
		case RenderingDeviceCommons::SHADER_STAGE_FRAGMENT:
			return "frag";
		case RenderingDeviceCommons::SHADER_STAGE_TESSELATION_CONTROL:
			return "tess_ctrl";
		case RenderingDeviceCommons::SHADER_STAGE_TESSELATION_EVALUATION:
			return "tess_eval";
		case RenderingDeviceCommons::SHADER_STAGE_COMPUTE:
			return "comp";
		default:
			return "vert";
	}
}

// Reserved GL UBO binding index used for push-constant data. Real UBOs take the
// low indices (the flat map below skips this one), so a high one avoids
// collisions. MUST match the runtime driver's PUSH_CONSTANT_UBO_BINDING.
static const uint32_t DEKO3D_PUSH_CONSTANT_UBO_BINDING = 4;

// Reserved GL SSBO binding for push-constant data delivered as a storage buffer.
// Used for std430 push-constant blocks (mixed types / arrays like float[7]) that
// SPIRV-Cross cannot re-express as a std140 UBO. The flat SSBO map skips it so
// real storage buffers never collide. MUST match the runtime's
// PUSH_CONSTANT_SSBO_BINDING. The runtime binds the push data to BOTH the UBO and
// SSBO reserved slots every draw, so no per-shader UBO-vs-SSBO flag is needed.
static const uint32_t DEKO3D_PUSH_CONSTANT_SSBO_BINDING = 15;

// Reserved GL UBO binding holding a pipeline's specialization-constant values.
// uam has no specialization constants, so _spec_constants_to_ubo rewrites each one
// into a read from this block (layout std140 { uvec4 mask; uvec4 v[32]; }): bit N of
// mask says constant_id N was set by the pipeline, v[N/4][N%4] holds its raw 32-bit
// value; unset constants fall back to the shader's default. One baked shader thus
// serves every specialization variant. MUST match the runtime's
// SPEC_CONSTANT_UBO_BINDING (the flat UBO map skips it).
static const uint32_t DEKO3D_SPEC_CONSTANT_UBO_BINDING = 14;

// Per-stage sampled-texture table, appended to each stage's DKSH blob as a trailer:
//   [entries: 6 x u32 each][u32 entry_count][u32 DEKO3D_TEX_TABLE_MAGIC]
// entry = { gl_binding, count, image_set, image_binding, sampler_set, sampler_binding }.
// sampler_set may be one of the special values below. MUST match the runtime parser.
static const uint32_t DEKO3D_TEX_TABLE_MAGIC = 0x42544B44; // "DKTB" (v1: no vertex-ID location)
static const uint32_t DEKO3D_TEX_TABLE_MAGIC_V2 = 0x32544B44; // "DKT2": adds the vertex-ID input location
static const uint32_t DEKO3D_TEX_SAMPLER_SAME_UNIFORM = 0xFFFFFFFE; // SAMPLER_WITH_TEXTURE: sampler is in the image's uniform.
static const uint32_t DEKO3D_TEX_SAMPLER_DEFAULT = 0xFFFFFFFF; // No sampler (texelFetch / input attachment): default sampler.
static const int DEKO3D_SPEC_CONSTANT_MAX = 128;
// Specializable-GLSL trailer after the texture table (see _bake_code_from_spirv).
// MUST match the runtime's SPEC_GLSL_MAGIC.
static const uint32_t DEKO3D_SPEC_GLSL_MAGIC = 0x4C474B44; // "DKGL"

static bool _deko3d_is_ident_char(char32_t c) {
	return is_ascii_alphanumeric_char(c) || c == '_';
}

static bool _deko3d_contains_word(const String &p_text, const String &p_word) {
	int from = 0;
	while (true) {
		const int p = p_text.find(p_word, from);
		if (p < 0) {
			return false;
		}
		const int e = p + p_word.length();
		const bool left_ok = p == 0 || !_deko3d_is_ident_char(p_text[p - 1]);
		const bool right_ok = e >= p_text.length() || !_deko3d_is_ident_char(p_text[e]);
		if (left_ok && right_ok) {
			return true;
		}
		from = p + 1;
	}
}

// SPIRV-Cross (non-Vulkan GLSL) emits each scalar spec constant as
//   #ifndef SPIRV_CROSS_CONSTANT_ID_N / #define SPIRV_CROSS_CONSTANT_ID_N <default> / #endif
//   const <type> <name> = SPIRV_CROSS_CONSTANT_ID_N;
// and spec-constant ops as global `const <type> <name> = <expr>;`. Rewrite them into
// macros reading the reserved spec-constant UBO (see DEKO3D_SPEC_CONSTANT_UBO_BINDING).
// ---- uam texture-fetch register-clobber workaround ----
// uam (Mesa nouveau codegen) can mis-allocate registers around texture fetches whose
// result is only partially used: a later fetch overwrites a register still holding a
// live value (seen as one colour channel of a material's albedo dropping to 0, varying
// with register allocation). Wrapping every vec4-returning fetch so all 4 components
// are consumed, and consuming that sink at the end of main() under a runtime-false
// condition, keeps the compiler from emitting the partial/compact form.
static bool _deko3d_is_float4_sampler(const String &p_type) {
	return p_type == "sampler1D" || p_type == "sampler2D" || p_type == "sampler3D" || p_type == "samplerCube" ||
			p_type == "sampler1DArray" || p_type == "sampler2DArray" || p_type == "samplerCubeArray" || p_type == "sampler2DMS" ||
			p_type == "sampler2DMSArray";
}

static String _wrap_texture_fetches(const String &p_glsl, RenderingDeviceCommons::ShaderStage p_stage) {
	// Only stages with an output we can sink into.
	String sink_target;
	if (p_stage == RenderingDeviceCommons::SHADER_STAGE_VERTEX) {
		sink_target = "gl_Position.x";
	} else if (p_stage == RenderingDeviceCommons::SHADER_STAGE_FRAGMENT) {
		// First "layout(location = 0) out vec4 NAME;".
		const String marker = "layout(location = 0) out vec4 ";
		const int p = p_glsl.find(marker);
		if (p < 0) {
			return p_glsl;
		}
		const int e = p_glsl.find(";", p);
		sink_target = p_glsl.substr(p + marker.length(), e - (p + marker.length())).strip_edges() + ".x";
	} else {
		return p_glsl;
	}

	// Sampler name -> GLSL type, from "uniform TYPE NAME;" / "uniform TYPE NAME[N];".
	HashMap<String, String> sampler_types;
	{
		const Vector<String> lines = p_glsl.split("\n");
		for (const String &l : lines) {
			const int u = l.find("uniform sampler");
			if (u < 0 || !l.strip_edges().ends_with(";")) {
				continue;
			}
			const Vector<String> parts = l.substr(u + 8).strip_edges().trim_suffix(";").split(" ", false);
			if (parts.size() >= 2) {
				String name = parts[1];
				const int br = name.find("[");
				if (br >= 0) {
					name = name.substr(0, br);
				}
				sampler_types[name] = parts[0];
			}
		}
	}

	static const char *funcs[] = { "texture", "textureLod", "textureGrad", "textureOffset", "textureLodOffset", "textureGradOffset",
		"texelFetch", "texelFetchOffset", "textureProj", "textureProjLod", "textureGather", "textureGatherOffset", nullptr };

	String out;
	const int n = p_glsl.length();
	int i = 0;
	int copied = 0;
	int wrapped = 0;
	while (i < n) {
		// Identifier start at a word boundary?
		if (_deko3d_is_ident_char(p_glsl[i]) && (i == 0 || !_deko3d_is_ident_char(p_glsl[i - 1]))) {
			int j = i;
			while (j < n && _deko3d_is_ident_char(p_glsl[j])) {
				j++;
			}
			const String ident = p_glsl.substr(i, j - i);
			bool is_fetch = false;
			for (int f = 0; funcs[f]; f++) {
				if (ident == funcs[f]) {
					is_fetch = true;
					break;
				}
			}
			if (is_fetch && j < n && p_glsl[j] == '(') {
				// Matching ')' and first argument.
				int depth = 0;
				int k = j;
				int first_comma = -1;
				for (; k < n; k++) {
					const char32_t c = p_glsl[k];
					if (c == '(') {
						depth++;
					} else if (c == ')') {
						depth--;
						if (depth == 0) {
							break;
						}
					} else if (c == ',' && depth == 1 && first_comma < 0) {
						first_comma = k;
					}
				}
				if (k < n && first_comma > 0) {
					String arg0 = p_glsl.substr(j + 1, first_comma - (j + 1)).strip_edges();
					int a = 0;
					while (a < arg0.length() && _deko3d_is_ident_char(arg0[a])) {
						a++;
					}
					const String sname = arg0.substr(0, a);
					const String *stype = sampler_types.getptr(sname);
					if (stype && _deko3d_is_float4_sampler(*stype)) {
						out += p_glsl.substr(copied, i - copied);
						out += "_dk_tex4(" + p_glsl.substr(i, k + 1 - i) + ")";
						copied = k + 1;
						i = k + 1;
						wrapped++;
						continue;
					}
				}
			}
			i = j;
			continue;
		}
		i++;
	}
	if (wrapped == 0) {
		return p_glsl;
	}
	out += p_glsl.substr(copied);

	// Helpers go before the first declaration (after #version / #extension lines).
	Vector<String> lines = out.split("\n");
	int insert_at = lines.size();
	for (int l = 0; l < lines.size(); l++) {
		const String t = lines[l].strip_edges();
		if (!t.is_empty() && !t.begins_with("#")) {
			insert_at = l;
			break;
		}
	}
	String helpers;
	if (!out.contains("DekoSpecConstants")) {
		helpers += vformat("layout(std140, binding = %d) uniform DekoSpecConstants { uvec4 mask; uvec4 v[32]; } _deko_spec;\n", (int)DEKO3D_SPEC_CONSTANT_UBO_BINDING);
	}
	helpers += "vec4 _dk_sink = vec4(0.0);\nvec4 _dk_tex4(vec4 v) { _dk_sink += v; return v; }";
	lines.insert(insert_at, helpers);
	out = String("\n").join(lines);

	// Consume the sink at the end of main() (SPIRV-Cross emits main last).
	const int last_brace = out.rfind("}");
	if (last_brace < 0) {
		return p_glsl;
	}
	const String consume = vformat("    if (_deko_spec.v[31][3] == 1u) { %s += _dk_sink.x + _dk_sink.y + _dk_sink.z + _dk_sink.w; }\n", sink_target);
	out = out.substr(0, last_brace) + consume + out.substr(last_brace);
	return out;
}

static String _spec_constants_to_ubo(const String &p_glsl) {
	Vector<String> lines = p_glsl.split("\n");
	HashMap<int, String> defaults;
	Vector<String> dyn_names;
	int insert_at = -1;
	bool changed = false;
	const String def_prefix = "#define SPIRV_CROSS_CONSTANT_ID_";
	const String macro_prefix = "SPIRV_CROSS_CONSTANT_ID_";
	for (int i = 0; i < lines.size(); i++) {
		const String t = lines[i].strip_edges(false, true);
		if (insert_at < 0 && t.begins_with("#ifndef SPIRV_CROSS_CONSTANT_ID_")) {
			insert_at = i;
		}
		if (t.begins_with(def_prefix)) {
			const String rest = t.substr(def_prefix.length());
			const int sp = rest.find(" ");
			if (sp > 0) {
				defaults[rest.substr(0, sp).to_int()] = rest.substr(sp + 1).strip_edges();
			}
			continue;
		}
		if (!t.begins_with("const ") || !t.ends_with(";")) {
			continue; // Only global (unindented) const declarations.
		}
		const int eq = t.find(" = ");
		if (eq < 0) {
			continue;
		}
		const Vector<String> lhs = t.substr(6, eq - 6).split(" ");
		if (lhs.size() != 2 || lhs[1].contains("[")) {
			continue; // Arrays etc. are left alone.
		}
		const String type = lhs[0];
		const String name = lhs[1];
		const String expr = t.substr(eq + 3, t.length() - (eq + 3) - 1);

		if (expr.begins_with(macro_prefix) && expr.substr(macro_prefix.length()).is_valid_int()) {
			const int id = expr.substr(macro_prefix.length()).to_int();
			if (id < 0 || id >= DEKO3D_SPEC_CONSTANT_MAX || !defaults.has(id)) {
				continue;
			}
			const String a = vformat("_deko_spec.v[%d][%d]", id / 4, id % 4);
			String conv;
			if (type == "bool") {
				conv = "(" + a + " != 0u)";
			} else if (type == "uint") {
				conv = a;
			} else if (type == "int") {
				conv = "int(" + a + ")";
			} else if (type == "float") {
				conv = "uintBitsToFloat(" + a + ")";
			} else {
				continue;
			}
			lines.write[i] = vformat("#define %s ((((_deko_spec.mask[%d] >> %du) & 1u) != 0u) ? %s : (%s))", name, id / 32, id % 32, conv, defaults[id]);
			dyn_names.push_back(name);
			changed = true;
			continue;
		}
		// Spec-constant op depending on an already-converted constant: no longer a
		// compile-time constant, so it must become a macro too.
		for (const String &n : dyn_names) {
			if (_deko3d_contains_word(expr, n)) {
				lines.write[i] = vformat("#define %s (%s)", name, expr);
				dyn_names.push_back(name);
				break;
			}
		}
	}
	if (!changed) {
		return p_glsl;
	}
	if (insert_at < 0) {
		insert_at = 1;
	}
	lines.insert(insert_at, vformat("layout(std140, binding = %d) uniform DekoSpecConstants { uvec4 mask; uvec4 v[32]; } _deko_spec;", (int)DEKO3D_SPEC_CONSTANT_UBO_BINDING));
	return String("\n").join(lines);
}

// Rewrites the push-constant block's storage class from PushConstant to
// StorageBuffer in a mutable SPIR-V copy, so SPIRV-Cross emits it as a std430
// `buffer {}` block (which, unlike a std140 UBO, can express mixed-type / arrayed
// std430 layouts). Storage-class operands only appear in OpTypePointer (op 32,
// word2) and OpVariable (op 59, word3); flip every PushConstant (9) to
// StorageBuffer (12). The block already carries a Block decoration (required for
// StorageBuffer in SPIR-V >= 1.3). Returns true if anything was rewritten.
static bool _push_constant_to_ssbo(uint32_t *p_words, uint32_t p_word_count) {
	if (p_word_count < 5) {
		return false;
	}
	const uint32_t kPushConstant = 9;
	const uint32_t kStorageBuffer = 12;
	bool rewrote = false;
	uint32_t i = 5; // Skip the module header.
	while (i < p_word_count) {
		const uint32_t word0 = p_words[i];
		const uint32_t count = word0 >> 16;
		const uint16_t op = (uint16_t)(word0 & 0xFFFFu);
		if (count == 0 || i + count > p_word_count) {
			break;
		}
		if (op == 32 && count >= 3 && p_words[i + 2] == kPushConstant) { // OpTypePointer
			p_words[i + 2] = kStorageBuffer;
			rewrote = true;
		} else if (op == 59 && count >= 4 && p_words[i + 3] == kPushConstant) { // OpVariable
			p_words[i + 3] = kStorageBuffer;
			rewrote = true;
		}
		i += count;
	}
	return rewrote;
}

// Reserved vertex-attribute location for the synthesized vertex-ID input (see
// _vertex_index_to_attribute). MUST match the runtime's VERTEX_ID_LOCATION.
// TEMP DIAGNOSTIC: set to 0 (was 12) to test whether uam preserves the sparse
// location-12 mapping. A single input at location 0 maps to hardware attribute
// slot 0 regardless of any uam location compaction, and lets the bufferless blit
// bind exactly one attribute (no disabled-gap validation risk). This clobbers
// mesh attrib[0]=position for real-geometry pipelines, but those don't render
// yet (missing materials), so it's an acceptable isolation test.
// Highest vertex input location uam accepts (its GLSL front end limits locations to
// 0..15). The vertex-ID input is placed at the highest location free in each shader.
static const int DEKO3D_VERTEX_ID_MAX_LOCATION = 15;

// deko3d/uam does not wire the gl_VertexID / gl_VertexIndex builtin to the
// hardware vertex ID, so bufferless vertex-pulling draws (full-screen blits, 2D
// canvas) get a vertex ID stuck at 0 and collapse. Work around it by rewriting
// the SPIR-V's BuiltIn VertexIndex/VertexId input variable into a regular
// Location input; the runtime driver feeds it from a [0,1,2,...] vertex buffer,
// so the shader reads the correct per-vertex (or per-index) value. Operates on a
// mutable copy of the SPIR-V words. Returns true if a builtin was rewritten.
// Rewrites the gl_VertexIndex/VertexId builtin into a vertex input at a location the
// shader doesn't otherwise use (uam only accepts locations 0..15, and Godot's scene
// shader uses 0..13 while the 2D canvas uses up to 15, so no single fixed location
// works). Returns the chosen location in r_location (UINT32_MAX if no rewrite); it is
// recorded in the DKSH trailer so the runtime binds the [0,1,2,...] ID buffer there.
static bool _vertex_index_to_attribute(uint32_t *p_words, uint32_t p_word_count, uint32_t &r_location) {
	r_location = UINT32_MAX;
	if (p_word_count < 5) {
		return false;
	}
	// Pass 1: input variables and the locations already in use.
	HashSet<uint32_t> input_vars;
	HashMap<uint32_t, uint32_t> location_of;
	for (uint32_t i = 5; i < p_word_count;) {
		const uint32_t count = p_words[i] >> 16;
		const uint16_t op = (uint16_t)(p_words[i] & 0xFFFFu);
		if (count == 0 || i + count > p_word_count) {
			break;
		}
		if (op == 59 && count >= 4 && p_words[i + 3] == 1) { // OpVariable ... Input
			input_vars.insert(p_words[i + 2]);
		} else if (op == 71 && count >= 4 && p_words[i + 2] == 30) { // OpDecorate ... Location
			location_of[p_words[i + 1]] = p_words[i + 3];
		}
		i += count;
	}
	uint32_t used = 0;
	for (const KeyValue<uint32_t, uint32_t> &kv : location_of) {
		if (input_vars.has(kv.key) && kv.value < 32) {
			used |= 1u << kv.value;
		}
	}
	uint32_t chosen = UINT32_MAX;
	for (int l = DEKO3D_VERTEX_ID_MAX_LOCATION; l >= 0; l--) {
		if (!(used & (1u << l))) {
			chosen = (uint32_t)l;
			break;
		}
	}
	// Pass 2: rewrite the builtin decoration.
	bool rewrote = false;
	for (uint32_t i = 5; i < p_word_count;) {
		const uint32_t count = p_words[i] >> 16;
		const uint16_t op = (uint16_t)(p_words[i] & 0xFFFFu);
		if (count == 0 || i + count > p_word_count) {
			break;
		}
		// OpDecorate (71): [target, decoration, operand]. Decoration 11 = BuiltIn,
		// operand 42 = VertexIndex, 5 = VertexId. Rewrite to 30 = Location.
		if (op == 71 && count >= 4 && p_words[i + 2] == 11 && chosen != UINT32_MAX) {
			const uint32_t builtin = p_words[i + 3];
			if (builtin == 42 || builtin == 5) {
				p_words[i + 2] = 30; // Location
				p_words[i + 3] = chosen;
				rewrote = true;
			}
		}
		i += count;
	}
	if (rewrote) {
		r_location = chosen;
	}
	return rewrote;
}

// ---- Shared flat-binding scheme (MUST match the runtime driver) ----
// uam uses GL-style per-resource-type binding spaces, but Godot's uniforms are
// addressed by (set, binding) which collide across sets. Both the bake and the
// runtime collapse (set, binding) into a compact per-type index by walking the
// reflection's sets in order and counting per type. Because both derive it from
// the identical reflection, the emitted `layout(binding=)` matches what the
// driver binds. See RenderingDeviceDriverDeko3d::_build_flat_binding_map.
static uint64_t _deko3d_bkey(uint32_t p_set, uint32_t p_binding) {
	return ((uint64_t)p_set << 20) | (uint64_t)p_binding;
}

static int _deko3d_binding_space(RenderingDeviceCommons::UniformType p_type) {
	switch (p_type) {
		// The *_DYNAMIC variants (Godot 4.5+ per-frame buffers: scene data, directional
		// lights, instance data, ...) MUST share their base type's space; leaving them
		// out kept their raw per-set binding, colliding with other sets' buffers.
		case RenderingDeviceCommons::UNIFORM_TYPE_UNIFORM_BUFFER:
		case RenderingDeviceCommons::UNIFORM_TYPE_UNIFORM_BUFFER_DYNAMIC:
			return 0;
		case RenderingDeviceCommons::UNIFORM_TYPE_STORAGE_BUFFER:
		case RenderingDeviceCommons::UNIFORM_TYPE_STORAGE_BUFFER_DYNAMIC:
			return 1;
		case RenderingDeviceCommons::UNIFORM_TYPE_IMAGE:
			return 2;
		case RenderingDeviceCommons::UNIFORM_TYPE_SAMPLER:
		case RenderingDeviceCommons::UNIFORM_TYPE_TEXTURE:
		case RenderingDeviceCommons::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE:
		// A subpass input attachment (mobile tonemap reads the HDR this way) becomes a
		// sampled texture under GL/uam (SPIRV-Cross rewrites subpassLoad -> texelFetch),
		// so it shares the sampler/texture binding space.
		case RenderingDeviceCommons::UNIFORM_TYPE_INPUT_ATTACHMENT:
			return 3;
		default:
			return -1;
	}
}


#ifdef DEKO3D_RUNTIME_SHADER_COMPILE
// On-device compile timing, per thread (variants compile on worker threads):
// ShaderRD::_compile_variant collects it for its log line.
static thread_local uint64_t s_deko3d_cross_usec = 0;
static thread_local uint64_t s_deko3d_uam_usec = 0;

// deko3d_status_overlay.cpp: drives the "Compiling shaders" badge.
void deko3d_shader_compile_begin();
void deko3d_shader_compile_end();
struct Deko3dCompileActivity {
	Deko3dCompileActivity() { deko3d_shader_compile_begin(); }
	~Deko3dCompileActivity() { deko3d_shader_compile_end(); }
};

void deko3d_bake_take_timing(uint64_t &r_cross_usec, uint64_t &r_uam_usec) {
	r_cross_usec = s_deko3d_cross_usec;
	r_uam_usec = s_deko3d_uam_usec;
	s_deko3d_cross_usec = 0;
	s_deko3d_uam_usec = 0;
}

struct Deko3dTimeScope {
	uint64_t &acc;
	uint64_t t0;
	explicit Deko3dTimeScope(uint64_t &p_acc) :
			acc(p_acc), t0(OS::get_singleton()->get_ticks_usec()) {}
	~Deko3dTimeScope() { acc += OS::get_singleton()->get_ticks_usec() - t0; }
};
#define DEKO3D_TIME_SCOPE(m_acc) Deko3dTimeScope _deko3d_time_scope(m_acc)
#else
#define DEKO3D_TIME_SCOPE(m_acc)
#endif

// Transpiles one SPIR-V stage to GLSL that uam can consume. Returns empty on
// failure (e.g. a buffer layout SPIRV-Cross can't express) so the caller skips
// that variant instead of aborting the whole bake.
static String _spirv_to_glsl(const Span<uint32_t> &p_spirv, const HashMap<uint64_t, uint32_t> &p_flat, bool p_pushconst_as_ssbo = false, LocalVector<uint32_t> *r_tex_table = nullptr, uint32_t *r_vertex_id_location = nullptr) {
	DEKO3D_TIME_SCOPE(s_deko3d_cross_usec);
	if (r_tex_table) {
		r_tex_table->clear();
	}
	using namespace spirv_cross;

	try {
		// Rewrite the gl_VertexIndex/VertexId builtin into a Location input on a
		// private copy of the SPIR-V. Confirmed on hardware that deko3d/uam does NOT
		// generate gl_VertexID for bufferless draws (a raw-builtin bake rendered only
		// the corner), so the builtin must be replaced by a real vertex attribute fed
		// from a [0,1,2,...] buffer bound by the runtime.
		// (::Vector to disambiguate from spirv_cross::Vector brought in above.)
		::Vector<uint32_t> words;
		words.resize(p_spirv.size());
		memcpy(words.ptrw(), p_spirv.ptr(), (size_t)p_spirv.size() * sizeof(uint32_t));
		uint32_t vertex_id_location = UINT32_MAX;
		_vertex_index_to_attribute(words.ptrw(), (uint32_t)words.size(), vertex_id_location);
		if (r_vertex_id_location) {
			*r_vertex_id_location = vertex_id_location;
		}
		if (p_pushconst_as_ssbo) {
			// Fallback path: turn the push-constant block into a std430 SSBO before
			// parsing (see _bake_code_from_spirv retry).
			_push_constant_to_ssbo(words.ptrw(), (uint32_t)words.size());
		}

		Parser parser(words.ptr(), words.size());
		parser.parse();

		CompilerGLSL compiler(std::move(parser.get_parsed_ir()));

		CompilerGLSL::Options opts;
		// uam consumes desktop-GL GLSL (it wraps Mesa's GLSL frontend), not ES and
		// not Vulkan-semantics GLSL.
		opts.version = 460;
		opts.es = false;
		opts.vulkan_semantics = false;
		// uam rejects loose uniforms in the default/driver constant buffer, so
		// Godot's push_constant block must become a real std140 UBO -- unless we
		// already rewrote it into a std430 SSBO above (for layouts a std140 UBO can't
		// express), in which case it's now an ordinary storage buffer.
		opts.emit_push_constant_as_uniform_buffer = !p_pushconst_as_ssbo;
		compiler.set_common_options(opts);

		// GL/uam has no separate image+sampler objects. A dummy sampler is needed
		// for texelFetch-style reads on images that were declared without one, and
		// then the separate image+sampler pairs are combined.
		compiler.build_dummy_sampler_for_combined_images();
		compiler.build_combined_image_samplers();

		// uam requires an explicit binding on every block and sampler. Godot's
		// (set, binding) pairs collapse here into uam's GL-style per-resource-type
		// binding spaces (separate counters for UBOs, SSBOs, storage images and
		// samplers).
		// NOTE: this scheme is what the runtime driver's uniform-set / push-constant
		// binding must eventually match (those paths are still stubbed).
		// Reassign every resource's binding to the shared flat per-type index
		// derived from the shader reflection (looked up by the resource's original
		// (set, binding)). The DescriptorSet decoration is dropped since uam's
		// binding space is flat. The runtime driver computes the identical map.
		auto remap = [&](uint32_t p_id, uint32_t p_set, uint32_t p_binding) {
			const uint64_t key = _deko3d_bkey(p_set, p_binding);
			const uint32_t *flat = p_flat.getptr(key);
			if (flat != nullptr) {
				compiler.set_decoration(p_id, spv::DecorationBinding, *flat);
			}
			compiler.unset_decoration(p_id, spv::DecorationDescriptorSet);
		};

		ShaderResources res = compiler.get_shader_resources();
		for (const Resource &r : res.uniform_buffers) {
			remap(r.id, compiler.get_decoration(r.id, spv::DecorationDescriptorSet), compiler.get_decoration(r.id, spv::DecorationBinding));
		}
		// UBO path: push constants are emitted as a std140 UBO
		// (emit_push_constant_as_uniform_buffer) pinned to the reserved binding the
		// runtime binds push-constant data to. In the SSBO fallback path this list is
		// empty (the block was rewritten to a storage buffer) and it's handled below.
		for (const Resource &r : res.push_constant_buffers) {
			compiler.set_decoration(r.id, spv::DecorationBinding, DEKO3D_PUSH_CONSTANT_UBO_BINDING);
			compiler.unset_decoration(r.id, spv::DecorationDescriptorSet);
		}
		for (const Resource &r : res.storage_buffers) {
			// The rewritten push-constant block is a storage buffer with no
			// set/binding decorations (push constants carry none); pin it to the
			// reserved SSBO binding. Real SSBOs (with a DescriptorSet) remap normally.
			if (p_pushconst_as_ssbo && !compiler.has_decoration(r.id, spv::DecorationDescriptorSet)) {
				compiler.set_decoration(r.id, spv::DecorationBinding, DEKO3D_PUSH_CONSTANT_SSBO_BINDING);
				compiler.unset_decoration(r.id, spv::DecorationDescriptorSet);
			} else {
				remap(r.id, compiler.get_decoration(r.id, spv::DecorationDescriptorSet), compiler.get_decoration(r.id, spv::DecorationBinding));
			}
		}
		for (const Resource &r : res.storage_images) {
			remap(r.id, compiler.get_decoration(r.id, spv::DecorationDescriptorSet), compiler.get_decoration(r.id, spv::DecorationBinding));
		}
		// ---- Sampled textures ----
		// GL/uam only has combined sampler2D-style bindings. Every texture the stage
		// samples gets a sequential GL texture binding here, and a table entry records
		// where the runtime finds its image and sampler among Godot's uniform sets:
		//   - native combined uniforms (SAMPLER_WITH_TEXTURE): image+sampler from the
		//     same uniform;
		//   - input attachments: image from the uniform, default sampler;
		//   - SPIRV-Cross-combined texture+sampler pairs (Godot's separate texture2D /
		//     sampler objects, possibly in DIFFERENT sets): image and sampler each from
		//     their own (set, binding); the dummy sampler (texelFetch) -> default.
		// The runtime resolves the table at draw time against the bound uniform sets.
		// Bindings are per stage (deko3d binds textures per stage).
		uint32_t next_tex_binding = 0;
		auto add_tex = [&](uint32_t p_var, uint32_t p_img_set, uint32_t p_img_binding, uint32_t p_smp_set, uint32_t p_smp_binding) {
			const SPIRType &type = compiler.get_type_from_variable(p_var);
			uint32_t count = 1;
			if (!type.array.empty() && type.array[0] > 0) {
				count = type.array[0];
			}
			compiler.set_decoration(p_var, spv::DecorationBinding, next_tex_binding);
			compiler.unset_decoration(p_var, spv::DecorationDescriptorSet);
			if (r_tex_table) {
				r_tex_table->push_back(next_tex_binding);
				r_tex_table->push_back(count);
				r_tex_table->push_back(p_img_set);
				r_tex_table->push_back(p_img_binding);
				r_tex_table->push_back(p_smp_set);
				r_tex_table->push_back(p_smp_binding);
			}
			next_tex_binding += count;
		};
		HashSet<uint32_t> combined_ids;
		for (const CombinedImageSampler &c : compiler.get_combined_image_samplers()) {
			combined_ids.insert(c.combined_id);
		}
		for (const Resource &r : res.sampled_images) {
			if (combined_ids.has(r.id)) {
				continue; // Synthesized by SPIRV-Cross; handled below.
			}
			add_tex(r.id, compiler.get_decoration(r.id, spv::DecorationDescriptorSet), compiler.get_decoration(r.id, spv::DecorationBinding),
					DEKO3D_TEX_SAMPLER_SAME_UNIFORM, 0);
		}
		const bool has_subpass_input = !res.subpass_inputs.empty();
		for (const Resource &r : res.subpass_inputs) {
			add_tex(r.id, compiler.get_decoration(r.id, spv::DecorationDescriptorSet), compiler.get_decoration(r.id, spv::DecorationBinding),
					DEKO3D_TEX_SAMPLER_DEFAULT, 0);
		}
		for (const CombinedImageSampler &c : compiler.get_combined_image_samplers()) {
			uint32_t smp_set = DEKO3D_TEX_SAMPLER_DEFAULT;
			uint32_t smp_binding = 0;
			if (compiler.has_decoration(c.sampler_id, spv::DecorationDescriptorSet)) {
				smp_set = compiler.get_decoration(c.sampler_id, spv::DecorationDescriptorSet);
				smp_binding = compiler.get_decoration(c.sampler_id, spv::DecorationBinding);
			}
			add_tex(c.combined_id, compiler.get_decoration(c.image_id, spv::DecorationDescriptorSet), compiler.get_decoration(c.image_id, spv::DecorationBinding),
					smp_set, smp_binding);
		}
		if (next_tex_binding > 32) {
			WARN_PRINT(vformat("deko3d bake: stage uses %d texture bindings; deko3d supports 32 per stage.", (int)next_tex_binding));
		}

		std::string src = compiler.compile();
		String out = String::utf8(src.c_str(), src.length());
		// TEMP: dump the GLSL for any shader with a subpass input (the tonemap subpass)
		// so we can see how the input attachment is declared/read and at what binding.
		if (has_subpass_input) {
			print_line(vformat("===== deko3d SUBPASS-INPUT shader GLSL =====\n%s\n===== end =====", out));
		}
		return out;
	} catch (const CompilerError &e) {
		if (p_pushconst_as_ssbo) {
			// Final attempt: a real failure.
			ERR_PRINT(vformat("deko3d bake: SPIRV-Cross failed: %s", e.what()));
		} else {
			// First attempt: std430 push-constant blocks routinely fail here and are
			// recovered by the SSBO retry in _bake_code_from_spirv; don't spam errors.
			print_verbose(vformat("deko3d bake: SPIRV-Cross first attempt failed (retrying as SSBO): %s", e.what()));
		}
		return String();
	}
}

// Runs uam to compile a GLSL source file into a DKSH module.
#ifdef DEKO3D_RUNTIME_SHADER_COMPILE
// On the Switch: uam linked in as a library (thirdparty/uam), compiled in memory.
static bool _run_uam(RenderingDeviceCommons::ShaderStage p_stage, const String &p_glsl, PackedByteArray &r_dksh) {
	Deko3dUamStage stage;
	switch (p_stage) {
		case RenderingDeviceCommons::SHADER_STAGE_VERTEX:
			stage = DEKO3D_UAM_VERTEX;
			break;
		case RenderingDeviceCommons::SHADER_STAGE_FRAGMENT:
			stage = DEKO3D_UAM_FRAGMENT;
			break;
		case RenderingDeviceCommons::SHADER_STAGE_COMPUTE:
			stage = DEKO3D_UAM_COMPUTE;
			break;
		case RenderingDeviceCommons::SHADER_STAGE_TESSELATION_CONTROL:
			stage = DEKO3D_UAM_TESS_CTRL;
			break;
		case RenderingDeviceCommons::SHADER_STAGE_TESSELATION_EVALUATION:
			stage = DEKO3D_UAM_TESS_EVAL;
			break;
		default:
			ERR_FAIL_V_MSG(false, "deko3d: unsupported shader stage for on-device compilation.");
	}
	const CharString src = p_glsl.utf8();
	const uint64_t t0 = OS::get_singleton()->get_ticks_usec();
	DEKO3D_TIME_SCOPE(s_deko3d_uam_usec); // Includes waiting for uam's lock.
	Deko3dUamResult res = deko3d_uam_compile(stage, src.get_data());
	if (!res.ok) {
		ERR_PRINT(vformat("deko3d: on-device uam compile failed for stage %s:\n%s", _uam_stage_arg(p_stage), String::utf8(res.log ? res.log : "")));
		deko3d_uam_free(res);
		return false;
	}
	r_dksh.resize(res.dksh_size);
	memcpy(r_dksh.ptrw(), res.dksh, res.dksh_size);
	// Occupancy facts (the shader's name is on the "deko3d MISS" line that follows):
	// a Maxwell SM has 64K registers, so warps/SM = 65536 / (32 * gprs), capped at 64.
	print_line(vformat("deko3d uam: %s gprs=%d (max %d warps/SM) scratch/warp=%d code=%d",
			_uam_stage_arg(p_stage), (int)res.num_gprs, res.num_gprs ? (int)MIN(64u, 65536u / (32u * ((res.num_gprs + 7u) & ~7u))) : 0,
			(int)res.scratch_per_warp, (int)res.code_size));
	deko3d_uam_free(res);
	const uint64_t usec = OS::get_singleton()->get_ticks_usec() - t0;
	print_verbose(vformat("deko3d: compiled %s stage on device (%d bytes, %.1f ms)", _uam_stage_arg(p_stage), r_dksh.size(), usec / 1000.0));
	if (usec > 20000000) {
		// Pathologically slow for uam (most stages take < 10 s): keep the GLSL so
		// it can be examined / reproduced with the host uam.
		static SafeNumeric<uint32_t> s_slow_seq;
		const String dir = "sdmc:/godot/slow_shaders";
		DirAccess::make_dir_recursive_absolute(dir);
		const String path = dir.path_join(vformat("%04d_%s_%ds.glsl", (int)s_slow_seq.increment(), _uam_stage_arg(p_stage), (int)(usec / 1000000)));
		Ref<FileAccess> f = FileAccess::open(path, FileAccess::WRITE);
		if (f.is_valid()) {
			f->store_string(p_glsl);
			print_line(vformat("deko3d: uam took %d s for a %s stage; GLSL saved to %s", (int)(usec / 1000000), _uam_stage_arg(p_stage), path));
		}
	}
	return true;
}
#else
static bool _run_uam(RenderingDeviceCommons::ShaderStage p_stage, const String &p_glsl, PackedByteArray &r_dksh) {
	// Locate uam: $UAM override, else rely on PATH.
	String uam = OS::get_singleton()->get_environment("UAM");
	if (uam.is_empty()) {
		uam = "uam";
	}

	// Unique temp file base so parallel bakes don't collide.
	const String base = OS::get_singleton()->get_cache_path().path_join(
			vformat("deko3d_bake_%d_%d", OS::get_singleton()->get_process_id(), (int)Time::get_singleton()->get_ticks_usec()));
	const String in_path = base + ".glsl";
	const String out_path = base + ".dksh";

	{
		Ref<FileAccess> f = FileAccess::open(in_path, FileAccess::WRITE);
		ERR_FAIL_COND_V_MSG(f.is_null(), false, "deko3d bake: cannot write temp GLSL " + in_path);
		f->store_buffer((const uint8_t *)p_glsl.utf8().get_data(), p_glsl.utf8().length());
	}

	// TODO(uam): confirm the CLI. Assumed: `uam -s <stage> -o <out> <in>`.
	List<String> args;
	args.push_back("-s");
	args.push_back(_uam_stage_arg(p_stage));
	args.push_back("-o");
	args.push_back(out_path);
	args.push_back(in_path);

	String pipe;
	int exit_code = -1;
	Error err = OS::get_singleton()->execute(uam, args, &pipe, &exit_code, true);
	if (err != OK || exit_code != 0) {
		ERR_PRINT(vformat("deko3d bake: uam failed (err %d, exit %d) for stage %s:\n%s", (int)err, exit_code, _uam_stage_arg(p_stage), pipe));
		DirAccess::remove_absolute(in_path);
		return false;
	}

	Ref<FileAccess> out = FileAccess::open(out_path, FileAccess::READ);
	if (out.is_null()) {
		ERR_PRINT("deko3d bake: uam produced no output at " + out_path);
		DirAccess::remove_absolute(in_path);
		return false;
	}
	const uint64_t len = out->get_length();
	r_dksh.resize(len);
	out->get_buffer(r_dksh.ptrw(), len);
	out.unref();

	DirAccess::remove_absolute(in_path);
	DirAccess::remove_absolute(out_path);
	return len > 0;
}

#endif // DEKO3D_RUNTIME_SHADER_COMPILE

bool RenderingShaderContainerDeko3d::_bake_code_from_spirv(const ReflectShader &p_shader) {
#ifdef DEKO3D_RUNTIME_SHADER_COMPILE
	Deko3dCompileActivity compile_activity; // On device: show the badge meanwhile.
#endif
	const LocalVector<ReflectShaderStage> &spirv_stages = p_shader.shader_stages;
	shaders.resize(spirv_stages.size());

	const String shader_label = String(shader_name.get_data());
	// On device the name carries the variant ("SceneForwardMobileShaderRD:9", see
	// ShaderRD::_compile_variant): compare the base name, and keep ':' out of file names.
	const String shader_base = shader_label.get_slicec(':', 0);

	// Build the flat per-type binding map from the full reflection (all sets),
	// shared by every stage so a resource keeps one binding across stages and
	// matches the runtime driver's identical derivation.
	HashMap<uint64_t, uint32_t> flat_binding;
	for (int space = 0; space < 4; space++) {
		uint32_t counter = 0;
		for (uint32_t set_idx = 0; set_idx < p_shader.uniform_sets.size(); set_idx++) {
			for (const ReflectUniform &u : p_shader.uniform_sets[set_idx]) {
				if (_deko3d_binding_space(u.type) == space) {
					// Space 0 (UBOs) reserves DEKO3D_PUSH_CONSTANT_UBO_BINDING and
					// space 1 (SSBOs) reserves DEKO3D_PUSH_CONSTANT_SSBO_BINDING for
					// push-constant data; skip them so real buffers never collide.
					while (space == 0 && (counter == DEKO3D_PUSH_CONSTANT_UBO_BINDING || counter == DEKO3D_SPEC_CONSTANT_UBO_BINDING)) {
						counter++;
					}
					if (space == 1 && counter == DEKO3D_PUSH_CONSTANT_SSBO_BINDING) {
						counter++;
					}
					flat_binding[_deko3d_bkey(set_idx, u.binding)] = counter++;
				}
			}
		}
	}

	for (uint32_t i = 0; i < spirv_stages.size(); i++) {
		const ReflectShaderStage &stage = spirv_stages[i];

		LocalVector<uint32_t> tex_table;
		uint32_t vertex_id_location = UINT32_MAX;
		String glsl = _spirv_to_glsl(stage.spirv(), flat_binding, false, &tex_table, &vertex_id_location);
		if (glsl.is_empty()) {
			// Most common cause: a std430 push-constant block (mixed types / arrays
			// like float[7]) SPIRV-Cross can't express as a std140 UBO. Retry with the
			// push-constant block rewritten to a std430 SSBO. Fixes tonemap/sort/
			// particles/bokeh. The runtime binds push data to both the UBO and SSBO
			// reserved slots, so no per-shader flag is needed.
			glsl = _spirv_to_glsl(stage.spirv(), flat_binding, /*pushconst_as_ssbo=*/true, &tex_table, &vertex_id_location);
			if (!glsl.is_empty()) {
				print_verbose(vformat("deko3d bake: '%s' stage %d recovered via std430 SSBO push-constant.", shader_label, i));
			}
		}
		// TEMP: dump the generated GLSL for the blit-to-screen shader so we can
		// inspect the push-constant UBO binding and the vertex logic.
		if (shader_base == "BlitShaderRD" && !glsl.is_empty()) {
			print_line(vformat("===== deko3d BlitShaderRD stage %d GLSL =====\n%s\n===== end =====", (int)i, glsl));
		}
		if (glsl.is_empty()) {
			ERR_PRINT(vformat("deko3d bake: SPIR-V -> GLSL failed for shader '%s' stage %d.", shader_label, i));
			return false;
		}

		PackedByteArray dksh;
		// Specialization constants become runtime reads of the reserved spec UBO so a
		// single bake serves every variant. If the rewritten GLSL doesn't compile
		// (e.g. a spec constant used where GLSL needs a compile-time constant), fall
		// back to the original with the shader's default values baked in.
		// Performance diagnosis (DEKO3D_BAKE_SPEC_DEFAULTS=1): keep spec constants as
		// compile-time constants at their DEFAULT values instead (pipelines can't change
		// them, so some features render wrong) -- measures what real per-pipeline
		// specialization would save. Own shader cache (renderer_compositor_rd.cpp).
		String glsl_spec = OS::get_singleton()->get_environment("DEKO3D_BAKE_SPEC_DEFAULTS").is_empty() ? _spec_constants_to_ubo(glsl) : glsl;
		// Diagnosis (--switch-env=DEKO3D_BAKE_SHOW=<what>): 3D material shaders output
		// one intermediate value instead of the lit colour: albedo, emission,
		// ambient, diffuse (direct light) or specular. Uses its own shader cache
		// (renderer_compositor_rd.cpp), so it never mixes with the real one.
		{
			const String show = OS::get_singleton()->get_environment("DEKO3D_BAKE_SHOW");
			if (!show.is_empty() && shader_base == "SceneForwardMobileShaderRD" && stage.shader_stage == RenderingDeviceCommons::SHADER_STAGE_FRAGMENT &&
					glsl_spec.contains("frag_color = out_color;")) {
				String expr;
				if (show == "albedo") {
					expr = "albedo";
				} else if (show == "emission") {
					expr = "emission";
				} else if (show == "ambient") {
					expr = "ambient_light";
				} else if (show == "diffuse") {
					expr = "diffuse_light";
				} else if (show == "specular") {
					expr = "direct_specular_light + indirect_specular_light";
				} else if (show == "tex") {
					// StandardMaterial3D's raw albedo texture sample (other materials: unchanged).
					expr = "m_albedo_tex.xyz";
				} else if (show == "matcolor") {
					// StandardMaterial3D's albedo colour from the material UBO.
					expr = "material.m_albedo.xyz";
				} else if (show == "uv") {
					// UV as red/green (wrapped to 0..1).
					expr = "vec3(fract(uv_interp), 0.0)";
				}
				const String probe = (show == "uv") ? String("uv_interp") : (show == "matcolor" ? String("m_albedo") : expr.get_slicec(' ', 0).get_slicec('.', 0));
				if (!expr.is_empty() && _deko3d_contains_word(glsl_spec, probe)) {
					glsl_spec = glsl_spec.replace("frag_color = out_color;", "frag_color = out_color; frag_color = vec4(vec3(" + expr + "), 1.0);");
					static bool s_logged = false;
					if (!s_logged) {
						s_logged = true;
						print_line("deko3d: DEKO3D_BAKE_SHOW=" + show + ": 3D materials output that value.");
					}
				}
			}
		}
		// TEMP diagnostic (DEKO3D_BAKE_FORCE_BLUE=1): scene fragment shaders write pure
		// blue on the left half of the screen, to test whether a shader-written blue
		// survives the output path (render target -> tonemap -> composite).
		if (!OS::get_singleton()->get_environment("DEKO3D_BAKE_FORCE_BLUE").is_empty() &&
				shader_base == "SceneForwardMobileShaderRD" && stage.shader_stage == RenderingDeviceCommons::SHADER_STAGE_FRAGMENT &&
				glsl_spec.contains("frag_color = out_color;") && glsl_spec.contains("m_albedo_tex") && glsl_spec.contains("material.m_albedo")) {
			// Left half: the material albedo as the shader reads it (expect white).
			// Right half: the raw albedo texture sample (expect the white/blue checker).
			// Left of x=465 (left cube's midline): albedo after decals, just before fog.
			// Right: the fog amount fog.w as grey (expect black = no fog).
			// Left of x=465: albedo BEFORE the decal loop (albedo_highp). Right: decal
			// loop count / 8 as grey (expect black = 0 decals).
			// Left of x=465: the raw albedo texture sample. Right: material albedo.
			// (Both inside the same shader, so the unshaded left cube shows both.)
			// Both halves compute albedo * texture. Left: the .xyz product exactly as the
			// shader does it. Right: a full-vec4 product (forces all 4 texture components
			// to be fetched) -- tests a partial-component texture-fetch codegen bug.
			glsl_spec = glsl_spec.replace("frag_color = out_color;", "frag_color = out_color; if (gl_FragCoord.x < 465.0) { frag_color = vec4(material.m_albedo.xyz * m_albedo_tex.xyz, 1.0); } else { frag_color = vec4((vec4(material.m_albedo.xyz, 1.0) * m_albedo_tex).xyz, 1.0); }");
		}
		// Debug aid: DEKO3D_BAKE_DUMP=<dir> writes every stage's final GLSL there.
		{
			const String dump_dir = OS::get_singleton()->get_environment("DEKO3D_BAKE_DUMP");
			if (!dump_dir.is_empty()) {
				DirAccess::make_dir_recursive_absolute(dump_dir);
				static int s_dump_seq = 0;
				const String fname = dump_dir.path_join(vformat("%s_%04d_%s.glsl", shader_label.replace(":", "_v"), s_dump_seq++, _uam_stage_arg(stage.shader_stage)));
				Ref<FileAccess> df = FileAccess::open(fname, FileAccess::WRITE);
				if (df.is_valid()) {
					String table_txt = "// texture table (gl_binding count img_set img_binding smp_set smp_binding):\n";
					for (uint32_t k = 0; k + 5 < tex_table.size(); k += 6) {
						table_txt += vformat("//   %d %d %d %d %d %d\n", (int64_t)tex_table[k], (int64_t)tex_table[k + 1], (int64_t)tex_table[k + 2], (int64_t)tex_table[k + 3], (int64_t)(int32_t)tex_table[k + 4], (int64_t)tex_table[k + 5]);
					}
					df->store_string(table_txt + glsl_spec);
				}
			}
		}
		bool built = false;
		// Preferred: spec constants + texture-fetch clobber workaround.
		const String glsl_wrapped = _wrap_texture_fetches(glsl_spec, stage.shader_stage);
		if (glsl_wrapped != glsl_spec) {
			built = _run_uam(stage.shader_stage, glsl_wrapped, dksh);
			if (!built) {
				WARN_PRINT(vformat("deko3d bake: '%s' stage %d: texture-fetch workaround failed to compile; baking without it.", shader_label, i));
			}
		}
		if (!built && glsl_spec != glsl) {
			built = _run_uam(stage.shader_stage, glsl_spec, dksh);
			if (!built) {
				WARN_PRINT(vformat("deko3d bake: '%s' stage %d: runtime spec constants failed to compile; baking defaults.", shader_label, i));
			}
		}
		if (!built && !_run_uam(stage.shader_stage, glsl, dksh)) {
			ERR_PRINT(vformat("deko3d bake: uam failed for shader '%s' stage %d.", shader_label, i));
			return false;
		}

		// Append the sampled-texture table trailer (see DEKO3D_TEX_TABLE_MAGIC).
		{
			const uint32_t entry_count = tex_table.size() / 6;
			const int64_t base = dksh.size();
			// v2 trailer: [entries][entry_count][vertex_id_location][DEKO3D_TEX_TABLE_MAGIC_V2]
			dksh.resize(base + (int64_t)(tex_table.size() + 3) * sizeof(uint32_t));
			uint32_t *w = (uint32_t *)(dksh.ptrw() + base);
			for (uint32_t k = 0; k < tex_table.size(); k++) {
				w[k] = tex_table[k];
			}
			w[tex_table.size()] = entry_count;
			w[tex_table.size() + 1] = vertex_id_location;
			w[tex_table.size() + 2] = DEKO3D_TEX_TABLE_MAGIC_V2;
		}

		// Specializable GLSL trailer (after the texture table):
		//   [GLSL utf8 bytes][u32 byte length][DEKO3D_SPEC_GLSL_MAGIC]
		// The stage's GLSL with specialization constants still as SPIR-V Cross's
		// `#ifndef SPIRV_CROSS_CONSTANT_ID_N / #define ... <default>` macros (plus
		// the texture-fetch workaround). The driver compiles a copy with each
		// pipeline's real values #defined in front, so unused features compile out
		// (see RenderingDeviceDriverDeko3d::_specialize_pipeline). The DKSH above
		// (spec constants read from a UBO at run time) stays the fallback.
		// Not stored for the diagnosis bakes (BAKE_SHOW, BAKE_SPEC_DEFAULTS), whose
		// edits only exist in the fallback.
		if (glsl.contains("SPIRV_CROSS_CONSTANT_ID_") && OS::get_singleton()->get_environment("DEKO3D_BAKE_SHOW").is_empty() &&
				OS::get_singleton()->get_environment("DEKO3D_BAKE_SPEC_DEFAULTS").is_empty()) {
			const CharString src = _wrap_texture_fetches(glsl, stage.shader_stage).utf8();
			const uint32_t len = (uint32_t)src.length();
			const int64_t base = dksh.size();
			const int64_t padded = ((int64_t)len + 3) & ~int64_t(3);
			dksh.resize(base + padded + 2 * sizeof(uint32_t));
			uint8_t *p = dksh.ptrw() + base;
			memcpy(p, src.get_data(), len);
			memset(p + len, 0, padded - len);
			uint32_t *w = (uint32_t *)(p + padded);
			w[0] = len;
			w[1] = DEKO3D_SPEC_GLSL_MAGIC;
		}

		// Store the DKSH blob the same way the other backends store native code:
		// compress into the container's per-stage slot.
		Shader &shader = shaders.ptrw()[i];
		shader.shader_stage = stage.shader_stage;
		shader.code_decompressed_size = dksh.size();
		shader.code_compressed_bytes.resize(dksh.size());
		uint32_t compressed_size = 0;
		bool ok = compress_code(dksh.ptr(), dksh.size(), shader.code_compressed_bytes.ptrw(), &compressed_size, &shader.code_compression_flags);
		ERR_FAIL_COND_V_MSG(!ok, false, vformat("deko3d bake: failed to compress DKSH for stage %d.", i));
		shader.code_compressed_bytes.resize(compressed_size);
	}

	return true;
}

#endif // DEKO3D_SHADER_BAKER || DEKO3D_RUNTIME_SHADER_COMPILE
