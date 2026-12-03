/**************************************************************************/
/*  display_server_switch.cpp                                             */
/**************************************************************************/

#include "display_server_switch.h"

#include "core/config/project_settings.h"
#include "core/os/os.h"

#include <stdio.h>
#include "main/performance.h"
#include "os_switch.h"
#include "switch_clocks.h"
#include "switch_keymap.h"
#include "servers/display/native_menu.h"
#include "servers/rendering/rendering_server.h"

#ifdef GLES3_ENABLED
#include "drivers/gles3/rasterizer_gles3.h"
#endif

#ifdef RD_ENABLED
#include "servers/rendering/renderer_rd/renderer_compositor_rd.h"
#endif

#ifdef DEKO3D_ENABLED
#include "drivers/deko3d/rendering_context_driver_deko3d.h"
#endif

static ObjectID window_attached_instance_id;

Vector<String> DisplayServerSwitch::get_rendering_drivers_func() {
	Vector<String> drivers;
#ifdef GLES3_ENABLED
	drivers.push_back("opengl3");
#endif
#ifdef DEKO3D_ENABLED
	// Advertised so the selection path exists. The driver is a scaffold and does
	// not render yet; the constructor falls back to opengl3 for now.
	drivers.push_back("deko3d");
#endif
	return drivers;
}

DisplayServer *DisplayServerSwitch::create_func(const String &p_rendering_driver, DisplayServerEnums::WindowMode p_mode, DisplayServerEnums::VSyncMode p_vsync_mode, uint32_t p_flags, const Vector2i *p_position, const Vector2i &p_resolution, int p_screen, DisplayServerEnums::Context p_context, int64_t p_parent_window, Error &r_error) {
	DisplayServer *ds = memnew(DisplayServerSwitch(p_rendering_driver, p_mode, p_vsync_mode, p_flags, p_resolution, r_error));
	if (r_error != OK) {
		memdelete(ds);
		ERR_FAIL_V_MSG(nullptr, "Can't create the Switch display server.");
	}
	return ds;
}

void DisplayServerSwitch::register_switch_driver() {
	register_create_function("switch", create_func, get_rendering_drivers_func);
}

void DisplayServerSwitch::_dispatch_input_events(const Ref<InputEvent> &p_event) {
	static_cast<DisplayServerSwitch *>(get_singleton())->_dispatch_input_event(p_event);
}

void DisplayServerSwitch::_dispatch_input_event(const Ref<InputEvent> &p_event) {
	if (input_event_callback.is_valid()) {
		input_event_callback.call(p_event);
	}
}

bool DisplayServerSwitch::has_feature(DisplayServerEnums::Feature p_feature) const {
	switch (p_feature) {
		case DisplayServerEnums::FEATURE_TOUCHSCREEN:
			return true;
		default:
			return false;
	}
}

Vector<DisplayServerEnums::WindowID> DisplayServerSwitch::get_window_list() const {
	Vector<DisplayServerEnums::WindowID> list;
	list.push_back(DisplayServerEnums::MAIN_WINDOW_ID);
	return list;
}

void DisplayServerSwitch::window_attach_instance_id(ObjectID p_instance, DisplayServerEnums::WindowID p_window) {
	window_attached_instance_id = p_instance;
}

ObjectID DisplayServerSwitch::window_get_attached_instance_id(DisplayServerEnums::WindowID p_window) const {
	return window_attached_instance_id;
}

void DisplayServerSwitch::window_set_vsync_mode(DisplayServerEnums::VSyncMode p_vsync_mode, DisplayServerEnums::WindowID p_window) {
#ifdef GLES3_ENABLED
	if (gl_manager) {
		gl_manager->set_use_vsync(p_vsync_mode != DisplayServerEnums::VSYNC_DISABLED);
	}
#endif
#ifdef RD_ENABLED
	if (rendering_context) {
		rendering_context->window_set_vsync_mode(p_window, p_vsync_mode);
	}
#endif
}

DisplayServerEnums::VSyncMode DisplayServerSwitch::window_get_vsync_mode(DisplayServerEnums::WindowID p_window) const {
#ifdef RD_ENABLED
	if (rendering_context) {
		return rendering_context->window_get_vsync_mode(p_window);
	}
#endif
	return DisplayServerEnums::VSYNC_ENABLED;
}

int64_t DisplayServerSwitch::window_get_native_handle(DisplayServerEnums::HandleType p_handle_type, DisplayServerEnums::WindowID p_window) const {
	switch (p_handle_type) {
		case DisplayServerEnums::WINDOW_HANDLE:
			return (int64_t)(uintptr_t)nwindowGetDefault();
		default:
			return 0;
	}
}

void DisplayServerSwitch::_process_touch() {
	HidTouchScreenState state = {};
	if (!hidGetTouchScreenStates(&state, 1)) {
		return;
	}

	Input *input = Input::get_singleton();

	// Presses and drags.
	for (s32 i = 0; i < state.count; i++) {
		const HidTouchState &touch = state.touches[i];
		Vector2 pos(touch.x, touch.y);

		bool was_down = false;
		Vector2 old_pos;
		for (s32 j = 0; j < last_touch_state.count; j++) {
			if (last_touch_state.touches[j].finger_id == touch.finger_id) {
				was_down = true;
				old_pos = Vector2(last_touch_state.touches[j].x, last_touch_state.touches[j].y);
				break;
			}
		}

		if (!was_down) {
			Ref<InputEventScreenTouch> ev;
			ev.instantiate();
			ev->set_index(touch.finger_id);
			ev->set_position(pos);
			ev->set_pressed(true);
			input->parse_input_event(ev);
		} else if (old_pos != pos) {
			Ref<InputEventScreenDrag> ev;
			ev.instantiate();
			ev->set_index(touch.finger_id);
			ev->set_position(pos);
			ev->set_relative(pos - old_pos);
			input->parse_input_event(ev);
		}
	}

	// Releases.
	for (s32 j = 0; j < last_touch_state.count; j++) {
		const HidTouchState &old_touch = last_touch_state.touches[j];
		bool still_down = false;
		for (s32 i = 0; i < state.count; i++) {
			if (state.touches[i].finger_id == old_touch.finger_id) {
				still_down = true;
				break;
			}
		}
		if (!still_down) {
			Ref<InputEventScreenTouch> ev;
			ev.instantiate();
			ev->set_index(old_touch.finger_id);
			ev->set_position(Vector2(old_touch.x, old_touch.y));
			ev->set_pressed(false);
			input->parse_input_event(ev);
		}
	}

	last_touch_state = state;
}

Point2i DisplayServerSwitch::mouse_get_position() const {
	return switch_keymap_mouse_position();
}

BitField<MouseButtonMask> DisplayServerSwitch::mouse_get_button_state() const {
	return switch_keymap_mouse_buttons();
}

void DisplayServerSwitch::process_events() {
	if (joypad) {
		joypad->process();
	}
	_process_touch();
	Input::get_singleton()->flush_buffered_events();

	// If boost clocks were requested, re-apply them when the console
	// docks/undocks (the OS resets clocks on mode transitions).
	static int last_mode = -1;
	int mode = appletGetOperationMode();
	if (mode != last_mode) {
		if (last_mode != -1 && switch_clocks_boost_enabled()) {
			switch_clocks_apply(mode == AppletOperationMode_Console);
		}
		last_mode = mode;
	}
	// Boost lost on sleep/resume, auto-sleep during long shader compiles.
	switch_clocks_poll(mode == AppletOperationMode_Console);

	// --switch-perf: periodic frame-cost breakdown for diagnosing whether a
	// game is limited by scripts, physics, or rendering submission.
	OS_Switch *os = static_cast<OS_Switch *>(OS::get_singleton());
	if (os->perf_logging) {
		static uint64_t last_report = 0;
		uint64_t now = OS::get_singleton()->get_ticks_usec();
		if (now - last_report > 5000000) {
			last_report = now;
			Performance *perf = Performance::get_singleton();
			printf("[perf] gpu %u MHz | process %.1f ms | physics %.1f ms | draw calls %d | objects %d | nodes %d | active 3D bodies %d | video mem %.1f MB\n",
					switch_clocks_get_gpu_mhz(),
					perf->get_monitor(Performance::TIME_PROCESS) * 1000.0,
					perf->get_monitor(Performance::TIME_PHYSICS_PROCESS) * 1000.0,
					(int)RenderingServer::get_singleton()->get_rendering_info(RenderingServerEnums::RENDERING_INFO_TOTAL_DRAW_CALLS_IN_FRAME),
					(int)perf->get_monitor(Performance::OBJECT_COUNT),
					(int)perf->get_monitor(Performance::OBJECT_NODE_COUNT),
					(int)perf->get_monitor(Performance::PHYSICS_3D_ACTIVE_OBJECTS),
					perf->get_monitor(Performance::RENDER_VIDEO_MEM_USED) / 1048576.0);
			fflush(stdout);
		}
	}
}

void DisplayServerSwitch::release_rendering_thread() {
#ifdef GLES3_ENABLED
	if (gl_manager) {
		gl_manager->release_current();
	}
#endif
}

void DisplayServerSwitch::swap_buffers() {
#ifdef GLES3_ENABLED
	if (gl_manager) {
		gl_manager->swap_buffers();
	}
#endif
}

DisplayServerSwitch::DisplayServerSwitch(const String &p_rendering_driver, DisplayServerEnums::WindowMode p_mode, DisplayServerEnums::VSyncMode p_vsync_mode, uint32_t p_flags, const Vector2i &p_resolution, Error &r_error) {
	r_error = ERR_UNAVAILABLE;

	native_menu = memnew(NativeMenu);

	String rendering_driver = p_rendering_driver;

#ifdef DEKO3D_ENABLED
	// deko3d RenderingDevice bring-up. This path is still incomplete (no shader
	// pipeline yet), so RenderingDevice::initialize() gets through the
	// device/queue/command/swapchain layer and then fails when the RD renderer
	// tries to create its built-in shaders. That's expected until the uam shader
	// path lands. Left behind the 'deko3d' selection so the default GL build is
	// untouched.
	if (rendering_driver == "deko3d") {
		rendering_context = memnew(RenderingContextDriverDeko3d);
		if (rendering_context->initialize() != OK) {
			ERR_PRINT("Switch: failed to initialize the deko3d rendering context.");
			memdelete(rendering_context);
			rendering_context = nullptr;
			return; // r_error stays ERR_UNAVAILABLE.
		}

		RenderingContextDriverDeko3d::WindowPlatformData wpd;
		wpd.nwindow = nwindowGetDefault();
		if (rendering_context->window_create(DisplayServerEnums::MAIN_WINDOW_ID, &wpd) != OK) {
			ERR_PRINT("Switch: failed to create the deko3d main-window surface.");
			memdelete(rendering_context);
			rendering_context = nullptr;
			return;
		}

		rendering_context->window_set_size(DisplayServerEnums::MAIN_WINDOW_ID, window_size.width, window_size.height);
		rendering_context->window_set_vsync_mode(DisplayServerEnums::MAIN_WINDOW_ID, p_vsync_mode);

		rendering_device = memnew(RenderingDevice);
		if (rendering_device->initialize(rendering_context, DisplayServerEnums::MAIN_WINDOW_ID) != OK) {
			memdelete(rendering_device);
			rendering_device = nullptr;
			memdelete(rendering_context);
			rendering_context = nullptr;
			ERR_PRINT("Switch: RenderingDevice initialization failed on the deko3d driver.");
			return;
		}
		rendering_device->screen_create(DisplayServerEnums::MAIN_WINDOW_ID);

		RendererCompositorRD::make_current();

		hidInitializeTouchScreen();
		joypad = memnew(JoypadSwitch);
		Input::get_singleton()->set_event_dispatch_function(_dispatch_input_events);

		r_error = OK;
		return;
	}
#endif

#ifdef GLES3_ENABLED
	// The Compatibility renderer is the only shipping renderer on this platform;
	// projects configured for Forward+/Mobile (Vulkan) fall back, like Android
	// does on devices without Vulkan.
	if (rendering_driver != "opengl3") {
		WARN_PRINT(vformat("Switch does not support the '%s' rendering driver, switching to OpenGL 3 (gl_compatibility).", rendering_driver));
		rendering_driver = "opengl3";
		OS::get_singleton()->set_current_rendering_driver_name("opengl3", OS::RENDERING_SOURCE_FALLBACK);
		OS::get_singleton()->set_current_rendering_method("gl_compatibility", OS::RENDERING_SOURCE_FALLBACK);
	}

	if (rendering_driver == "opengl3") {
		gl_manager = memnew(GLManagerSwitch);
		if (gl_manager->initialize() != OK) {
			memdelete(gl_manager);
			gl_manager = nullptr;
			ERR_PRINT("Switch: failed to initialize the GLES3 context.");
			return;
		}
		RasterizerGLES3::make_current(false);
		window_set_vsync_mode(p_vsync_mode, DisplayServerEnums::MAIN_WINDOW_ID);
	}
#endif

#ifdef GLES3_ENABLED
	if (!gl_manager) {
		ERR_PRINT(vformat("Switch: no GL context for rendering driver '%s'; only 'opengl3' is supported.", rendering_driver));
		return; // r_error stays ERR_UNAVAILABLE.
	}
#endif

	hidInitializeTouchScreen();
	joypad = memnew(JoypadSwitch);

	Input::get_singleton()->set_event_dispatch_function(_dispatch_input_events);

	r_error = OK;
}

DisplayServerSwitch::~DisplayServerSwitch() {
	if (joypad) {
		memdelete(joypad);
		joypad = nullptr;
	}
#ifdef GLES3_ENABLED
	if (gl_manager) {
		memdelete(gl_manager);
		gl_manager = nullptr;
	}
#endif
#ifdef RD_ENABLED
	if (rendering_device) {
		rendering_device->screen_free(DisplayServerEnums::MAIN_WINDOW_ID);
		memdelete(rendering_device);
		rendering_device = nullptr;
	}
	if (rendering_context) {
		rendering_context->window_destroy(DisplayServerEnums::MAIN_WINDOW_ID);
		memdelete(rendering_context);
		rendering_context = nullptr;
	}
#endif
	if (native_menu) {
		memdelete(native_menu);
		native_menu = nullptr;
	}
}
