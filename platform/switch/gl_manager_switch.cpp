/**************************************************************************/
/*  gl_manager_switch.cpp                                                 */
/**************************************************************************/

#include "gl_manager_switch.h"

#ifdef GLES3_ENABLED

#include "core/string/print_string.h"
#include "core/variant/variant.h"

#include <stdio.h>
#include "switch_wrapper.h"

Error GLManagerSwitch::initialize() {
	display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	if (display == EGL_NO_DISPLAY) {
		ERR_PRINT(vformat("Switch EGL: could not connect to display, error 0x%x.", eglGetError()));
		return ERR_UNCONFIGURED;
	}

	if (!eglInitialize(display, nullptr, nullptr)) {
		ERR_PRINT(vformat("Switch EGL: eglInitialize failed, error 0x%x.", eglGetError()));
		display = EGL_NO_DISPLAY;
		return ERR_UNCONFIGURED;
	}

	if (!eglBindAPI(EGL_OPENGL_ES_API)) {
		ERR_PRINT(vformat("Switch EGL: eglBindAPI failed, error 0x%x.", eglGetError()));
		cleanup();
		return ERR_UNCONFIGURED;
	}

	EGLConfig config;
	EGLint num_configs = 0;
	static const EGLint attribute_list[] = {
		EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
		EGL_RED_SIZE, 8,
		EGL_GREEN_SIZE, 8,
		EGL_BLUE_SIZE, 8,
		EGL_ALPHA_SIZE, 8,
		EGL_DEPTH_SIZE, 24,
		EGL_STENCIL_SIZE, 8,
		EGL_NONE
	};
	eglChooseConfig(display, attribute_list, &config, 1, &num_configs);
	if (num_configs == 0) {
		ERR_PRINT(vformat("Switch EGL: no matching framebuffer config, error 0x%x.", eglGetError()));
		cleanup();
		return ERR_UNCONFIGURED;
	}

	surface = eglCreateWindowSurface(display, config, (EGLNativeWindowType)nwindowGetDefault(), nullptr);
	if (surface == EGL_NO_SURFACE) {
		ERR_PRINT(vformat("Switch EGL: surface creation failed, error 0x%x.", eglGetError()));
		cleanup();
		return ERR_UNCONFIGURED;
	}

	static const EGLint context_attribute_list[] = {
		EGL_CONTEXT_CLIENT_VERSION, 3,
		EGL_NONE
	};
	context = eglCreateContext(display, config, EGL_NO_CONTEXT, context_attribute_list);
	if (context == EGL_NO_CONTEXT) {
		ERR_PRINT(vformat("Switch EGL: context creation failed, error 0x%x.", eglGetError()));
		cleanup();
		return ERR_UNCONFIGURED;
	}

	if (!eglMakeCurrent(display, surface, surface, context)) {
		ERR_PRINT(vformat("Switch EGL: eglMakeCurrent failed, error 0x%x.", eglGetError()));
		cleanup();
		return ERR_UNCONFIGURED;
	}

	print_verbose("Switch EGL: GLES3 context ready.");
	return OK;
}

void GLManagerSwitch::cleanup() {
	if (display != EGL_NO_DISPLAY) {
		eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
		if (context != EGL_NO_CONTEXT) {
			eglDestroyContext(display, context);
			context = EGL_NO_CONTEXT;
		}
		if (surface != EGL_NO_SURFACE) {
			eglDestroySurface(display, surface);
			surface = EGL_NO_SURFACE;
		}
		eglTerminate(display);
		display = EGL_NO_DISPLAY;
	}
}

void GLManagerSwitch::make_current() {
	eglMakeCurrent(display, surface, surface, context);
}

void GLManagerSwitch::release_current() {
	eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
}

void GLManagerSwitch::swap_buffers() {
	eglSwapBuffers(display, surface);
}

void GLManagerSwitch::set_use_vsync(bool p_use) {
	if (display != EGL_NO_DISPLAY) {
		eglSwapInterval(display, p_use ? 1 : 0);
	}
}

#endif // GLES3_ENABLED
