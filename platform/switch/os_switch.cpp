/**************************************************************************/
/*  os_switch.cpp                                                         */
/**************************************************************************/

#include "os_switch.h"

#include <netinet/in.h>
#include <stdio.h>

#include "core/config/project_settings.h"
#include "core/os/main_loop.h"
#include "main/main.h"
#include "servers/display/display_server.h"
#include "switch_wrapper.h"

#include "display_server_switch.h"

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

Error OS_Switch::open_dynamic_library(const String &p_path, void *&p_library_handle, GDExtensionData *p_data) {
	return ERR_UNAVAILABLE;
}

Error OS_Switch::close_dynamic_library(void *p_library_handle) {
	return ERR_UNAVAILABLE;
}

Error OS_Switch::get_dynamic_library_symbol_handle(void *p_library_handle, const String &p_name, void *&p_symbol_handle, bool p_optional) {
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

void OS_Switch::run() {
	if (!main_loop) {
		return;
	}

	main_loop->initialize();

	while (appletMainLoop()) {
		DisplayServer::get_singleton()->process_events();
		if (Main::iteration()) {
			break;
		}
	}

	main_loop->finalize();
}

OS_Switch::OS_Switch() {
	AudioDriverManager::add_driver(&driver_switch);
	DisplayServerSwitch::register_switch_driver();
}
