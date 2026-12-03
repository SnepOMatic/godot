/**************************************************************************/
/*  os_switch.cpp                                                         */
/**************************************************************************/

#include "os_switch.h"

#include <dirent.h>
#include <malloc.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>

#include "core/config/project_settings.h"
#include "core/os/main_loop.h"
#include "core/string/print_string.h"
#include "main/main.h"
#include "scene/3d/camera_3d.h"
#include "scene/3d/mesh_instance_3d.h"
#include "scene/3d/skeleton_3d.h"
#include "scene/animation/animation_player.h"
#include "scene/main/scene_tree.h"
#include "scene/main/window.h"
#include "servers/display/display_server.h"
#include "switch_wrapper.h"

#include "display_server_switch.h"
#include "switch_dotnet.h"

extern "C" struct in_addr __nxlink_host;

void OS_Switch::initialize() {
	OS_Unix::initialize_core();
}

void OS_Switch::initialize_joypads() {
	// Phase 1: no pad input yet (libnx HID driver lands with the display server).
}

void OS_Switch::set_main_loop(MainLoop *p_main_loop) {
	main_loop = p_main_loop;
}

void OS_Switch::delete_main_loop() {
	if (main_loop) {
		memdelete(main_loop);
	}
	main_loop = nullptr;
}

void OS_Switch::finalize() {
	delete_main_loop();
}

String OS_Switch::get_name() const {
	// The port consumes unmodified releases built for other platforms
	// (Android APKs, desktop itch.io pcks, ...). Shipped games key platform
	// logic on this name, so the loader can set a per-game identity with
	// --switch-os-name=<Name> ("Android", "Windows", ...) to route a game
	// down its tested code path for that platform. Defaults to the honest
	// "Switch". Feature tags follow the reported name automatically via
	// get_identifier(); OS.has_feature("switch") is always true.
	return reported_os_name;
}

void OS_Switch::set_reported_os_name(const String &p_name) {
	reported_os_name = p_name;
}

// --- Fallback fonts (see os_switch.h) ---
// User fonts first, so a dropped-in font wins over the bundled one; within a
// folder, alphabetical. Scanned once: the list is fixed for the session.
static const Vector<String> &switch_fallback_fonts() {
	static const Vector<String> fonts = []() {
		Vector<String> list;
		const char *const dirs[] = { "sdmc:/godot/fonts/", "romfs:/fonts/" };
		for (const char *dir : dirs) {
			Vector<String> found;
			DIR *d = opendir(dir);
			if (!d) {
				continue;
			}
			while (struct dirent *e = readdir(d)) {
				const String name = String::utf8(e->d_name);
				const String ext = name.get_extension().to_lower();
				if (ext == "ttf" || ext == "otf" || ext == "ttc" || ext == "otc") {
					found.push_back(String(dir) + name);
				}
			}
			closedir(d);
			found.sort();
			list.append_array(found);
		}
		print_line(vformat("Switch: %d fallback font(s)%s%s", list.size(), list.is_empty() ? "" : ": ", String(", ").join(list)));
		return list;
	}();
	return fonts;
}

Vector<String> OS_Switch::get_system_fonts() const {
	Vector<String> names;
	for (const String &path : switch_fallback_fonts()) {
		names.push_back(path.get_file().get_basename());
	}
	return names;
}

String OS_Switch::get_system_font_path(const String &p_font_name, int p_weight, int p_stretch, bool p_italic) const {
	// Match "DejaVu Sans" to DejaVuSans.ttf: compare without spaces/dashes.
	const String want = p_font_name.replace(" ", "").replace("-", "").to_lower();
	for (const String &path : switch_fallback_fonts()) {
		if (path.get_file().get_basename().replace(" ", "").replace("-", "").to_lower() == want) {
			return path;
		}
	}
	return String();
}

Vector<String> OS_Switch::get_system_font_path_for_text(const String &p_font_name, const String &p_text, const String &p_locale, const String &p_script, int p_weight, int p_stretch, bool p_italic) const {
	// The text server loads each candidate and keeps the first that has the glyph.
	return switch_fallback_fonts();
}

String OS_Switch::get_distribution_name() const {
	return "Horizon";
}

String OS_Switch::get_version() const {
	return "1.0";
}

int OS_Switch::get_processor_count() const {
	// Horizon gives applications three of the four Cortex-A57 cores.
	return 3;
}

MainLoop *OS_Switch::get_main_loop() const {
	return main_loop;
}

bool OS_Switch::_check_internal_feature_support(const String &p_feature) {
	// "switch" is always reported, whatever identity the game was given.
	if (p_feature == "mobile" || p_feature == "switch") {
		return true;
	}
	return false;
}

Error OS_Switch::get_entropy(uint8_t *r_buffer, int p_bytes) {
	randomGet(r_buffer, p_bytes);
	return OK;
}

#ifdef SWITCH_DOTNET_ENABLED
// Stand-in handle for the statically linked .NET runtime (see switch_dotnet.cpp).
static char switch_dotnet_runtime_handle;
#endif

Error OS_Switch::open_dynamic_library(const String &p_path, void *&p_library_handle, GDExtensionData *p_data) {
#ifdef SWITCH_DOTNET_ENABLED
	if (p_path == SWITCH_DOTNET_RUNTIME_NAME) {
		p_library_handle = &switch_dotnet_runtime_handle;
		return OK;
	}
#endif
	return ERR_UNAVAILABLE;
}

Error OS_Switch::close_dynamic_library(void *p_library_handle) {
#ifdef SWITCH_DOTNET_ENABLED
	if (p_library_handle == &switch_dotnet_runtime_handle) {
		return OK;
	}
#endif
	return ERR_UNAVAILABLE;
}

Error OS_Switch::get_dynamic_library_symbol_handle(void *p_library_handle, const String &p_name, void *&p_symbol_handle, bool p_optional) {
#ifdef SWITCH_DOTNET_ENABLED
	if (p_library_handle == &switch_dotnet_runtime_handle) {
		p_symbol_handle = switch_dotnet_symbol(p_name);
		if (p_symbol_handle) {
			return OK;
		}
		ERR_FAIL_COND_V_MSG(!p_optional, ERR_CANT_RESOLVE, ".NET runtime symbol not linked: " + p_name);
		return ERR_CANT_RESOLVE;
	}
#endif
	return ERR_UNAVAILABLE;
}

Error OS_Switch::execute(const String &p_path, const List<String> &p_arguments, String *r_pipe, int *r_exitcode, bool read_stderr, Mutex *p_pipe_mutex, bool p_open_console) {
	// Blocking child processes do not exist on Horizon.
	return ERR_UNAVAILABLE;
}

Dictionary OS_Switch::execute_with_pipe(const String &p_path, const List<String> &p_arguments, bool p_blocking) {
	return Dictionary();
}

Error OS_Switch::create_process(const String &p_path, const List<String> &p_arguments, ProcessID *r_child_id, bool p_open_console) {
	// Queue p_path as the next NRO to load; hbloader switches to it when we
	// exit. Arguments are joined the same way the 3.x port did, preserving
	// the trailing _NXLINK_ token so redirected stdio survives relaunches.
	Vector<String> args;
	args.push_back(p_path); // argv[0]
	for (const String &arg : p_arguments) {
		if (arg.find(" ") >= 0) {
			args.push_back("\"" + arg + "\"");
		} else {
			args.push_back(arg);
		}
	}

	if (__nxlink_host.s_addr != 0) {
		char nxlinked[17];
		snprintf(nxlinked, sizeof(nxlinked), "%08x_NXLINK_", __nxlink_host.s_addr);
		args.push_back(nxlinked);
	}

	String joined = String(" ").join(args);
	envSetNextLoad(p_path.utf8().get_data(), joined.utf8().get_data());
	if (r_child_id) {
		*r_child_id = 0;
	}
	return OK;
}

Error OS_Switch::kill(const ProcessID &p_pid) {
	return ERR_UNAVAILABLE;
}

bool OS_Switch::is_process_running(const ProcessID &p_pid) const {
	return false;
}

int OS_Switch::get_process_exit_code(const ProcessID &p_pid) const {
	return -1;
}

String OS_Switch::get_executable_path() const {
	if (executable_path.is_empty()) {
		return OS::get_executable_path();
	}
	return executable_path;
}

void OS_Switch::set_executable_path(const char *p_path) {
	executable_path = String::utf8(p_path);
}

String OS_Switch::get_data_path() const {
	return "sdmc:/switch/godot4";
}

String OS_Switch::get_config_path() const {
	return "sdmc:/switch/godot4/config";
}

String OS_Switch::get_cache_path() const {
	return "sdmc:/switch/godot4/cache";
}

String OS_Switch::get_user_data_dir(const String &p_user_dir) const {
	return get_data_path().path_join(p_user_dir);
}

extern "C" bool switch_exit_requested(void); // switch_exit.c
extern "C" bool switch_exit_main_loop(void);
extern "C" void godot_switch_exit_trace(const char *p_msg); // sdmc:/godot/exit_trace.txt
extern "C" void switch_exit_finish(void); // switch_exit.c: unlocks exit
extern "C" void switch_log_flush(void); // core/io/logger.cpp
extern "C" void deko3d_wait_idle_for_exit(void) __attribute__((weak)); // deko3d driver (absent in GL-only builds)
void switch_clocks_shutdown(); // godot_switch.cpp (switch_clocks.h)

// SWITCH_DUMP_TREE=<seconds>: log the scene tree once, that long after start, with
// what decides whether 3D meshes render (visibility, layers, AABB, skeleton/skin,
// bone-weight vertex format). For "this object doesn't show up" reports.
static void _switch_dump_node(Node *p_node, int p_depth, int &r_lines) {
	if (!p_node || r_lines > 4000) {
		return;
	}
	r_lines++;
	String s = String("  ").repeat(p_depth) + String(p_node->get_name()) + " <" + p_node->get_class() + ">";
	if (Node3D *n3 = Object::cast_to<Node3D>(p_node)) {
		s += vformat(" vis=%d/%d pos=%s", (int)n3->is_visible(), (int)n3->is_visible_in_tree(), n3->get_global_position());
	}
	if (VisualInstance3D *vi = Object::cast_to<VisualInstance3D>(p_node)) {
		s += vformat(" layers=0x%x aabb=%s", (int64_t)vi->get_layer_mask(), vi->get_aabb());
	}
	if (GeometryInstance3D *gi = Object::cast_to<GeometryInstance3D>(p_node)) {
		s += vformat(" vrange=%s..%s xaabb=%s", gi->get_visibility_range_begin(), gi->get_visibility_range_end(), gi->get_custom_aabb());
	}
	if (MeshInstance3D *mi = Object::cast_to<MeshInstance3D>(p_node)) {
		Ref<Mesh> m = mi->get_mesh();
		s += vformat(" skel='%s' skin=%d", String(mi->get_skeleton_path()), (int)mi->get_skin().is_valid());
		if (m.is_valid()) {
			s += vformat(" mesh=%s surfaces=%d blendshapes=%d", m->get_class(), m->get_surface_count(), m->get_blend_shape_count());
			for (int i = 0; i < m->get_surface_count() && i < 4; i++) {
				const uint64_t fmt = m->surface_get_format(i);
				s += vformat(" [s%d fmt=0x%x bones=%d]", i, (int64_t)fmt, (int)((fmt & Mesh::ARRAY_FORMAT_BONES) != 0));
			}
		} else {
			s += " mesh=null";
		}
	}
	if (Skeleton3D *sk = Object::cast_to<Skeleton3D>(p_node)) {
		s += vformat(" bones=%d", sk->get_bone_count());
	}
	if (AnimationPlayer *ap = Object::cast_to<AnimationPlayer>(p_node)) {
		s += vformat(" playing=%d current='%s' autoplay='%s'", (int)ap->is_playing(), String(ap->get_current_animation()), String(ap->get_autoplay()));
	}
	if (Camera3D *cam = Object::cast_to<Camera3D>(p_node)) {
		s += vformat(" current=%d cull=0x%x near=%s far=%s", (int)cam->is_current(), (int64_t)cam->get_cull_mask(), cam->get_near(), cam->get_far());
	}
	print_line("[tree] " + s);
	for (int i = 0; i < p_node->get_child_count(); i++) {
		_switch_dump_node(p_node->get_child(i), p_depth + 1, r_lines);
	}
}

void OS_Switch::run() {
	if (!main_loop) {
		return;
	}

	main_loop->initialize();

	const char *dump_env = getenv("SWITCH_DUMP_TREE");
	const uint64_t dump_at_msec = dump_env && dump_env[0] ? get_ticks_msec() + (uint64_t)atoi(dump_env) * 1000 : 0;
	bool dump_done = !dump_at_msec;

	uint64_t mem_report_next = 0;
	// Memory line: the heap also backs every deko3d memblock (GPU memory), so a
	// leak anywhere shows here before an out-of-memory abort. Once at startup,
	// then every 10 s only with SWITCH_MEM_REPORT=1: mallinfo() walks the whole
	// heap, ~145 ms on a fragmented one (KFS), so it was a 10-second hitch.
	const char *mem_report_env = getenv("SWITCH_MEM_REPORT");
	const bool mem_report_periodic = mem_report_env && mem_report_env[0] == '1';
	bool mem_report_done = false;
	while (switch_exit_main_loop()) {
		const uint64_t now = get_ticks_msec();
		if (!dump_done && now >= dump_at_msec) {
			dump_done = true;
			SceneTree *tree = SceneTree::get_singleton();
			if (tree && tree->get_root()) {
				int lines = 0;
				print_line("[tree] ---- scene tree dump (SWITCH_DUMP_TREE) ----");
				_switch_dump_node(tree->get_root(), 0, lines);
				print_line(vformat("[tree] ---- %d nodes ----", lines));
			}
		}
		if (!mem_report_done && now >= mem_report_next) {
			mem_report_done = !mem_report_periodic;
			mem_report_next = now + 10000;
			extern char *fake_heap_start;
			extern char *fake_heap_end;
			const struct mallinfo mi = mallinfo();
			const uint64_t heap_total = (uint64_t)(fake_heap_end - fake_heap_start);
			const uint64_t untouched = heap_total > (uint64_t)mi.arena ? heap_total - (uint64_t)mi.arena : 0;
			print_line(vformat("Switch mem: in use %d MB, free %d MB (%d MB never used) of %d MB heap; Godot static %d MB",
					(int64_t)((uint64_t)mi.uordblks >> 20), (int64_t)(((uint64_t)mi.fordblks + untouched) >> 20), (int64_t)(untouched >> 20),
					(int64_t)(heap_total >> 20), (int64_t)(Memory::get_mem_usage() >> 20)));
		}

		if (forced_render_scale > 0.0f || forced_msaa_3d >= 0 || forced_screen_space_aa >= 0) {
			SceneTree *tree = SceneTree::get_singleton();
			Window *root = tree ? tree->get_root() : nullptr;
			if (root) {
				if (forced_render_scale > 0.0f && root->get_scaling_3d_scale() != forced_render_scale) {
					root->set_scaling_3d_scale(forced_render_scale);
				}
				if (forced_msaa_3d >= 0 && (int)root->get_msaa_3d() != forced_msaa_3d) {
					root->set_msaa_3d((Viewport::MSAA)forced_msaa_3d);
				}
				if (forced_screen_space_aa >= 0 && (int)root->get_screen_space_aa() != forced_screen_space_aa) {
					root->set_screen_space_aa((Viewport::ScreenSpaceAA)forced_screen_space_aa);
				}
			}
		}
		DisplayServer::get_singleton()->process_events();
		if (Main::iteration()) {
			break;
		}
	}

	if (switch_exit_requested()) {
		// HOME -> Close: the game gets its close request (save, etc.), then the
		// normal shutdown. Horizon waits (exit is locked) until switch_exit_finish.
		print_line("Switch: closed from the HOME menu, shutting down.");
		godot_switch_exit_trace("main loop left; sending the close request");
		DisplayServer *ds = DisplayServer::get_singleton();
		if (ds && ds->get_name() == "Switch") { // Not the headless one.
			static_cast<DisplayServerSwitch *>(ds)->send_close_request();
		}
		// Fast exit. The full teardown (SceneTree::finalize deleting every node,
		// then Main::cleanup freeing every GPU resource) took longer than Horizon
		// waits for a closing app (Disc Golf City: "The software was closed
		// because an error occurred" after a long spinner). Horizon reclaims all
		// of the process's memory anyway, so after the game has handled its close
		// request (saves), let the GPU finish, restore the clocks and unlock exit.
		godot_switch_exit_trace("close request handled; fast exit (GPU idle, unlock)");
		switch_log_flush();
		if (deko3d_wait_idle_for_exit) {
			deko3d_wait_idle_for_exit();
		}
		switch_clocks_shutdown();
		godot_switch_exit_trace("fast exit: GPU idle, closing");
		switch_exit_finish(); // Horizon ends the process here.
		for (;;) {
			svcSleepThread(1000000000ULL);
		}
	}

	main_loop->finalize();
	if (switch_exit_requested()) {
		godot_switch_exit_trace("main_loop->finalize() done");
	}
}

OS_Switch::OS_Switch() {
	AudioDriverManager::add_driver(&driver_switch);
	DisplayServerSwitch::register_switch_driver();
}
