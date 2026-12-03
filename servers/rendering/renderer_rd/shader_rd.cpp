/**************************************************************************/
/*  shader_rd.cpp                                                         */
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

#include "shader_rd.h"

#ifdef DEKO3D_ENABLED
// drivers/deko3d/rendering_shader_container_deko3d_baker.cpp
void deko3d_bake_take_timing(uint64_t &r_cross_usec, uint64_t &r_uam_usec);
// drivers/deko3d/deko3d_status_overlay.cpp: the badge's "done / queued" counter.
void deko3d_shader_progress_queued(uint32_t p_count);
void deko3d_shader_progress_done();
#include "core/templates/safe_refcount.h"
#include "core/templates/hashfuncs.h" // Checksum of the per-variant cache files.
#endif

#include "core/config/engine.h"
#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/object/worker_thread_pool.h"
#include "core/os/os.h"
#include "core/string/string_builder.h"
#include "core/version.h"
#include "servers/rendering/shader_include_db.h"

#define ENABLE_SHADER_CACHE 1

void ShaderRD::_add_stage(const char *p_code, StageType p_stage_type) {
	Vector<String> lines = String(p_code).split("\n");

	String text;

	int line_count = lines.size();
	for (int i = 0; i < line_count; i++) {
		const String &l = lines[i];
		bool push_chunk = false;

		StageTemplate::Chunk chunk;

		if (l.begins_with("#VERSION_DEFINES")) {
			chunk.type = StageTemplate::Chunk::TYPE_VERSION_DEFINES;
			push_chunk = true;
		} else if (l.begins_with("#GLOBALS")) {
			switch (p_stage_type) {
				case STAGE_TYPE_VERTEX:
					chunk.type = StageTemplate::Chunk::TYPE_VERTEX_GLOBALS;
					break;
				case STAGE_TYPE_FRAGMENT:
					chunk.type = StageTemplate::Chunk::TYPE_FRAGMENT_GLOBALS;
					break;
				case STAGE_TYPE_COMPUTE:
					chunk.type = StageTemplate::Chunk::TYPE_COMPUTE_GLOBALS;
					break;
				case STAGE_TYPE_RAYGEN:
					chunk.type = StageTemplate::Chunk::TYPE_RAYGEN_GLOBALS;
					break;
				case STAGE_TYPE_ANY_HIT:
					chunk.type = StageTemplate::Chunk::TYPE_ANY_HIT_GLOBALS;
					break;
				case STAGE_TYPE_CLOSEST_HIT:
					chunk.type = StageTemplate::Chunk::TYPE_CLOSEST_HIT_GLOBALS;
					break;
				case STAGE_TYPE_MISS:
					chunk.type = StageTemplate::Chunk::TYPE_MISS_GLOBALS;
					break;
				case STAGE_TYPE_INTERSECTION:
					chunk.type = StageTemplate::Chunk::TYPE_INTERSECTION_GLOBALS;
					break;
				default: {
				}
			}

			push_chunk = true;
		} else if (l.begins_with("#MATERIAL_UNIFORMS")) {
			chunk.type = StageTemplate::Chunk::TYPE_MATERIAL_UNIFORMS;
			push_chunk = true;
		} else if (l.begins_with("#CODE")) {
			chunk.type = StageTemplate::Chunk::TYPE_CODE;
			push_chunk = true;
			chunk.code = l.replace_first("#CODE", String()).remove_char(':').strip_edges().to_upper();
		} else if (l.begins_with("#include ")) {
			String include_file = l.replace("#include ", "").strip_edges();
			if (include_file[0] == '"') {
				int end_pos = include_file.find_char('"', 1);
				if (end_pos >= 0) {
					include_file = include_file.substr(1, end_pos - 1);

					String include_code = ShaderIncludeDB::get_built_in_include_file(include_file);
					if (!include_code.is_empty()) {
						// Add these lines into our parse list so we parse them as well.
						Vector<String> include_lines = include_code.split("\n");

						for (int j = include_lines.size() - 1; j >= 0; j--) {
							lines.insert(i + 1, include_lines[j]);
						}

						line_count = lines.size();
					} else {
						// Add it in as is.
						text += l + "\n";
					}
				} else {
					// Add it in as is.
					text += l + "\n";
				}
			} else {
				// Add it in as is.
				text += l + "\n";
			}
		} else {
			text += l + "\n";
		}

		if (push_chunk) {
			if (!text.is_empty()) {
				StageTemplate::Chunk text_chunk;
				text_chunk.type = StageTemplate::Chunk::TYPE_TEXT;
				text_chunk.text = text.utf8();
				stage_templates[p_stage_type].chunks.push_back(text_chunk);
				text = String();
			}
			stage_templates[p_stage_type].chunks.push_back(chunk);
		}
	}

	if (!text.is_empty()) {
		StageTemplate::Chunk text_chunk;
		text_chunk.type = StageTemplate::Chunk::TYPE_TEXT;
		text_chunk.text = text.utf8();
		stage_templates[p_stage_type].chunks.push_back(text_chunk);
		text = String();
	}
}

void ShaderRD::setup(const char *p_vertex_code, const char *p_fragment_code, const char *p_compute_code, const char *p_name) {
	name = p_name;

	if (p_compute_code) {
		_add_stage(p_compute_code, STAGE_TYPE_COMPUTE);
		pipeline_type = RD::PIPELINE_TYPE_COMPUTE;
	} else {
		pipeline_type = RD::PIPELINE_TYPE_RASTERIZATION;
		if (p_vertex_code) {
			_add_stage(p_vertex_code, STAGE_TYPE_VERTEX);
		}
		if (p_fragment_code) {
			_add_stage(p_fragment_code, STAGE_TYPE_FRAGMENT);
		}
	}

	StringBuilder tohash;
	tohash.append("[GodotVersionNumber]");
	tohash.append(GODOT_VERSION_NUMBER);
	tohash.append("[GodotVersionHash]");
	tohash.append(GODOT_VERSION_HASH);
	tohash.append("[Vertex]");
	tohash.append(p_vertex_code ? p_vertex_code : "");
	tohash.append("[Fragment]");
	tohash.append(p_fragment_code ? p_fragment_code : "");
	tohash.append("[Compute]");
	tohash.append(p_compute_code ? p_compute_code : "");
	tohash.append("[DebugInfo]");
	tohash.append(Engine::get_singleton()->is_generate_spirv_debug_info_enabled() ? "1" : "0");

	base_sha256 = tohash.as_string().sha256_text();
}

void ShaderRD::setup_raytracing(const char *p_raygen_code, const char *p_any_hit_code, const char *p_closest_hit_code, const char *p_miss_code, const char *p_intersection_code, const char *p_name) {
	name = p_name;

	pipeline_type = RD::PIPELINE_TYPE_RAYTRACING;
	if (p_raygen_code) {
		_add_stage(p_raygen_code, STAGE_TYPE_RAYGEN);
	}
	if (p_any_hit_code) {
		_add_stage(p_any_hit_code, STAGE_TYPE_ANY_HIT);
	}
	if (p_closest_hit_code) {
		_add_stage(p_closest_hit_code, STAGE_TYPE_CLOSEST_HIT);
	}
	if (p_miss_code) {
		_add_stage(p_miss_code, STAGE_TYPE_MISS);
	}
	if (p_intersection_code) {
		_add_stage(p_intersection_code, STAGE_TYPE_INTERSECTION);
	}

	StringBuilder tohash;
	tohash.append("[GodotVersionNumber]");
	tohash.append(GODOT_VERSION_NUMBER);
	tohash.append("[GodotVersionHash]");
	tohash.append(GODOT_VERSION_HASH);
	tohash.append("[Raygen]");
	tohash.append(p_raygen_code ? p_raygen_code : "");
	tohash.append("[AnyHit]");
	tohash.append(p_any_hit_code ? p_any_hit_code : "");
	tohash.append("[ClosestHit]");
	tohash.append(p_closest_hit_code ? p_closest_hit_code : "");
	tohash.append("[Miss]");
	tohash.append(p_miss_code ? p_miss_code : "");
	tohash.append("[Intersection]");
	tohash.append(p_intersection_code ? p_intersection_code : "");
	tohash.append("[DebugInfo]");
	tohash.append(Engine::get_singleton()->is_generate_spirv_debug_info_enabled() ? "1" : "0");

	base_sha256 = tohash.as_string().sha256_text();
}

RID ShaderRD::version_create(bool p_embedded) {
	//initialize() was never called
	ERR_FAIL_COND_V(group_to_variant_map.is_empty(), RID());

	Version version;
	version.dirty = true;
	version.valid = false;
	version.initialize_needed = true;
	version.embedded = p_embedded;
	version.variants.clear();
	version.variant_data.clear();

	version.mutex = memnew(Mutex);
	RID rid = version_owner.make_rid(version);
	{
		MutexLock lock(versions_mutex);
		version_mutexes.insert(rid, version.mutex);
	}

	if (p_embedded) {
		MutexLock lock(shader_versions_embedded_set_mutex);
		shader_versions_embedded_set.insert({ this, rid });
	}

	return rid;
}

void ShaderRD::_initialize_version(Version *p_version) {
	_clear_version(p_version);

	p_version->valid = false;
	p_version->dirty = false;

	p_version->variants.resize_initialized(variant_defines.size());
	p_version->variant_data.resize(variant_defines.size());
	p_version->group_compilation_tasks.resize_initialized(group_enabled.size());
#ifdef DEKO3D_ENABLED
	p_version->lazy_groups.clear();
	p_version->lazy_groups.resize_initialized(group_enabled.size());
	p_version->lazy_attempted.clear();
	p_version->lazy_attempted.resize_initialized(variant_defines.size());
#endif
}

void ShaderRD::_clear_version(Version *p_version) {
	_compile_ensure_finished(p_version);

	// Clear versions if they exist.
	if (!p_version->variants.is_empty()) {
		for (int i = 0; i < variant_defines.size(); i++) {
			if (p_version->variants[i].is_valid()) {
				RD::get_singleton()->free_rid(p_version->variants[i]);
			}
		}

		p_version->variants.clear();
		p_version->variant_data.clear();
	}
}

void ShaderRD::_build_variant_code(StringBuilder &builder, uint32_t p_variant, const Version *p_version, const StageTemplate &p_template) {
	for (const StageTemplate::Chunk &chunk : p_template.chunks) {
		switch (chunk.type) {
			case StageTemplate::Chunk::TYPE_VERSION_DEFINES: {
				builder.append("\n"); //make sure defines begin at newline
				builder.append(general_defines.get_data());
				builder.append(variant_defines[p_variant].text.get_data());
				for (int j = 0; j < p_version->custom_defines.size(); j++) {
					builder.append(p_version->custom_defines[j].get_data());
				}
				builder.append("\n"); //make sure defines begin at newline
				if (p_version->uniforms.size()) {
					builder.append("#define MATERIAL_UNIFORMS_USED\n");
				}
				for (const KeyValue<StringName, CharString> &E : p_version->code_sections) {
					builder.append(String("#define ") + String(E.key) + "_CODE_USED\n");
				}
				builder.append(String("#define RENDER_DRIVER_") + OS::get_singleton()->get_current_rendering_driver_name().to_upper() + "\n");
				builder.append("#define samplerExternalOES sampler2D\n");
				builder.append("#define textureExternalOES texture2D\n");
			} break;
			case StageTemplate::Chunk::TYPE_MATERIAL_UNIFORMS: {
				builder.append(p_version->uniforms.get_data()); //uniforms (same for vertex and fragment)
			} break;
			case StageTemplate::Chunk::TYPE_VERTEX_GLOBALS: {
				builder.append(p_version->vertex_globals.get_data()); // vertex globals
			} break;
			case StageTemplate::Chunk::TYPE_FRAGMENT_GLOBALS: {
				builder.append(p_version->fragment_globals.get_data()); // fragment globals
			} break;
			case StageTemplate::Chunk::TYPE_COMPUTE_GLOBALS: {
				builder.append(p_version->compute_globals.get_data()); // compute globals
			} break;
			case StageTemplate::Chunk::TYPE_RAYGEN_GLOBALS: {
				builder.append(p_version->raygen_globals.get_data()); // raygen globals
			} break;
			case StageTemplate::Chunk::TYPE_ANY_HIT_GLOBALS: {
				builder.append(p_version->any_hit_globals.get_data()); // any_hit globals
			} break;
			case StageTemplate::Chunk::TYPE_CLOSEST_HIT_GLOBALS: {
				builder.append(p_version->closest_hit_globals.get_data()); // closest_hit globals
			} break;
			case StageTemplate::Chunk::TYPE_MISS_GLOBALS: {
				builder.append(p_version->miss_globals.get_data()); // miss globals
			} break;
			case StageTemplate::Chunk::TYPE_INTERSECTION_GLOBALS: {
				builder.append(p_version->intersection_globals.get_data()); // intersection globals
			} break;
			case StageTemplate::Chunk::TYPE_CODE: {
				if (p_version->code_sections.has(chunk.code)) {
					builder.append(p_version->code_sections[chunk.code].get_data());
				}
			} break;
			case StageTemplate::Chunk::TYPE_TEXT: {
				builder.append(chunk.text.get_data());
			} break;
		}
	}
}

Vector<String> ShaderRD::_build_variant_stage_sources(uint32_t p_variant, CompileData p_data) {
	if (!variants_enabled[p_variant]) {
		return Vector<String>(); // Variant is disabled, return.
	}

	Vector<String> stage_sources;
	stage_sources.resize(RD::SHADER_STAGE_MAX);

	if (pipeline_type == RD::PIPELINE_TYPE_COMPUTE) {
		// Compute stage.
		StringBuilder builder;
		_build_variant_code(builder, p_variant, p_data.version, stage_templates[STAGE_TYPE_COMPUTE]);
		stage_sources.write[RD::SHADER_STAGE_COMPUTE] = builder.as_string();
	} else if (pipeline_type == RD::PIPELINE_TYPE_RAYTRACING) {
		{
			// Raygen stage.
			StringBuilder builder;
			_build_variant_code(builder, p_variant, p_data.version, stage_templates[STAGE_TYPE_RAYGEN]);
			stage_sources.write[RD::SHADER_STAGE_RAYGEN] = builder.as_string();
		}

		{
			// Any hit stage.
			StringBuilder builder;
			_build_variant_code(builder, p_variant, p_data.version, stage_templates[STAGE_TYPE_ANY_HIT]);
			stage_sources.write[RD::SHADER_STAGE_ANY_HIT] = builder.as_string();
		}

		{
			// Closest hit stage.
			StringBuilder builder;
			_build_variant_code(builder, p_variant, p_data.version, stage_templates[STAGE_TYPE_CLOSEST_HIT]);
			stage_sources.write[RD::SHADER_STAGE_CLOSEST_HIT] = builder.as_string();
		}

		{
			// Miss stage.
			StringBuilder builder;
			_build_variant_code(builder, p_variant, p_data.version, stage_templates[STAGE_TYPE_MISS]);
			stage_sources.write[RD::SHADER_STAGE_MISS] = builder.as_string();
		}

		{
			// Intersection stage.
			StringBuilder builder;
			_build_variant_code(builder, p_variant, p_data.version, stage_templates[STAGE_TYPE_INTERSECTION]);
			stage_sources.write[RD::SHADER_STAGE_INTERSECTION] = builder.as_string();
		}
	} else {
		{
			// Vertex stage.
			StringBuilder builder;
			_build_variant_code(builder, p_variant, p_data.version, stage_templates[STAGE_TYPE_VERTEX]);
			stage_sources.write[RD::SHADER_STAGE_VERTEX] = builder.as_string();
		}

		{
			// Fragment stage.
			StringBuilder builder;
			_build_variant_code(builder, p_variant, p_data.version, stage_templates[STAGE_TYPE_FRAGMENT]);
			stage_sources.write[RD::SHADER_STAGE_FRAGMENT] = builder.as_string();
		}
	}

	return stage_sources;
}

#ifdef DEKO3D_ENABLED
// [Switch fork] Per-variant cache. Godot only writes a group's cache file once
// every variant of the group has compiled; on the Switch a big group (the 3D
// material shader) takes minutes of on-device compiling, so quitting before the
// end lost all of it and the next run started over. Each variant is also saved
// on its own as soon as it compiles, picked up here next time, and the files are
// removed once the whole group is cached normally.
String ShaderRD::_variant_cache_file_path(Version *p_version, int p_group, int p_variant) {
	const String api_safe_name = String(RD::get_singleton()->get_device_api_name()).validate_filename().to_lower();
	return _get_cache_file_path(p_version, p_group, api_safe_name, true) + ".v" + itos(p_variant);
}

// Per-variant file: "DKV1", u32 size, u32 checksum (murmur3), data. Written to <path>.tmp and
// renamed when complete, so a crash or kill mid-write can't leave a truncated
// shader that loads (broken geometry, crashes); a file that doesn't check out is
// deleted and the variant compiled again.
static bool _deko3d_write_atomic(const String &p_path, const uint8_t *p_header, uint32_t p_header_size, const Vector<uint8_t> &p_data) {
	const String tmp = p_path + ".tmp";
	{
		Ref<FileAccess> f = FileAccess::open(tmp, FileAccess::WRITE);
		if (f.is_null()) {
			return false;
		}
		if (p_header_size) {
			f->store_buffer(p_header, p_header_size);
		}
		f->store_buffer(p_data);
		f->flush();
	}
	if (FileAccess::exists(p_path)) {
		DirAccess::remove_absolute(p_path);
	}
	return DirAccess::rename_absolute(tmp, p_path) == OK;
}

static void _deko3d_write_variant_file(const String &p_path, const Vector<uint8_t> &p_data) {
	uint8_t header[12] = { 'D', 'K', 'V', '1' };
	const uint32_t size = p_data.size();
	const uint32_t crc = hash_murmur3_buffer(p_data.ptr(), p_data.size());
	memcpy(header + 4, &size, 4);
	memcpy(header + 8, &crc, 4);
	_deko3d_write_atomic(p_path, header, sizeof(header), p_data);
}

static Vector<uint8_t> _deko3d_read_variant_file(const String &p_path) {
	const Vector<uint8_t> file = FileAccess::get_file_as_bytes(p_path);
	if (file.size() < 12 || memcmp(file.ptr(), "DKV1", 4) != 0) {
		return Vector<uint8_t>();
	}
	uint32_t size = 0, crc = 0;
	memcpy(&size, file.ptr() + 4, 4);
	memcpy(&crc, file.ptr() + 8, 4);
	if ((uint32_t)file.size() != 12 + size || hash_murmur3_buffer(file.ptr() + 12, size) != crc) {
		return Vector<uint8_t>();
	}
	return file.slice(12);
}

// The group file has it all now; drop the per-variant files.
void ShaderRD::_deko3d_drop_variant_files(Version *p_version, int p_group) {
	for (uint32_t i = 0; i < group_to_variant_map[p_group].size(); i++) {
		const String partial = _variant_cache_file_path(p_version, p_group, group_to_variant_map[p_group][i]);
		if (FileAccess::exists(partial)) {
			DirAccess::remove_absolute(partial);
		}
	}
}

// [Switch fork] Lazy material shaders. A material shader has ~10 variants
// (color, depth, shadow passes, each also as an ubershader) and Godot compiles
// all of them as soon as the material is used; on the console that's seconds
// each, and most are never drawn with. When lazy, a variant compiles the first
// time the renderer asks for it (the pipeline precompile when a mesh loads, or
// the first draw), and is cached on its own (.v<N> files, loaded the same way
// next time). Once a group's variants are all there, the normal group file is
// written. The engine-picker's "Compile all shaders up front" sets
// GODOT_DEKO3D_SHADERS=upfront for Godot's own behaviour.
bool ShaderRD::_deko3d_lazy_enabled() {
	static int8_t s_lazy = -1;
	if (s_lazy < 0) {
		const String mode = OS::get_singleton()->get_environment("GODOT_DEKO3D_SHADERS").to_lower();
		s_lazy = mode == "upfront" ? 0 : 1;
		print_line(vformat("deko3d: material shaders compile %s.", s_lazy ? "on first use" : "up front (all variants)"));
	}
	return s_lazy == 1;
}

// Called with the version's mutex held (version_get_shader).
void ShaderRD::_deko3d_lazy_compile(Version *p_version, int p_group, int p_variant) {
	p_version->lazy_attempted[p_variant] = 1; // Also when it fails: don't retry every frame.
	const LocalVector<int> &group_variants = group_to_variant_map[p_group];
	int index = -1;
	for (uint32_t i = 0; i < group_variants.size(); i++) {
		if (group_variants[i] == p_variant) {
			index = i;
			break;
		}
	}
	ERR_FAIL_COND(index < 0);

	CompileData data;
	data.version = p_version;
	data.group = p_group;
	deko3d_shader_progress_queued(1);
	_compile_variant(index, data); // Loads the .v<N> file if there is one.

	if (!shader_cache_user_dir_valid || p_version->variants[p_variant].is_null()) {
		return;
	}
	for (uint32_t i = 0; i < group_variants.size(); i++) {
		const int v = group_variants[i];
		if (variants_enabled[v] && p_version->variants[v].is_null()) {
			return; // More to come.
		}
	}
	_save_to_cache(p_version, p_group);
	_deko3d_drop_variant_files(p_version, p_group);
}
#endif

void ShaderRD::_compile_variant(uint32_t p_variant, CompileData p_data) {
	uint32_t variant = group_to_variant_map[p_data.group][p_variant];
	if (!variants_enabled[variant]) {
		return; // Variant is disabled, return.
	}

#ifdef DEKO3D_ENABLED
	struct ProgressDone {
		~ProgressDone() { deko3d_shader_progress_done(); }
	} progress_done; // Counts this variant as finished however we leave.
	if (shader_cache_user_dir_valid) {
		const String partial = _variant_cache_file_path(p_data.version, p_data.group, variant);
		if (FileAccess::exists(partial)) {
			Vector<uint8_t> bytes = _deko3d_read_variant_file(partial);
			if (!bytes.is_empty()) {
				RID shader = RD::get_singleton()->shader_create_from_bytecode_with_samplers(bytes, p_data.version->variants[variant], immutable_samplers);
				if (shader.is_valid()) {
					p_data.version->variants.write[variant] = shader;
					p_data.version->variant_data.write[variant] = bytes;
					return;
				}
			}
			DirAccess::remove_absolute(partial); // Unusable: compile it again.
		}
	}
#endif

	// deko3d diagnostic: reaching here on-device means neither the baked pack nor
	// the shader cache had this (shader, group, variant), so it is compiled on the
	// Switch (glslang -> SPIRV-Cross -> uam) and then saved to the shader cache.
	// One line per compile with the time per step, and a running total.
	const uint64_t deko_t0 = OS::get_singleton()->get_ticks_usec();

	Vector<String> variant_stage_sources = _build_variant_stage_sources(variant, p_data);
	Vector<RD::ShaderStageSPIRVData> variant_stages = compile_stages(variant_stage_sources, dynamic_buffers);
	ERR_FAIL_COND(variant_stages.is_empty());
	const uint64_t deko_glslang_usec = OS::get_singleton()->get_ticks_usec() - deko_t0;

	Vector<uint8_t> shader_data = RD::get_singleton()->shader_compile_binary_from_spirv(variant_stages, name + ":" + itos(variant));
#ifdef DEKO3D_ENABLED
	{
		uint64_t cross_usec = 0, uam_usec = 0;
		deko3d_bake_take_timing(cross_usec, uam_usec);
		static SafeNumeric<uint32_t> s_count;
		static SafeNumeric<uint64_t> s_total_ms;
		const uint64_t ms = (OS::get_singleton()->get_ticks_usec() - deko_t0) / 1000;
		const uint32_t n = s_count.increment();
		const uint64_t total = s_total_ms.add(ms);
		print_line(vformat("deko3d MISS #%d: %s group=%d variant=%d ver_sha=%s: %d ms (glslang %d, spirv-cross %d, uam %d) %s; total %.1f s",
				n, name, (int)p_data.group, (int)variant, _version_get_sha1(p_data.version), (int64_t)ms,
				(int64_t)(deko_glslang_usec / 1000), (int64_t)(cross_usec / 1000), (int64_t)(uam_usec / 1000),
				shader_data.is_empty() ? "FAILED" : "ok", total / 1000.0));
	}
#endif
	ERR_FAIL_COND(shader_data.is_empty());

	{
		p_data.version->variants.write[variant] = RD::get_singleton()->shader_create_from_bytecode_with_samplers(shader_data, p_data.version->variants[variant], immutable_samplers);
		p_data.version->variant_data.write[variant] = shader_data;
	}
#ifdef DEKO3D_ENABLED
	if (shader_cache_user_dir_valid) {
		const String partial = _variant_cache_file_path(p_data.version, p_data.group, variant);
		DirAccess::make_dir_recursive_absolute(partial.get_base_dir());
		_deko3d_write_variant_file(partial, shader_data);
	}
#endif
}

Vector<String> ShaderRD::version_build_variant_stage_sources(RID p_version, int p_variant) {
	Version *version = version_owner.get_or_null(p_version);
	ERR_FAIL_NULL_V(version, Vector<String>());

	if (version->dirty) {
		_initialize_version(version);
	}

	CompileData compile_data;
	compile_data.version = version;
	compile_data.group = variant_to_group[p_variant];
	return _build_variant_stage_sources(p_variant, compile_data);
}

RenderingServerTypes::ShaderNativeSourceCode ShaderRD::version_get_native_source_code(RID p_version) {
	Version *version = version_owner.get_or_null(p_version);
	RenderingServerTypes::ShaderNativeSourceCode source_code;
	ERR_FAIL_NULL_V(version, source_code);

	MutexLock lock(*version->mutex);

	source_code.versions.resize(variant_defines.size());

	for (int i = 0; i < source_code.versions.size(); i++) {
		if (pipeline_type == RD::PIPELINE_TYPE_RASTERIZATION) {
			// Vertex stage.

			StringBuilder builder;
			_build_variant_code(builder, i, version, stage_templates[STAGE_TYPE_VERTEX]);

			RenderingServerTypes::ShaderNativeSourceCode::Version::Stage stage;
			stage.name = "vertex";
			stage.code = builder.as_string();

			source_code.versions.write[i].stages.push_back(stage);
		}

		if (pipeline_type == RD::PIPELINE_TYPE_RASTERIZATION) {
			// Fragment stage.

			StringBuilder builder;
			_build_variant_code(builder, i, version, stage_templates[STAGE_TYPE_FRAGMENT]);

			RenderingServerTypes::ShaderNativeSourceCode::Version::Stage stage;
			stage.name = "fragment";
			stage.code = builder.as_string();

			source_code.versions.write[i].stages.push_back(stage);
		}

		if (pipeline_type == RD::PIPELINE_TYPE_COMPUTE) {
			// Compute stage.

			StringBuilder builder;
			_build_variant_code(builder, i, version, stage_templates[STAGE_TYPE_COMPUTE]);

			RenderingServerTypes::ShaderNativeSourceCode::Version::Stage stage;
			stage.name = "compute";
			stage.code = builder.as_string();

			source_code.versions.write[i].stages.push_back(stage);
		}

		if (pipeline_type == RD::PIPELINE_TYPE_RAYTRACING) {
			// Raygen stage.

			StringBuilder builder;
			_build_variant_code(builder, i, version, stage_templates[STAGE_TYPE_RAYGEN]);

			RenderingServerTypes::ShaderNativeSourceCode::Version::Stage stage;
			stage.name = "raygen";
			stage.code = builder.as_string();

			source_code.versions.write[i].stages.push_back(stage);
		}
		if (pipeline_type == RD::PIPELINE_TYPE_RAYTRACING) {
			// Any hit stage.

			StringBuilder builder;
			_build_variant_code(builder, i, version, stage_templates[STAGE_TYPE_ANY_HIT]);

			RenderingServerTypes::ShaderNativeSourceCode::Version::Stage stage;
			stage.name = "any_hit";
			stage.code = builder.as_string();

			source_code.versions.write[i].stages.push_back(stage);
		}
		if (pipeline_type == RD::PIPELINE_TYPE_RAYTRACING) {
			// Closest hit stage.

			StringBuilder builder;
			_build_variant_code(builder, i, version, stage_templates[STAGE_TYPE_CLOSEST_HIT]);

			RenderingServerTypes::ShaderNativeSourceCode::Version::Stage stage;
			stage.name = "closest_hit";
			stage.code = builder.as_string();

			source_code.versions.write[i].stages.push_back(stage);
		}
		if (pipeline_type == RD::PIPELINE_TYPE_RAYTRACING) {
			// Miss stage.

			StringBuilder builder;
			_build_variant_code(builder, i, version, stage_templates[STAGE_TYPE_MISS]);

			RenderingServerTypes::ShaderNativeSourceCode::Version::Stage stage;
			stage.name = "miss";
			stage.code = builder.as_string();

			source_code.versions.write[i].stages.push_back(stage);
		}
		if (pipeline_type == RD::PIPELINE_TYPE_RAYTRACING) {
			// Intersection stage.

			StringBuilder builder;
			_build_variant_code(builder, i, version, stage_templates[STAGE_TYPE_INTERSECTION]);

			RenderingServerTypes::ShaderNativeSourceCode::Version::Stage stage;
			stage.name = "intersection";
			stage.code = builder.as_string();

			source_code.versions.write[i].stages.push_back(stage);
		}
	}

	return source_code;
}

String ShaderRD::version_get_cache_file_relative_path(RID p_version, int p_group, const String &p_api_name) {
	Version *version = version_owner.get_or_null(p_version);
	ERR_FAIL_NULL_V(version, String());

	return _get_cache_file_relative_path(version, p_group, p_api_name);
}

String ShaderRD::_version_get_sha1(Version *p_version) const {
	StringBuilder hash_build;

	hash_build.append("[uniforms]");
	hash_build.append(p_version->uniforms.get_data());
	hash_build.append("[vertex_globals]");
	hash_build.append(p_version->vertex_globals.get_data());
	hash_build.append("[fragment_globals]");
	hash_build.append(p_version->fragment_globals.get_data());
	hash_build.append("[compute_globals]");
	hash_build.append(p_version->compute_globals.get_data());
	hash_build.append("[raygen_globals]");
	hash_build.append(p_version->raygen_globals.get_data());
	hash_build.append("[any_hit_globals]");
	hash_build.append(p_version->any_hit_globals.get_data());
	hash_build.append("[closest_hit_globals]");
	hash_build.append(p_version->closest_hit_globals.get_data());
	hash_build.append("[miss_globals]");
	hash_build.append(p_version->miss_globals.get_data());
	hash_build.append("[intersection_globals]");
	hash_build.append(p_version->intersection_globals.get_data());

	Vector<StringName> code_sections;
	for (const KeyValue<StringName, CharString> &E : p_version->code_sections) {
		code_sections.push_back(E.key);
	}
	code_sections.sort_custom<StringName::AlphCompare>();

	for (int i = 0; i < code_sections.size(); i++) {
		hash_build.append(String("[code:") + String(code_sections[i]) + "]");
		hash_build.append(p_version->code_sections[code_sections[i]].get_data());
	}
	for (int i = 0; i < p_version->custom_defines.size(); i++) {
		hash_build.append("[custom_defines:" + itos(i) + "]");
		hash_build.append(p_version->custom_defines[i].get_data());
	}

	return hash_build.as_string().sha1_text();
}

static const char *shader_file_header = "GDSC";
static const uint32_t cache_file_version = 4;

String ShaderRD::_get_cache_file_relative_path(Version *p_version, int p_group, const String &p_api_name) {
	String sha1 = _version_get_sha1(p_version);
	// TEMP deko3d diagnostic: dump the version-hash inputs for SceneForwardMobile so
	// the bake (Vulkan) and device (deko3d) shas can be diffed to find the divergent
	// define/global. Fires on both sides (bake writes cache paths, device computes
	// them to look them up).
	if (name == String("SceneForwardMobileShaderRD")) {
		static int s_h = 0;
		if (s_h < 60) {
			s_h++;
			String defs;
			for (int i = 0; i < p_version->custom_defines.size(); i++) {
				defs += "|" + String(p_version->custom_defines[i].get_data());
			}
			print_line(vformat("deko3d VERSHA sha=%s group=%d ulen=%d vglen=%d fglen=%d defs=%s",
					sha1, p_group,
					(int)String(p_version->uniforms.get_data()).length(),
					(int)String(p_version->vertex_globals.get_data()).length(),
					(int)String(p_version->fragment_globals.get_data()).length(),
					defs));
		}
	}
	return name.path_join(group_sha256[p_group]).path_join(sha1) + "." + p_api_name + ".cache";
}

String ShaderRD::_get_cache_file_path(Version *p_version, int p_group, const String &p_api_name, bool p_user_dir) {
	const String &shader_cache_dir = p_user_dir ? shader_cache_user_dir : shader_cache_res_dir;
	String relative_path = _get_cache_file_relative_path(p_version, p_group, p_api_name);
	return shader_cache_dir.path_join(relative_path);
}

bool ShaderRD::_load_from_cache(Version *p_version, int p_group) {
	// Diagnosis: DEKO3D_CACHE_SKIP=<ShaderRD name>[,<name>...] recompiles those
	// shaders (e.g. so DEKO3D_BAKE_DUMP writes their GLSL) without invalidating the
	// whole cache. The fresh compile is saved over the cached one as usual.
	{
		const String skip = OS::get_singleton()->get_environment("DEKO3D_CACHE_SKIP");
		if (!skip.is_empty() && skip.split(",").has(name)) {
			return false;
		}
	}
	String api_safe_name = String(RD::get_singleton()->get_device_api_name()).validate_filename().to_lower();
	Ref<FileAccess> f;
	if (shader_cache_user_dir_valid) {
		f = FileAccess::open(_get_cache_file_path(p_version, p_group, api_safe_name, true), FileAccess::READ);
	}

	if (f.is_null() && shader_cache_res_dir_valid) {
		f = FileAccess::open(_get_cache_file_path(p_version, p_group, api_safe_name, false), FileAccess::READ);
	}

	if (f.is_null()) {
		const String &sha1 = _version_get_sha1(p_version);
		print_verbose(vformat("Shader cache miss for %s", name.path_join(group_sha256[p_group]).path_join(sha1)));
		return false;
	}

	char header[5] = { 0, 0, 0, 0, 0 };
	f->get_buffer((uint8_t *)header, 4);
	ERR_FAIL_COND_V(header != String(shader_file_header), false);

	uint32_t file_version = f->get_32();
	if (file_version != cache_file_version) {
		return false; // wrong version
	}

	uint32_t variant_count = f->get_32();

	ERR_FAIL_COND_V(variant_count != (uint32_t)group_to_variant_map[p_group].size(), false); //should not happen but check

	for (uint32_t i = 0; i < variant_count; i++) {
		int variant_id = group_to_variant_map[p_group][i];
		uint32_t variant_size = f->get_32();
		if (!variants_enabled[variant_id]) {
			f->seek(f->get_position() + variant_size);
			continue;
		}
		if (variant_size == 0) {
			// A new variant has been requested, failing the entire load will generate it
			print_verbose(vformat("Shader cache miss for %s due to missing variant %d", name.path_join(group_sha256[p_group]).path_join(_version_get_sha1(p_version)), variant_id));
			return false;
		}
		Vector<uint8_t> variant_bytes;
		variant_bytes.resize(variant_size);

		uint32_t br = f->get_buffer(variant_bytes.ptrw(), variant_size);

		ERR_FAIL_COND_V(br != variant_size, false);

		p_version->variant_data.write[variant_id] = variant_bytes;
	}

	for (uint32_t i = 0; i < variant_count; i++) {
		int variant_id = group_to_variant_map[p_group][i];
		if (!variants_enabled[variant_id]) {
			p_version->variants.write[variant_id] = RID();
			continue;
		}
		print_verbose(vformat("Loading cache for shader %s, variant %d", name, i));
		{
			RID shader = RD::get_singleton()->shader_create_from_bytecode_with_samplers(p_version->variant_data[variant_id], p_version->variants[variant_id], immutable_samplers);
			if (shader.is_null()) {
				for (uint32_t j = 0; j < i; j++) {
					int variant_free_id = group_to_variant_map[p_group][j];
					RD::get_singleton()->free_rid(p_version->variants[variant_free_id]);
				}
				ERR_FAIL_COND_V(shader.is_null(), false);
			}

			p_version->variants.write[variant_id] = shader;
		}
	}

	p_version->valid = true;
	return true;
}

void ShaderRD::_save_to_cache(Version *p_version, int p_group) {
	ERR_FAIL_COND(!shader_cache_user_dir_valid);
	String api_safe_name = String(RD::get_singleton()->get_device_api_name()).validate_filename().to_lower();
	const String &path = _get_cache_file_path(p_version, p_group, api_safe_name, true);
	PackedByteArray shader_cache_bytes = ShaderRD::save_shader_cache_bytes(group_to_variant_map[p_group], p_version->variant_data);
#ifdef DEKO3D_ENABLED
	// [Switch fork] Temp file + rename: never leave a half-written cache file.
	ERR_FAIL_COND(!_deko3d_write_atomic(path, nullptr, 0, shader_cache_bytes));
#else
	Ref<FileAccess> f = FileAccess::open(path, FileAccess::WRITE);
	ERR_FAIL_COND(f.is_null());
	f->store_buffer(shader_cache_bytes);
#endif
}

void ShaderRD::_allocate_placeholders(Version *p_version, int p_group) {
	ERR_FAIL_COND(p_version->variants.is_empty());

	for (uint32_t i = 0; i < group_to_variant_map[p_group].size(); i++) {
		int variant_id = group_to_variant_map[p_group][i];
		RID shader = RD::get_singleton()->shader_create_placeholder();
		{
			p_version->variants.write[variant_id] = shader;
		}
	}
}

// Try to compile all variants for a given group.
// Will skip variants that are disabled.
void ShaderRD::_compile_version_start(Version *p_version, int p_group) {
	if (!group_enabled[p_group]) {
		return;
	}

	p_version->dirty = false;

#if ENABLE_SHADER_CACHE
	if (shader_cache_user_dir_valid || shader_cache_res_dir_valid) {
		if (_load_from_cache(p_version, p_group)) {
			return;
		}
	}
#endif

#ifdef DEKO3D_ENABLED
	if (!p_version->embedded && _deko3d_lazy_enabled()) {
		// Material shader: each variant compiles when it's first asked for
		// (version_get_shader), not all of them now.
		p_version->lazy_groups[p_group] = 1;
		p_version->valid = true;
		return;
	}
#endif

	CompileData compile_data;
	compile_data.version = p_version;
	compile_data.group = p_group;

#ifdef DEKO3D_ENABLED
	{
		uint32_t enabled = 0;
		for (uint32_t i = 0; i < group_to_variant_map[p_group].size(); i++) {
			enabled += variants_enabled[group_to_variant_map[p_group][i]] ? 1 : 0;
		}
		deko3d_shader_progress_queued(enabled);
	}
#endif

	WorkerThreadPool::GroupID group_task = WorkerThreadPool::get_singleton()->add_template_group_task(this, &ShaderRD::_compile_variant, compile_data, group_to_variant_map[p_group].size(), -1, true, SNAME("ShaderCompilation"));
	p_version->group_compilation_tasks.write[p_group] = group_task;
}

void ShaderRD::_compile_version_end(Version *p_version, int p_group) {
	if (p_version->group_compilation_tasks.size() <= p_group || p_version->group_compilation_tasks[p_group] == 0) {
		return;
	}
	WorkerThreadPool::GroupID group_task = p_version->group_compilation_tasks[p_group];
	WorkerThreadPool::get_singleton()->wait_for_group_task_completion(group_task);
	p_version->group_compilation_tasks.write[p_group] = 0;

	bool all_valid = true;

	for (uint32_t i = 0; i < group_to_variant_map[p_group].size(); i++) {
		int variant_id = group_to_variant_map[p_group][i];
		if (!variants_enabled[variant_id]) {
			continue; // Disabled.
		}
		if (p_version->variants[variant_id].is_null()) {
			all_valid = false;
			break;
		}
	}

	if (!all_valid) {
		// Clear versions if they exist.
		for (int i = 0; i < variant_defines.size(); i++) {
			if (!variants_enabled[i] || !group_enabled[variant_defines[i].group]) {
				continue; // Disabled.
			}
			if (!p_version->variants[i].is_null()) {
				RD::get_singleton()->free_rid(p_version->variants[i]);
			}
		}

		p_version->variants.clear();
		p_version->variant_data.clear();
		return;
	}
#if ENABLE_SHADER_CACHE
	else if (shader_cache_user_dir_valid) {
		_save_to_cache(p_version, p_group);
#ifdef DEKO3D_ENABLED
		_deko3d_drop_variant_files(p_version, p_group);
#endif
	}
#endif

	p_version->valid = true;
}

void ShaderRD::_compile_ensure_finished(Version *p_version) {
	// Wait for compilation of existing groups if necessary.
	for (int i = 0; i < group_enabled.size(); i++) {
		_compile_version_end(p_version, i);
	}
}

void ShaderRD::_version_set(Version *p_version, const HashMap<String, String> &p_code, const Vector<String> &p_custom_defines) {
	p_version->code_sections.clear();
	for (const KeyValue<String, String> &E : p_code) {
		p_version->code_sections[StringName(E.key.to_upper())] = E.value.utf8();
	}

	p_version->custom_defines.clear();
	for (const String &custom_define : p_custom_defines) {
		p_version->custom_defines.push_back(custom_define.utf8());
	}

	p_version->dirty = true;
	if (p_version->initialize_needed) {
		_initialize_version(p_version);
		for (int i = 0; i < group_enabled.size(); i++) {
			if (!group_enabled[i]) {
				_allocate_placeholders(p_version, i);
				continue;
			}
			_compile_version_start(p_version, i);
		}
		p_version->initialize_needed = false;
	}
}

void ShaderRD::version_set_code(RID p_version, const HashMap<String, String> &p_code, const String &p_uniforms, const String &p_vertex_globals, const String &p_fragment_globals, const Vector<String> &p_custom_defines) {
	ERR_FAIL_COND(pipeline_type != RD::PIPELINE_TYPE_RASTERIZATION);

	Version *version = version_owner.get_or_null(p_version);
	ERR_FAIL_NULL(version);

	MutexLock lock(*version->mutex);

	_compile_ensure_finished(version);

	version->vertex_globals = p_vertex_globals.utf8();
	version->fragment_globals = p_fragment_globals.utf8();
	version->uniforms = p_uniforms.utf8();

	_version_set(version, p_code, p_custom_defines);
}

void ShaderRD::version_set_compute_code(RID p_version, const HashMap<String, String> &p_code, const String &p_uniforms, const String &p_compute_globals, const Vector<String> &p_custom_defines) {
	ERR_FAIL_COND(pipeline_type != RD::PIPELINE_TYPE_COMPUTE);

	Version *version = version_owner.get_or_null(p_version);
	ERR_FAIL_NULL(version);

	MutexLock lock(*version->mutex);

	_compile_ensure_finished(version);

	version->compute_globals = p_compute_globals.utf8();
	version->uniforms = p_uniforms.utf8();

	_version_set(version, p_code, p_custom_defines);
}

void ShaderRD::version_set_raytracing_code(RID p_version, const HashMap<String, String> &p_code, const String &p_uniforms, const String &p_raygen_globals, const String &p_any_hit_globals, const String &p_closest_hit_globals, const String &p_miss_globals, const String &p_intersection_globals, const Vector<String> &p_custom_defines) {
	ERR_FAIL_COND(pipeline_type != RD::PIPELINE_TYPE_RAYTRACING);

	Version *version = version_owner.get_or_null(p_version);
	ERR_FAIL_NULL(version);

	version->raygen_globals = p_raygen_globals.utf8();
	version->any_hit_globals = p_any_hit_globals.utf8();
	version->closest_hit_globals = p_closest_hit_globals.utf8();
	version->miss_globals = p_miss_globals.utf8();
	version->intersection_globals = p_intersection_globals.utf8();
	version->uniforms = p_uniforms.utf8();

	_version_set(version, p_code, p_custom_defines);
}

bool ShaderRD::version_is_valid(RID p_version) {
	Version *version = version_owner.get_or_null(p_version);
	ERR_FAIL_NULL_V(version, false);

	MutexLock lock(*version->mutex);

	if (version->dirty) {
		_initialize_version(version);
		for (int i = 0; i < group_enabled.size(); i++) {
			if (!group_enabled[i]) {
				_allocate_placeholders(version, i);
				continue;
			}
			_compile_version_start(version, i);
		}
	}

	_compile_ensure_finished(version);

	return version->valid;
}

bool ShaderRD::version_free(RID p_version) {
	if (keep_versions_for_capture && version_owner.owns(p_version)) {
		return true; // Kept for the deko3d capture bake (see keep_versions_for_capture).
	}
	if (version_owner.owns(p_version)) {
		{
			MutexLock lock(versions_mutex);
			version_mutexes.erase(p_version);
		}

		Version *version = version_owner.get_or_null(p_version);
		if (version->embedded) {
			MutexLock lock(shader_versions_embedded_set_mutex);
			shader_versions_embedded_set.erase({ this, p_version });
		}

		version->mutex->lock();
		_clear_version(version);
		version_owner.free(p_version);
		version->mutex->unlock();
		memdelete(version->mutex);
	} else {
		return false;
	}

	return true;
}

void ShaderRD::set_variant_enabled(int p_variant, bool p_enabled) {
	ERR_FAIL_COND(version_owner.get_rid_count() > 0); //versions exist
	ERR_FAIL_INDEX(p_variant, variants_enabled.size());
	variants_enabled.write[p_variant] = p_enabled;
}

bool ShaderRD::is_variant_enabled(int p_variant) const {
	ERR_FAIL_INDEX_V(p_variant, variants_enabled.size(), false);
	return variants_enabled[p_variant];
}

int64_t ShaderRD::get_variant_count() const {
	return variants_enabled.size();
}

int ShaderRD::get_variant_to_group(int p_variant) const {
	return variant_to_group[p_variant];
}

void ShaderRD::enable_group(int p_group) {
	ERR_FAIL_INDEX(p_group, group_enabled.size());

	if (group_enabled[p_group]) {
		// Group already enabled, do nothing.
		return;
	}

	group_enabled.write[p_group] = true;

	// Compile all versions again to include the new group.
	for (const RID &version_rid : version_owner.get_owned_list()) {
		Version *version = version_owner.get_or_null(version_rid);
		version->mutex->lock();
		_compile_version_start(version, p_group);
		version->mutex->unlock();
	}
}

bool ShaderRD::is_group_enabled(int p_group) const {
	return group_enabled[p_group];
}

int64_t ShaderRD::get_group_count() const {
	return group_enabled.size();
}

const LocalVector<int> &ShaderRD::get_group_to_variants(int p_group) const {
	return group_to_variant_map[p_group];
}

const String &ShaderRD::get_name() const {
	return name;
}

const Vector<uint64_t> &ShaderRD::get_dynamic_buffers() const {
	return dynamic_buffers;
}

bool ShaderRD::shader_cache_cleanup_on_start = false;

ShaderRD::ShaderRD() {
	// Do not feel forced to use this, in most cases it makes little to no difference.
	bool use_32_threads = false;
	if (RD::get_singleton()->get_device_vendor_name() == "NVIDIA") {
		use_32_threads = true;
	}
	String base_compute_define_text;
	if (use_32_threads) {
		base_compute_define_text = "\n#define NATIVE_LOCAL_GROUP_SIZE 32\n#define NATIVE_LOCAL_SIZE_2D_X 8\n#define NATIVE_LOCAL_SIZE_2D_Y 4\n";
	} else {
		base_compute_define_text = "\n#define NATIVE_LOCAL_GROUP_SIZE 64\n#define NATIVE_LOCAL_SIZE_2D_X 8\n#define NATIVE_LOCAL_SIZE_2D_Y 8\n";
	}

	base_compute_defines = base_compute_define_text.ascii();
}

void ShaderRD::initialize(const Vector<String> &p_variant_defines, const String &p_general_defines, const Vector<RD::PipelineImmutableSampler> &p_immutable_samplers, const Vector<uint64_t> &p_dynamic_buffers) {
	ERR_FAIL_COND(variant_defines.size());
	ERR_FAIL_COND(p_variant_defines.is_empty());

	general_defines = p_general_defines.utf8();
	immutable_samplers = p_immutable_samplers;
	dynamic_buffers = p_dynamic_buffers;

	// When initialized this way, there is just one group and its always enabled.
	group_to_variant_map.insert(0, LocalVector<int>{});
	group_enabled.push_back(true);

	for (int i = 0; i < p_variant_defines.size(); i++) {
		variant_defines.push_back(VariantDefine(0, p_variant_defines[i], true));
		variants_enabled.push_back(true);
		variant_to_group.push_back(0);
		group_to_variant_map[0].push_back(i);
	}

	if (!shader_cache_user_dir.is_empty() || !shader_cache_res_dir.is_empty()) {
		group_sha256.resize(1);
		_initialize_cache();
	}
}

void ShaderRD::_initialize_cache() {
	shader_cache_user_dir_valid = !shader_cache_user_dir.is_empty();
	shader_cache_res_dir_valid = !shader_cache_res_dir.is_empty();
	if (!shader_cache_user_dir_valid) {
		return;
	}

	for (const KeyValue<int, LocalVector<int>> &E : group_to_variant_map) {
		StringBuilder hash_build;

		hash_build.append("[base_hash]");
		hash_build.append(base_sha256);
		hash_build.append("[general_defines]");
		hash_build.append(general_defines.get_data());
		hash_build.append("[group_id]");
		hash_build.append(itos(E.key));
		for (uint32_t i = 0; i < E.value.size(); i++) {
			hash_build.append("[variant_defines:" + itos(E.value[i]) + "]");
			hash_build.append(variant_defines[E.value[i]].text.get_data());
		}

		for (const uint64_t dyn_buffer : dynamic_buffers) {
			hash_build.append("[dynamic_buffer]");
			hash_build.append(uitos(dyn_buffer));
		}

		group_sha256[E.key] = hash_build.as_string().sha256_text();

		// TEMP DIAGNOSTIC: dump the group-hash inputs so a host bake and the device
		// can be diffed to find cross-driver config mismatches.
		if (name.contains("SceneForwardMobile")) {
			print_line(vformat("[grouphash] %s group %d sha=%s general_defines=<<%s>>", name, E.key, group_sha256[E.key], String(general_defines.get_data()).replace("\n", "\\n")));
		}

		if (!shader_cache_user_dir.is_empty()) {
			// Validate if it's possible to write to all the directories required by in the user directory.
			Ref<DirAccess> d = DirAccess::open(shader_cache_user_dir);
			if (d.is_null()) {
				shader_cache_user_dir_valid = false;
				ERR_FAIL_MSG(vformat("Unable to open shader cache directory at %s.", shader_cache_user_dir));
			}

			if (d->change_dir(name) != OK) {
				Error err = d->make_dir(name);
				if (err != OK) {
					shader_cache_user_dir_valid = false;
					ERR_FAIL_MSG(vformat("Unable to create shader cache directory %s at %s.", name, shader_cache_user_dir));
				}

				d->change_dir(name);
			}

			if (d->change_dir(group_sha256[E.key]) != OK) {
				Error err = d->make_dir(group_sha256[E.key]);
				if (err != OK) {
					shader_cache_user_dir_valid = false;
					ERR_FAIL_MSG(vformat("Unable to create shader cache directory %s/%s at %s.", name, group_sha256[E.key], shader_cache_user_dir));
				}
			}
		}

		print_verbose("Shader '" + name + "' (group " + itos(E.key) + ") SHA256: " + group_sha256[E.key]);
	}
}

// Same as above, but allows specifying shader compilation groups.
void ShaderRD::initialize(const Vector<VariantDefine> &p_variant_defines, const String &p_general_defines, const Vector<RD::PipelineImmutableSampler> &p_immutable_samplers, const Vector<uint64_t> &p_dynamic_buffers) {
	ERR_FAIL_COND(variant_defines.size());
	ERR_FAIL_COND(p_variant_defines.is_empty());

	general_defines = p_general_defines.utf8();
	immutable_samplers = p_immutable_samplers;
	dynamic_buffers = p_dynamic_buffers;

	int max_group_id = 0;

	for (int i = 0; i < p_variant_defines.size(); i++) {
		// Fill variant array.
		variant_defines.push_back(p_variant_defines[i]);
		variants_enabled.push_back(true);
		variant_to_group.push_back(p_variant_defines[i].group);

		// Map variant array index to group id, so we can iterate over groups later.
		if (!group_to_variant_map.has(p_variant_defines[i].group)) {
			group_to_variant_map.insert(p_variant_defines[i].group, LocalVector<int>{});
		}
		group_to_variant_map[p_variant_defines[i].group].push_back(i);

		// Track max size.
		if (p_variant_defines[i].group > max_group_id) {
			max_group_id = p_variant_defines[i].group;
		}
	}

	// Set all to groups to false, then enable those that should be default.
	group_enabled.resize_initialized(max_group_id + 1);
	bool *enabled_ptr = group_enabled.ptrw();
	for (int i = 0; i < p_variant_defines.size(); i++) {
		if (p_variant_defines[i].default_enabled) {
			enabled_ptr[p_variant_defines[i].group] = true;
		}
	}

	if (!shader_cache_user_dir.is_empty()) {
		group_sha256.resize(max_group_id + 1);
		_initialize_cache();
	}
}

void ShaderRD::shaders_embedded_set_lock() {
	shader_versions_embedded_set_mutex.lock();
}

const ShaderRD::ShaderVersionPairSet &ShaderRD::shaders_embedded_set_get() {
	return shader_versions_embedded_set;
}

void ShaderRD::shaders_embedded_set_unlock() {
	shader_versions_embedded_set_mutex.unlock();
}

void ShaderRD::set_shader_cache_user_dir(const String &p_dir) {
	shader_cache_user_dir = p_dir;
}

const String &ShaderRD::get_shader_cache_user_dir() {
	return shader_cache_user_dir;
}

void ShaderRD::set_shader_cache_res_dir(const String &p_dir) {
	shader_cache_res_dir = p_dir;
}

const String &ShaderRD::get_shader_cache_res_dir() {
	return shader_cache_res_dir;
}

void ShaderRD::set_shader_cache_save_compressed(bool p_enable) {
	shader_cache_save_compressed = p_enable;
}

void ShaderRD::set_shader_cache_save_compressed_zstd(bool p_enable) {
	shader_cache_save_compressed_zstd = p_enable;
}

void ShaderRD::set_shader_cache_save_debug(bool p_enable) {
	shader_cache_save_debug = p_enable;
}

Vector<RD::ShaderStageSPIRVData> ShaderRD::compile_stages(const Vector<String> &p_stage_sources, const Vector<uint64_t> &p_dynamic_buffers) {
	RD::ShaderStageSPIRVData stage;
	Vector<RD::ShaderStageSPIRVData> stages;
	String error;
	RD::ShaderStage compilation_failed_stage = RD::SHADER_STAGE_MAX;
	bool compilation_failed = false;
	for (int64_t i = 0; i < p_stage_sources.size() && !compilation_failed; i++) {
		if (p_stage_sources[i].is_empty()) {
			continue;
		}

		stage.spirv = RD::get_singleton()->shader_compile_spirv_from_source(RD::ShaderStage(i), p_stage_sources[i], RD::SHADER_LANGUAGE_GLSL, &error);
		stage.dynamic_buffers = p_dynamic_buffers;
		stage.shader_stage = RD::ShaderStage(i);
		if (!stage.spirv.is_empty()) {
			stages.push_back(stage);

		} else {
			compilation_failed_stage = RD::ShaderStage(i);
			compilation_failed = true;
		}
	}

	if (compilation_failed) {
		ERR_PRINT("Error compiling " + String(compilation_failed_stage == RD::SHADER_STAGE_COMPUTE ? "Compute " : (compilation_failed_stage == RD::SHADER_STAGE_VERTEX ? "Vertex" : "Fragment")) + " shader.");
		ERR_PRINT(error);

#ifdef DEBUG_ENABLED
		ERR_PRINT("code:\n" + p_stage_sources[compilation_failed_stage].get_with_code_lines());
#endif

		return Vector<RD::ShaderStageSPIRVData>();
	} else {
		return stages;
	}
}

PackedByteArray ShaderRD::save_shader_cache_bytes(const LocalVector<int> &p_variants, const Vector<Vector<uint8_t>> &p_variant_data) {
	uint32_t variant_count = p_variants.size();
	PackedByteArray bytes;
	int64_t total_size = 0;
	total_size += 4 + sizeof(uint32_t) * 2;
	for (uint32_t i = 0; i < variant_count; i++) {
		total_size += sizeof(uint32_t) + p_variant_data[p_variants[i]].size();
	}

	bytes.resize(total_size);

	uint8_t *bytes_ptr = bytes.ptrw();
	memcpy(bytes_ptr, shader_file_header, 4);
	bytes_ptr += 4;

	*(uint32_t *)(bytes_ptr) = cache_file_version;
	bytes_ptr += sizeof(uint32_t);

	*(uint32_t *)(bytes_ptr) = variant_count;
	bytes_ptr += sizeof(uint32_t);

	for (uint32_t i = 0; i < variant_count; i++) {
		int variant_id = p_variants[i];
		*(uint32_t *)(bytes_ptr) = uint32_t(p_variant_data[variant_id].size());
		bytes_ptr += sizeof(uint32_t);

		memcpy(bytes_ptr, p_variant_data[variant_id].ptr(), p_variant_data[variant_id].size());
		bytes_ptr += p_variant_data[variant_id].size();
	}

	DEV_ASSERT((bytes.ptrw() + bytes.size()) == bytes_ptr);
	return bytes;
}

String ShaderRD::shader_cache_user_dir;
String ShaderRD::shader_cache_res_dir;
bool ShaderRD::shader_cache_save_compressed = true;
bool ShaderRD::shader_cache_save_compressed_zstd = true;
bool ShaderRD::shader_cache_save_debug = true;

ShaderRD::~ShaderRD() {
	LocalVector<RID> remaining = version_owner.get_owned_list();
	if (remaining.size()) {
		ERR_PRINT(itos(remaining.size()) + " shaders of type " + name + " were never freed");
		for (const RID &version_rid : remaining) {
			version_free(version_rid);
		}
	}
}
