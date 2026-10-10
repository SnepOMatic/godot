/**************************************************************************/
/*  rendering_shader_container_deko3d.h                                   */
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

#pragma once

// Available in the on-device driver build (DEKO3D_ENABLED) and in the host-side
// shader bake tool (DEKO3D_SHADER_BAKER), which needs the container + format to
// transpile/bake without the device driver.
#if defined(DEKO3D_ENABLED) || defined(DEKO3D_SHADER_BAKER)

#include "servers/rendering/rendering_shader_container.h"

// SCAFFOLD ONLY.
//
// deko3d does not consume SPIR-V. The Tegra X1 (Maxwell/GM20B) accepts either
// DKSH modules produced by uam (devkitPro's deko shader compiler) or raw GPU
// assembly. A real backend would either:
//   (a) transpile the SPIR-V that RenderingDevice hands us to GLSL via
//       SPIRV-Cross, then invoke uam at build time and ship .dksh modules, or
//   (b) integrate a SPIR-V -> NV assembly path.
// Neither is implemented yet. This container is the minimum needed to satisfy
// RenderingDeviceDriver::get_shader_container_format().

#define DEKO3D_SHADER_CONTAINER_FORMAT 0x334B4544 // "DEK3"

class RenderingShaderContainerDeko3d : public RenderingShaderContainer {
	GDSOFTCLASS(RenderingShaderContainerDeko3d, RenderingShaderContainer);

protected:
	virtual uint32_t _format() const override;
	virtual uint32_t _format_version() const override;
	virtual bool _set_code_from_spirv(const ReflectShader &p_shader) override;

#if defined(DEKO3D_SHADER_BAKER) || defined(DEKO3D_RUNTIME_SHADER_COMPILE)
	// SPIR-V -> GLSL (SPIRV-Cross) -> DKSH (uam). Defined in
	// rendering_shader_container_deko3d_baker.cpp (host bake tool, or on device).
	bool _bake_code_from_spirv(const ReflectShader &p_shader);
#endif
};

class RenderingShaderContainerFormatDeko3d : public RenderingShaderContainerFormat {
public:
	virtual Ref<RenderingShaderContainer> create_container() const override;
	virtual ShaderLanguageVersion get_shader_language_version() const override;
	virtual ShaderSpirvVersion get_shader_spirv_version() const override;

	RenderingShaderContainerFormatDeko3d() = default;
	virtual ~RenderingShaderContainerFormatDeko3d() = default;
};

#endif // DEKO3D_ENABLED || DEKO3D_SHADER_BAKER
