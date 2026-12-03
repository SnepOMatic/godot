/**************************************************************************/
/*  rendering_context_driver_deko3d.cpp                                   */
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

#ifdef DEKO3D_ENABLED

#include "rendering_context_driver_deko3d.h"

#include "rendering_device_driver_deko3d.h"

#include "core/string/print_string.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

RenderingContextDriverDeko3d::RenderingContextDriverDeko3d() {
	device_info.name = "NVIDIA Tegra X1 (deko3d)";
	device_info.vendor = Vendor::VENDOR_NVIDIA;
	device_info.type = DEVICE_TYPE_INTEGRATED_GPU;
}

RenderingContextDriverDeko3d::~RenderingContextDriverDeko3d() {
	if (device) {
		device.destroy();
	}
}

// deko3d reports API misuse and GPU faults through this callback. Without one it
// aborts the process silently, so log every report straight to the SD card (unbuffered,
// survives the process dying) and to stderr.
static void _deko3d_debug_callback(void *p_userdata, const char *p_context, DkResult p_result, const char *p_message) {
	// Warnings (debug library, deko3d_debug=yes) can repeat every frame: keep the first ones.
	static int s_warnings = 0;
	if (p_result == DkResult_Success && ++s_warnings > 100) {
		return;
	}
	FILE *f = fopen("sdmc:/godot/deko3d_errors.txt", "a");
	if (f) {
		fprintf(f, "deko3d error: context=%s result=%d msg=%s\n", p_context ? p_context : "(null)", (int)p_result, p_message ? p_message : "(null)");
		// GPU page fault: identify which driver allocation (live or recently freed)
		// contains the faulting address.
		if (p_message && strncmp(p_message, "  Address: 0x", 13) == 0) {
			deko3d_describe_gpu_address(strtoull(p_message + 13, nullptr, 16), f);
		}
		fclose(f);
	}
	fprintf(stderr, "deko3d error: context=%s result=%d msg=%s\n", p_context ? p_context : "(null)", (int)p_result, p_message ? p_message : "(null)");
	fflush(stderr);
}

Error RenderingContextDriverDeko3d::initialize() {
	// Bring up the single Tegra device. deko3d's C++ maker throws via the error
	// callback rather than returning; keep this defensive for the scaffold.
	// NOTE: deko3d 0.5.0 (installed) has no YAxisPointsDown device flag (added in a
	// later version), so Y orientation is handled at the viewport level instead.
	device = dk::DeviceMaker{}.setCbDebug(_deko3d_debug_callback).create();
	if (!device) {
		ERR_PRINT("deko3d: dk::DeviceMaker::create() returned a null device.");
		return ERR_CANT_CREATE;
	}
	print_verbose("deko3d: device created.");
	return OK;
}

const RenderingContextDriver::Device &RenderingContextDriverDeko3d::device_get(uint32_t p_device_index) const {
	DEV_ASSERT(p_device_index == 0);
	return device_info;
}

uint32_t RenderingContextDriverDeko3d::device_get_count() const {
	return 1;
}

bool RenderingContextDriverDeko3d::device_supports_present(uint32_t p_device_index, SurfaceID p_surface) const {
	return p_device_index == 0;
}

RenderingDeviceDriver *RenderingContextDriverDeko3d::driver_create() {
	return memnew(RenderingDeviceDriverDeko3d(this));
}

void RenderingContextDriverDeko3d::driver_free(RenderingDeviceDriver *p_driver) {
	memdelete(p_driver);
}

RenderingContextDriver::SurfaceID RenderingContextDriverDeko3d::surface_create(const void *p_platform_data) {
	const WindowPlatformData *wpd = static_cast<const WindowPlatformData *>(p_platform_data);
	ERR_FAIL_NULL_V(wpd, SurfaceID());

	Surface *surface = memnew(Surface);
	surface->nwindow = wpd->nwindow;
	return SurfaceID(surface);
}

void RenderingContextDriverDeko3d::surface_set_size(SurfaceID p_surface, uint32_t p_width, uint32_t p_height) {
	Surface *surface = (Surface *)p_surface;
	ERR_FAIL_NULL(surface);
	if (surface->width != p_width || surface->height != p_height) {
		surface->width = p_width;
		surface->height = p_height;
		surface->needs_resize = true;
	}
}

void RenderingContextDriverDeko3d::surface_set_vsync_mode(SurfaceID p_surface, DisplayServerEnums::VSyncMode p_vsync_mode) {
	Surface *surface = (Surface *)p_surface;
	ERR_FAIL_NULL(surface);
	surface->vsync_mode = p_vsync_mode;
	surface->needs_resize = true;
}

DisplayServerEnums::VSyncMode RenderingContextDriverDeko3d::surface_get_vsync_mode(SurfaceID p_surface) const {
	Surface *surface = (Surface *)p_surface;
	ERR_FAIL_NULL_V(surface, DisplayServerEnums::VSYNC_ENABLED);
	return surface->vsync_mode;
}

// The Switch compositor does not expose an HDR output surface path through
// deko3d; report HDR as unavailable and ignore setters.
void RenderingContextDriverDeko3d::surface_set_hdr_output_enabled(SurfaceID p_surface, bool p_enabled) {}
bool RenderingContextDriverDeko3d::surface_get_hdr_output_enabled(SurfaceID p_surface) const { return false; }
void RenderingContextDriverDeko3d::surface_set_hdr_output_reference_luminance(SurfaceID p_surface, float p_reference_luminance) {}
float RenderingContextDriverDeko3d::surface_get_hdr_output_reference_luminance(SurfaceID p_surface) const { return 0.0f; }
void RenderingContextDriverDeko3d::surface_set_hdr_output_max_luminance(SurfaceID p_surface, float p_max_luminance) {}
float RenderingContextDriverDeko3d::surface_get_hdr_output_max_luminance(SurfaceID p_surface) const { return 0.0f; }
void RenderingContextDriverDeko3d::surface_set_hdr_output_linear_luminance_scale(SurfaceID p_surface, float p_linear_luminance_scale) {}
float RenderingContextDriverDeko3d::surface_get_hdr_output_linear_luminance_scale(SurfaceID p_surface) const { return 0.0f; }
float RenderingContextDriverDeko3d::surface_get_hdr_output_max_value(SurfaceID p_surface) const { return 1.0f; }

uint32_t RenderingContextDriverDeko3d::surface_get_width(SurfaceID p_surface) const {
	Surface *surface = (Surface *)p_surface;
	ERR_FAIL_NULL_V(surface, 0);
	return surface->width;
}

uint32_t RenderingContextDriverDeko3d::surface_get_height(SurfaceID p_surface) const {
	Surface *surface = (Surface *)p_surface;
	ERR_FAIL_NULL_V(surface, 0);
	return surface->height;
}

void RenderingContextDriverDeko3d::surface_set_needs_resize(SurfaceID p_surface, bool p_needs_resize) {
	Surface *surface = (Surface *)p_surface;
	ERR_FAIL_NULL(surface);
	surface->needs_resize = p_needs_resize;
}

bool RenderingContextDriverDeko3d::surface_get_needs_resize(SurfaceID p_surface) const {
	Surface *surface = (Surface *)p_surface;
	ERR_FAIL_NULL_V(surface, false);
	return surface->needs_resize;
}

void RenderingContextDriverDeko3d::surface_destroy(SurfaceID p_surface) {
	Surface *surface = (Surface *)p_surface;
	ERR_FAIL_NULL(surface);
	memdelete(surface);
}

bool RenderingContextDriverDeko3d::is_debug_utils_enabled() const {
	// Debug labels name the passes in the DEKO3D_PROFILE>=2 GPU pass timing;
	// otherwise off (Godot skips recording them).
	static int enabled = -1;
	if (enabled < 0) {
		const char *e = getenv("DEKO3D_PROFILE");
		enabled = (e && atoi(e) >= 2) ? 1 : 0;
	}
	return enabled != 0;
}

#endif // DEKO3D_ENABLED
