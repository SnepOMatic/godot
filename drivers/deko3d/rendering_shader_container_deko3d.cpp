/**************************************************************************/
/*  rendering_shader_container_deko3d.cpp                                 */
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

#if defined(DEKO3D_ENABLED) || defined(DEKO3D_SHADER_BAKER)

#include "rendering_shader_container_deko3d.h"

uint32_t RenderingShaderContainerDeko3d::_format() const {
	return DEKO3D_SHADER_CONTAINER_FORMAT;
}

uint32_t RenderingShaderContainerDeko3d::_format_version() const {
	return 1;
}

bool RenderingShaderContainerDeko3d::_set_code_from_spirv(const ReflectShader &p_shader) {
#if defined(DEKO3D_SHADER_BAKER) || defined(DEKO3D_RUNTIME_SHADER_COMPILE)
	// SPIR-V -> GLSL (SPIRV-Cross) -> DKSH (uam). Host bake tool: the uam
	// executable. Device: uam linked in, used for shader variants missing from the
	// game's .dksh pack. See rendering_shader_container_deko3d_baker.cpp.
	return _bake_code_from_spirv(p_shader);
#else
	// On device, deko3d cannot compile shaders. They must be baked offline into a
	// .god with the desktop tool; the container is only deserialized here.
	ERR_PRINT_ONCE("deko3d: on-device shader compilation is not supported. Bake the game into a .god with the desktop tool.");
	return false;
#endif
}

Ref<RenderingShaderContainer> RenderingShaderContainerFormatDeko3d::create_container() const {
	return memnew(RenderingShaderContainerDeko3d);
}

RenderingShaderContainerFormatDeko3d::ShaderLanguageVersion RenderingShaderContainerFormatDeko3d::get_shader_language_version() const {
	// Used as glslang's Vulkan client version when shaders are compiled on device
	// (compile_glslang_shader always targets the Vulkan client: Godot's RD shaders use
	// sets/push constants). Match the Vulkan driver the host bake tool runs on, so
	// on-device SPIR-V is identical to the baked path's input.
	return SHADER_LANGUAGE_VULKAN_VERSION_1_1;
}

RenderingShaderContainerFormatDeko3d::ShaderSpirvVersion RenderingShaderContainerFormatDeko3d::get_shader_spirv_version() const {
	return SHADER_SPIRV_VERSION_1_4; // Same as the Vulkan driver (host bake input).
}

#endif // DEKO3D_ENABLED || DEKO3D_SHADER_BAKER
