/**************************************************************************/
/*  deko3d_shader_bake.h                                                  */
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

#ifdef DEKO3D_SHADER_BAKER

#include "core/error/error_list.h"
#include "core/string/ustring.h"

// Headless deko3d shader bake (host tool). Enumerates the currently-registered
// embedded RD shaders, bakes each variant into a DKSH-bearing container
// (SPIR-V -> GLSL -> uam), and writes a Godot pack ("<name>.dksh") whose files
// live under res://.godot/shader_cache so the on-device engine loads them via
// the normal read-only shader cache path.
//
// Requires an RD renderer to be initialized first (so the embedded shaders
// exist). Baking the game's own material shaders additionally requires loading
// its resources; this first cut covers the built-in/embedded set.
Error deko3d_bake_shaders(const String &p_output_pck);

#endif // DEKO3D_SHADER_BAKER
