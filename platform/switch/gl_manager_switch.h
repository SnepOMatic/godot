/**************************************************************************/
/*  gl_manager_switch.h                                                   */
/*  EGL context over switch-mesa/nouveau, ported from the 3.x port's      */
/*  ContextGLSwitchEGL. Standalone on purpose: the shared EGLManager      */
/*  assumes eglGetPlatformDisplay platforms; so lets use                  */
/*  eglGetDisplay(EGL_DEFAULT_DISPLAY) + nwindowGetDefault().             */
/**************************************************************************/

#pragma once

#ifdef GLES3_ENABLED

#include "core/error/error_list.h"

#include <EGL/egl.h>

class GLManagerSwitch {
	EGLDisplay display = EGL_NO_DISPLAY;
	EGLContext context = EGL_NO_CONTEXT;
	EGLSurface surface = EGL_NO_SURFACE;

public:
	Error initialize();
	void cleanup();

	void make_current();
	void release_current();
	void swap_buffers();

	void set_use_vsync(bool p_use);

	GLManagerSwitch() {}
	~GLManagerSwitch() { cleanup(); }
};

#endif // GLES3_ENABLED
