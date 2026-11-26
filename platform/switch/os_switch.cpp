/**************************************************************************/
/*  os_switch.cpp                                                         */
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

#include "os_switch.h"
#include "core/project_settings.h"
#include "core/map.h"
#include "core/pair.h"
#include "core/os/mutex.h"
#include "main/performance.h"
#include "core/sort_array.h"
#include "core/script_language.h"
#include "core/switch_profile.h"
#include "context_gl_switch_egl.h"
#include "switch_wrapper.h"

#include "drivers/gles2/rasterizer_gles2.h"
#include "drivers/gles3/rasterizer_gles3.h"
#ifdef DEKO3D_ENABLED
#include "drivers/deko3d/rasterizer_deko3d.h"
#endif
#include "drivers/unix/dir_access_unix.h"
#include "drivers/unix/file_access_unix.h"
#include "drivers/unix/ip_unix.h"
#include "drivers/unix/net_socket_posix.h"
#include "drivers/unix/thread_posix.h"
#include "main/main.h"
#include "servers/audio_server.h"
#include "servers/visual/visual_server_wrap_mt.h"

#include "core/io/logger.h"
#include "core/os/keyboard.h"

#include <inttypes.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <netinet/in.h>
#include <dirent.h>
#include <sys/stat.h>
#include <time.h>
#include <stdio.h>

#define ENABLE_NXLINK

#ifndef ENABLE_NXLINK
#define TRACE(fmt, ...) ((void)0)
#else
#include <unistd.h>
#define TRACE(fmt, ...) printf("%s: " fmt "\n", __PRETTY_FUNCTION__, ##__VA_ARGS__)
#endif

Error OS_Switch::get_entropy(uint8_t *r_buffer, int p_bytes) {
	randomGet(r_buffer, p_bytes); // libnx CSRNG (spl).
	return OK;
}

// Appends every Godot print/error to a file on the SD card, flushed per line so
// it survives crashes (nxlink output isn't always available). Enabled with
// --log-file <path>, --deko3d or --switch-log.
// Log file, flushed per write. Each line starts with the seconds since launch
// ("[  12.345] "), so slow phases (loading, shader compiles...) show up in the log.
// Writes are serialized: the render thread logs too.
// Flushes: errors immediately, other lines at most every FLUSH_INTERVAL. A flush
// to the SD card costs milliseconds, so flushing every line made games that
// print each frame crawl (8 prints a frame -> 12 fps). The crash handler flushes
// what's pending (switch_log_flush), so a crash still keeps the last lines.
class SwitchFileLogger;
static SwitchFileLogger *switch_file_logger = nullptr;

class SwitchFileLogger : public Logger {
	FILE *file = nullptr;
	bool at_line_start = true;
	u64 start_tick = 0;
	u64 last_flush_tick = 0;
	pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
	static constexpr u64 FLUSH_INTERVAL_NS = 250000000ULL;

public:
	explicit SwitchFileLogger(const char *p_path) {
		file = fopen(p_path, "w");
		if (file) {
			setvbuf(file, nullptr, _IOFBF, 64 * 1024);
		}
		start_tick = armGetSystemTick();
		last_flush_tick = start_tick;
		switch_file_logger = this;
	}
	// Unlocked on purpose: called from the crash handler, where the lock may be
	// held by the crashed thread.
	void flush_now() {
		if (file) {
			fflush(file);
		}
	}
	virtual void logv(const char *p_format, va_list p_list, bool p_err) _PRINTF_FORMAT_ATTRIBUTE_2_0 {
		if (!file || !should_log(p_err)) {
			return;
		}
		char buf[2048];
		va_list copy;
		va_copy(copy, p_list);
		const int len = vsnprintf(buf, sizeof buf, p_format, copy);
		va_end(copy);
		char *text = buf;
		char *heap = nullptr;
		if (len < 0) {
			return;
		}
		if (len >= (int)sizeof buf) {
			heap = (char *)malloc(len + 1);
			if (!heap) {
				return;
			}
			vsnprintf(heap, len + 1, p_format, p_list);
			text = heap;
		}

		pthread_mutex_lock(&lock);
		const double secs = (double)armTicksToNs(armGetSystemTick() - start_tick) / 1e9;
		const char *p = text;
		while (*p) {
			if (at_line_start) {
				fprintf(file, "[%8.3f] ", secs);
				at_line_start = false;
			}
			const char *nl = strchr(p, '\n');
			const size_t n = nl ? (size_t)(nl - p) + 1 : strlen(p);
			fwrite(p, 1, n, file);
			p += n;
			if (nl) {
				at_line_start = true;
			}
		}
		const u64 now = armGetSystemTick();
		if (p_err || armTicksToNs(now - last_flush_tick) >= FLUSH_INTERVAL_NS) {
			fflush(file);
			last_flush_tick = now;
		}
		pthread_mutex_unlock(&lock);
		free(heap);
	}
	virtual ~SwitchFileLogger() {
		if (switch_file_logger == this) {
			switch_file_logger = nullptr;
		}
		if (file) {
			fclose(file);
		}
	}
};

extern "C" void switch_log_flush(void) {
	if (switch_file_logger) {
		switch_file_logger->flush_now();
	}
}

struct _SwitchProfSelfSort {
	_FORCE_INLINE_ bool operator()(const ScriptLanguage::ProfilingInfo &A, const ScriptLanguage::ProfilingInfo &B) const {
		return A.self_time > B.self_time;
	}
};

bool switch_file_log = false;
bool switch_profile_enabled = false; // --switch-profile (core/switch_profile.h)
thread_local int SwitchProfileScope::depth = 0;
thread_local uint64_t *SwitchProfileScope::child_usec = nullptr;

struct SwitchProfileTotal {
	uint32_t count = 0;
	uint64_t self_usec = 0;
};
static Mutex switch_profile_totals_mutex;
static Map<String, SwitchProfileTotal> switch_profile_totals;

void switch_profile_account(const char *p_what, const String &p_detail, uint64_t p_self_usec) {
	const String ext = p_detail.get_extension();
	const String key = String(p_what) + " ." + (ext.empty() ? String("?") : ext);
	MutexLock lock(switch_profile_totals_mutex);
	SwitchProfileTotal &t = switch_profile_totals[key];
	t.count++;
	t.self_usec += p_self_usec;
}

struct _SwitchProfTotalSort {
	_FORCE_INLINE_ bool operator()(const Pair<String, SwitchProfileTotal> &A, const Pair<String, SwitchProfileTotal> &B) const {
		return A.second.self_usec > B.second.self_usec;
	}
};
static uint64_t switch_profile_last_report = 0;

// GDScript profiling: Godot's own per-function profiler (only collects data in
// builds with DEBUG_ENABLED, i.e. target=release_debug).
void switch_profile_begin() {
	if (!switch_profile_enabled) {
		return;
	}
	for (int i = 0; i < ScriptServer::get_language_count(); i++) {
		ScriptServer::get_language(i)->profiling_start();
	}
	switch_profile_last_report = OS::get_singleton()->get_ticks_usec();
	print_line("[prof] profiling on: loads/instances over 20 ms, top script functions + frame times every 5 s.");
#ifndef DEBUG_ENABLED
	print_line("[prof] (script function times need a target=release_debug build; this build only times loads.)");
#endif
}

static void switch_profile_report(bool p_force) {
	if (!switch_profile_enabled) {
		return;
	}
	const uint64_t now = OS::get_singleton()->get_ticks_usec();
	const uint64_t span = now - switch_profile_last_report;
	if (!p_force && span < 5000000) {
		return;
	}
	switch_profile_last_report = now;

	Performance *perf = Performance::get_singleton();
	if (perf) {
		print_line(vformat("[prof] ---- last %.1f s: %d fps, process %.1f ms, physics %.1f ms, objects %d",
				span / 1e6, (int)perf->get_monitor(Performance::TIME_FPS), perf->get_monitor(Performance::TIME_PROCESS) * 1000.0,
				perf->get_monitor(Performance::TIME_PHYSICS_PROCESS) * 1000.0, (int)perf->get_monitor(Performance::OBJECT_COUNT)));
	}

	{
		extern uint64_t switch_fs_opens, switch_fs_open_usec; // drivers/unix/file_access_unix.cpp
		extern uint64_t switch_pack_opens, switch_pack_reuses; // core/io/file_access_pack.cpp
		print_line(vformat("[prof] files: %d SD opens (%d ms), pack handles: %d opened, %d reused",
				(int)switch_fs_opens, (int)(switch_fs_open_usec / 1000), (int)switch_pack_opens, (int)switch_pack_reuses));
		switch_fs_opens = switch_fs_open_usec = switch_pack_opens = switch_pack_reuses = 0;
	}

	{
		// Every load/instance in the interval, by type, by self time.
		Vector<Pair<String, SwitchProfileTotal>> totals;
		{
			MutexLock lock(switch_profile_totals_mutex);
			for (Map<String, SwitchProfileTotal>::Element *E = switch_profile_totals.front(); E; E = E->next()) {
				totals.push_back(Pair<String, SwitchProfileTotal>(E->key(), E->get()));
			}
			switch_profile_totals.clear();
		}
		if (totals.size()) {
			totals.sort_custom<_SwitchProfTotalSort>();
			String line = "[prof] by type (self time):";
			for (int i = 0; i < MIN(totals.size(), 10); i++) {
				line += vformat(" %s %d ms/%d", totals[i].first, (int)(totals[i].second.self_usec / 1000), (int)totals[i].second.count);
				line += i + 1 < MIN(totals.size(), 10) ? "," : "";
			}
			print_line(line);
		}
	}

	{
		// 2D physics: where each step's time goes (servers/physics_2d).
		extern uint64_t switch_phys_steps, switch_phys_step_usec, switch_phys_shapes_usec, switch_phys_stage_usec[5];
		extern uint64_t switch_phys_queries_usec, switch_phys_active_objects, switch_phys_collision_pairs;
		if (switch_phys_steps) {
			const double n = (double)switch_phys_steps;
			print_line(vformat("[prof] physics: %d steps, %.2f ms/step (shapes %.2f, forces+broadphase %.2f, islands %.2f",
					(int)switch_phys_steps, switch_phys_step_usec / n / 1000.0, switch_phys_shapes_usec / n / 1000.0, switch_phys_stage_usec[0] / n / 1000.0,
					switch_phys_stage_usec[1] / n / 1000.0) +
					vformat(", setup %.2f, solve %.2f, velocities %.2f), callbacks %.2f ms/step,", switch_phys_stage_usec[2] / n / 1000.0, switch_phys_stage_usec[3] / n / 1000.0,
							switch_phys_stage_usec[4] / n / 1000.0, switch_phys_queries_usec / n / 1000.0) +
					vformat(" ~%d active objects, ~%d collision pairs", (int)(switch_phys_active_objects / n), (int)(switch_phys_collision_pairs / n)));
		}
		switch_phys_steps = switch_phys_step_usec = switch_phys_shapes_usec = switch_phys_queries_usec = 0;
		switch_phys_active_objects = switch_phys_collision_pairs = 0;
		for (int i = 0; i < 5; i++) {
			switch_phys_stage_usec[i] = 0;
		}
	}

	static ScriptLanguage::ProfilingInfo info[1024];
	for (int l = 0; l < ScriptServer::get_language_count(); l++) {
		ScriptLanguage *lang = ScriptServer::get_language(l);
		const int n = lang->profiling_get_accumulated_data(info, 1024);
		if (n <= 0) {
			continue;
		}
		// Top functions by self time (time in the function itself, not callees).
		SortArray<ScriptLanguage::ProfilingInfo, _SwitchProfSelfSort> sorter;
		sorter.sort(info, n);
		for (int i = 0; i < MIN(n, 15); i++) {
			if (info[i].self_time < 1000) {
				break;
			}
			print_line(vformat("[prof]   %6d ms self %6d ms total %7d calls  %s", (int)(info[i].self_time / 1000), (int)(info[i].total_time / 1000),
					(int)info[i].call_count, String(info[i].signature)));
		}
		// Restart, so each report covers only its own interval.
		lang->profiling_stop();
		lang->profiling_start();
	}
}
String switch_startup_note; // Set by main(), printed once the loggers exist.
bool switch_physics_thread = false; // --switch-physics-thread: 2D physics on its own thread.
const char *switch_log_path = nullptr; // --log-file <path>; default: switch_make_log_path().

// [Switch] One log per run: sdmc:/godot/logs/<prefix>_<YYYYMMDD_HHMMSS>.txt,
// keeping the newest SWITCH_LOG_KEEP of them. Written into r_path.
#define SWITCH_LOG_KEEP 30
static int _switch_log_name_cmp(const void *a, const void *b) {
	return strcmp(*(const char *const *)a, *(const char *const *)b);
}
static void switch_make_log_path(const char *p_prefix, char *r_path, size_t p_size) {
	mkdir("sdmc:/godot", 0777);
	mkdir("sdmc:/godot/logs", 0777);
	const size_t plen = strlen(p_prefix);
	DIR *dir = opendir("sdmc:/godot/logs");
	if (dir) {
		char *names[512];
		int count = 0;
		struct dirent *e;
		while ((e = readdir(dir)) && count < 512) {
			const size_t n = strlen(e->d_name);
			if (strncmp(e->d_name, p_prefix, plen) == 0 && e->d_name[plen] == '_' && n > 4 && strcmp(e->d_name + n - 4, ".txt") == 0) {
				names[count++] = strdup(e->d_name);
			}
		}
		closedir(dir);
		qsort(names, count, sizeof(char *), _switch_log_name_cmp);
		for (int i = 0; i < count; i++) {
			if (i < count - (SWITCH_LOG_KEEP - 1)) { // Room for this run's file.
				char old[512];
				snprintf(old, sizeof old, "sdmc:/godot/logs/%s", names[i]);
				remove(old);
			}
			free(names[i]);
		}
	}
	time_t now = time(NULL);
	struct tm tmv;
	localtime_r(&now, &tmv);
	snprintf(r_path, p_size, "sdmc:/godot/logs/%s_%04d%02d%02d_%02d%02d%02d.txt", p_prefix,
			tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
}

void OS_Switch::initialize_core() {
#ifdef DEKO3D_ENABLED
	if (switch_use_deko3d) {
		switch_file_log = true;
	}
#endif
	if (switch_file_log) {
		static char default_log_path[256];
		if (!switch_log_path) {
			switch_make_log_path("godot3", default_log_path, sizeof default_log_path);
			switch_log_path = default_log_path;
		}
		add_logger(memnew(SwitchFileLogger(switch_log_path)));
	}
	if (switch_startup_note != "") {
		print_line(switch_startup_note);
	}

#if !defined(NO_THREADS)
	init_thread_posix();
#endif

	FileAccess::make_default<FileAccessUnix>(FileAccess::ACCESS_RESOURCES);
	FileAccess::make_default<FileAccessUnix>(FileAccess::ACCESS_USERDATA);
	FileAccess::make_default<FileAccessUnix>(FileAccess::ACCESS_FILESYSTEM);
	DirAccess::make_default<DirAccessUnix>(DirAccess::ACCESS_RESOURCES);
	DirAccess::make_default<DirAccessUnix>(DirAccess::ACCESS_USERDATA);
	DirAccess::make_default<DirAccessUnix>(DirAccess::ACCESS_FILESYSTEM);

#ifndef NO_NETWORK
	NetSocketPosix::make_default();
	IP_Unix::make_default();
#endif
}

void OS_Switch::swap_buffers() {
#if defined(OPENGL_ENABLED)
	if (gl_context) { // Null on deko3d: it presents in RasterizerDeko3d::end_frame().
		gl_context->swap_buffers();
	}
#endif
}

Error OS_Switch::initialize(const VideoMode &p_desired, int p_video_driver, int p_audio_driver) {
	gl_context = NULL;
	if (switch_physics_thread) {
		// Opt-in: Godot 3's multi-threaded 2D physics model, which steps physics on
		// its own thread (another core) instead of the game's main thread. Read when
		// the physics server is created, which happens after this.
		ProjectSettings::get_singleton()->set("physics/2d/thread_model", 2);
		print_line("Switch: 2D physics on its own thread (--switch-physics-thread).");
	}
#ifdef DEKO3D_ENABLED
	if (switch_use_deko3d) {
		// deko3d rasterizer (drivers/deko3d): no EGL/GL context at all.
		RasterizerDeko3d::make_current();
		video_driver_index = VIDEO_DRIVER_GLES3; // Closest feature level for scripts/shaders.
		print_line("Switch: using the deko3d rasterizer.");
	} else
#endif
	{
#if defined(OPENGL_ENABLED)
	bool gles3_context = true;
	if (p_video_driver == VIDEO_DRIVER_GLES2) {
		gles3_context = false;
	}

	bool editor = Engine::get_singleton()->is_editor_hint();
	bool gl_initialization_error = false;

	gl_context = NULL;
	while (!gl_context) {
		gl_context = memnew(ContextGLSwitchEGL(gles3_context));

		if (gl_context->initialize() != OK) {
			memdelete(gl_context);
			gl_context = NULL;

			if (GLOBAL_GET("rendering/quality/driver/fallback_to_gles2") || editor) {
				if (p_video_driver == VIDEO_DRIVER_GLES2) {
					gl_initialization_error = true;
					break;
				}

				p_video_driver = VIDEO_DRIVER_GLES2;
				gles3_context = false;
			} else {
				gl_initialization_error = true;
				break;
			}
		}
	}

	while (true) {
		if (gles3_context) {
			if (RasterizerGLES3::is_viable() == OK) {
				RasterizerGLES3::register_config();
				RasterizerGLES3::make_current();
				break;
			} else {
				if (GLOBAL_GET("rendering/quality/driver/fallback_to_gles2") || editor) {
					p_video_driver = VIDEO_DRIVER_GLES2;
					gles3_context = false;
					continue;
				} else {
					gl_initialization_error = true;
					break;
				}
			}
		} else {
			if (RasterizerGLES2::is_viable() == OK) {
				RasterizerGLES2::register_config();
				RasterizerGLES2::make_current();
				break;
			} else {
				gl_initialization_error = true;
				break;
			}
		}
	}

	if (gl_initialization_error) {
		OS::get_singleton()->alert("Your video card driver does not support any of the supported OpenGL versions.\n"
								   "Please update your drivers or if you have a very old or integrated GPU upgrade it.",
				"Unable to initialize Video driver");
		return ERR_UNAVAILABLE;
	}

	video_driver_index = p_video_driver;

	gl_context->set_use_vsync(current_videomode.use_vsync);
#endif
	}

	visual_server = memnew(VisualServerRaster);
	if (get_render_thread_mode() != RENDER_THREAD_UNSAFE) {
		visual_server = memnew(VisualServerWrapMT(visual_server, get_render_thread_mode() == RENDER_SEPARATE_THREAD));
	}

	visual_server->init();

	input = memnew(InputDefault);
	input->set_emulate_mouse_from_touch(true);
	// TODO: handle joypads/joycons status
	for (int i = 0; i < 8; i++) {
		input->joy_connection_changed(i, true, "pad" + (char)i, "");
	}
	joypad = memnew(JoypadSwitch(input));

	power_manager = memnew(PowerSwitch);

	AudioDriverManager::initialize(p_audio_driver);

	//_ensure_user_data_dir();

	return OK;
}

void OS_Switch::set_main_loop(MainLoop *p_main_loop) {
	input->set_main_loop(p_main_loop);
	main_loop = p_main_loop;
}

void OS_Switch::delete_main_loop() {
	if (main_loop)
		memdelete(main_loop);
	main_loop = NULL;
}

void OS_Switch::finalize() {
	memdelete(input);
	memdelete(joypad);
	visual_server->finish();
	memdelete(visual_server);
	memdelete(power_manager);
	if (gl_context) {
		memdelete(gl_context);
	}
}

void OS_Switch::finalize_core() {
}

bool OS_Switch::_check_internal_feature_support(const String &p_feature) {
	if (p_feature == "mobile") {
		//TODO support etc2 only if GLES3 driver is selected
		return true;
	}
	return false;
}

void OS_Switch::alert(const String &p_alert, const String &p_title) {
	printf("got alert %ls", p_alert.c_str());
}
String OS_Switch::get_stdin_string() {
	return "";
}
Point2 OS_Switch::get_mouse_position() const {
	return Point2(0, 0);
}

int OS_Switch::get_mouse_button_state() const {
	return 0;
}

void OS_Switch::set_window_title(const String &p_title) {}

void OS_Switch::set_video_mode(const OS::VideoMode &p_video_mode, int p_screen) {}
OS::VideoMode OS_Switch::get_video_mode(int p_screen) const {
	return VideoMode(1280, 720);
}

void OS_Switch::get_fullscreen_mode_list(List<OS::VideoMode> *p_list, int p_screen) const {}

bool switch_render_thread_explicit = false; // --render-thread given on the command line.

OS::RenderThreadMode OS_Switch::get_render_thread_mode() const {
#ifdef DEKO3D_ENABLED
	// deko3d renders on the main thread by default ("safe"). A separate render
	// thread is possible (deko3d isn't tied to a thread like the EGL context) but
	// every VisualServer call that returns a value then waits for the render
	// thread's frame: Paint Gal ran at ~12 fps that way vs 60 fps without, while
	// Little Runmo was 60 fps either way. Opt in with --render-thread separate.
	if (switch_use_deko3d) {
		if (switch_render_thread_explicit) {
			return OS::get_render_thread_mode();
		}
		return OS::RENDER_THREAD_SAFE;
	}
#endif
	if (OS::get_render_thread_mode() == OS::RenderThreadMode::RENDER_SEPARATE_THREAD) {
		return OS::RENDER_THREAD_SAFE; // EGL context lives on the main thread.
	}
	return OS::get_render_thread_mode();
}

int OS_Switch::get_current_video_driver() const {
	return video_driver_index;
}
Size2 OS_Switch::get_window_size() const {
	return Size2(1280, 720);
}

Error OS_Switch::execute(const String &p_path, const List<String> &p_arguments, bool p_blocking, ProcessID *r_child_id, String *r_pipe, int *r_exitcode, bool read_stderr, Mutex *p_pipe_mutex, bool p_open_console) {
	if (p_blocking) {
		return FAILED; // we don't support this
	}

	Vector<String> rebuilt_arguments;
	rebuilt_arguments.push_back(p_path); // !!!! v important
	// This is a super dumb implementation to make the editor vaguely work.
	// It won't work if you don't exit afterwards.
	for (const List<String>::Element *E = p_arguments.front(); E; E = E->next()) {
		if ((*E)->find(" ") >= 0) {
			rebuilt_arguments.push_back(String("\"") + E->get() + String("\""));
		} else {
			rebuilt_arguments.push_back(E->get());
		}
	}

	if (__nxlink_host.s_addr != 0) {
		char nxlinked[17];
		sprintf(nxlinked, "%08" PRIx32 "_NXLINK_", __nxlink_host.s_addr);
		rebuilt_arguments.push_back(nxlinked);
	}
	envSetNextLoad(p_path.utf8().ptr(), String(" ").join(rebuilt_arguments).utf8().ptr());
	return OK;
}

Error OS_Switch::kill(const ProcessID &p_pid) {
	return FAILED;
}

bool OS_Switch::is_process_running(const ProcessID &p_pid) const {
	return false;
}

bool OS_Switch::has_environment(const String &p_var) const {
	return false;
}

String OS_Switch::get_environment(const String &p_var) const {
	return "";
}

bool OS_Switch::set_environment(const String &p_var, const String &p_value) const {
	return false;
}

String OS_Switch::get_name() const {
	return "Switch";
}

MainLoop *OS_Switch::get_main_loop() const {
	return main_loop;
}

OS::Date OS_Switch::get_date(bool local) const {
	return OS::Date();
}

OS::Time OS_Switch::get_time(bool local) const {
	return OS::Time();
}

OS::TimeZoneInfo OS_Switch::get_time_zone_info() const {
	return OS::TimeZoneInfo();
}

void OS_Switch::delay_usec(uint32_t p_usec) const {
	svcSleepThread((int64_t)p_usec * 1000ll);
}

uint64_t OS_Switch::get_ticks_usec() const {
	static u64 tick_freq = armGetSystemTickFreq();
	return armGetSystemTick() / (tick_freq / 1000000);
}

bool OS_Switch::can_draw() const {
	return true;
}

void OS_Switch::set_cursor_shape(CursorShape p_shape) {}
void OS_Switch::set_custom_mouse_cursor(const RES &p_cursor, CursorShape p_shape, const Vector2 &p_hotspot) {}

bool g_swkbd_open = false;
int g_eat_string_events = 0;
u32 last_len = 0;
s32 last_cursor = 0;

void keyboard_string_changed_callback(const char *str, SwkbdChangedStringArg *arg) {
	// We get a string changed event on appear, and another one on setting text.
	if (g_eat_string_events) {
		last_len = arg->stringLen;
		g_eat_string_events--;
		return;
	}

	if (arg->stringLen < last_len) {
		OS_Switch::get_singleton()->key(KEY_BACKSPACE, true);
	} else if (arg->stringLen != 0) {
		OS_Switch::get_singleton()->key(str[arg->stringLen - 1], true);
	}
	last_len = arg->stringLen;
}

void keyboard_moved_cursor_callback(const char *str, SwkbdMovedCursorArg *arg) {
	if (arg->cursorPos < last_cursor) {
		OS_Switch::get_singleton()->key(KEY_LEFT, true);
	} else {
		OS_Switch::get_singleton()->key(KEY_RIGHT, true);
	}

	last_cursor = arg->cursorPos;
}

void keyboard_decided_enter_callback(const char *str, SwkbdDecidedEnterArg *arg) {
	OS_Switch::get_singleton()->key(KEY_ENTER, true);
	g_swkbd_open = false;
}

void keyboard_decided_cancel_callback() {
	g_swkbd_open = false;
}

void OS_Switch::key(uint32_t p_key, bool p_pressed) {
	Ref<InputEventKey> ev;
	ev.instance();
	ev->set_echo(false);
	ev->set_pressed(p_pressed);
	ev->set_scancode(p_key);
	ev->set_unicode(p_key);
	input->parse_input_event(ev);
};

extern "C" bool switch_exit_requested(void); // switch_exit.c
bool switch_clocks_boost_enabled(); // godot_switch.cpp: --switch-clocks=boost
void switch_clocks_apply(bool p_docked);

void OS_Switch::run() {
	if (!main_loop) {
		TRACE("no main loop???\n");
		return;
	}

	switch_profile_report(true); // Covers Main::start (autoloads + main scene).
	main_loop->init();

	swkbdInlineLaunchForLibraryApplet(&inline_keyboard, SwkbdInlineMode_AppletDisplay, 0);
	swkbdInlineSetChangedStringCallback(&inline_keyboard, keyboard_string_changed_callback);
	swkbdInlineSetMovedCursorCallback(&inline_keyboard, keyboard_moved_cursor_callback);
	swkbdInlineSetDecidedEnterCallback(&inline_keyboard, keyboard_decided_enter_callback);
	swkbdInlineSetDecidedCancelCallback(&inline_keyboard, keyboard_decided_cancel_callback);

	int last_touch_count = 0;
	// maximum of 16 touches
	Vector2 last_touch_pos[16];
	HidTouchScreenState touch_state = { 0 };

	hidInitializeTouchScreen();

	int last_operation_mode = appletGetOperationMode();

	while (appletMainLoop()) {
		if (switch_clocks_boost_enabled()) {
			// Docking/undocking resets the clocks to the new mode's profile.
			const int mode = appletGetOperationMode();
			if (mode != last_operation_mode) {
				switch_clocks_apply(mode == AppletOperationMode_Console);
				last_operation_mode = mode;
			}
		}
		if (g_swkbd_open) {
			for (int i = 0; i < last_touch_count; i++) {
				Ref<InputEventScreenTouch> st;
				st.instance();
				st->set_index(i);
				st->set_position(last_touch_pos[i]);
				st->set_pressed(false);
				input->parse_input_event(st);
			}

			last_touch_count = 0;
		} else {
			if (hidGetTouchScreenStates(&touch_state, 1)) {
				if (touch_state.count != last_touch_count) {
					// gained new touches, add them
					if (touch_state.count > last_touch_count) {
						for (int i = last_touch_count; i < touch_state.count; i++) {
							Vector2 pos(touch_state.touches[i].x, touch_state.touches[i].y);

							Ref<InputEventScreenTouch> st;
							st.instance();
							st->set_index(i);
							st->set_position(pos);
							st->set_pressed(true);
							input->parse_input_event(st);
						}
					} else // lost touches
					{
						for (int i = touch_state.count; i < last_touch_count; i++) {
							Ref<InputEventScreenTouch> st;
							st.instance();
							st->set_index(i);
							st->set_position(last_touch_pos[i]);
							st->set_pressed(false);
							input->parse_input_event(st);
						}
					}
				} else {
					for (int i = 0; i < touch_state.count; i++) {
						Vector2 pos(touch_state.touches[i].x, touch_state.touches[i].y);

						Ref<InputEventScreenDrag> sd;
						sd.instance();
						sd->set_index(i);
						sd->set_position(pos);
						sd->set_relative(pos - last_touch_pos[i]);
						last_touch_pos[i] = pos;
						input->parse_input_event(sd);
					}
				}

				last_touch_count = touch_state.count;
			}
		}

		joypad->process();
		input->flush_buffered_events();

		swkbdInlineUpdate(&inline_keyboard, NULL);

		if (Main::iteration())
			break;
		switch_profile_report(false);
	}
	switch_profile_report(true);

	if (switch_exit_requested()) {
		// HOME -> Close: let the game react as to a window close (save, etc.)
		// before the normal shutdown.
		print_line("Switch: closed from the HOME menu, shutting down.");
		main_loop->notification(MainLoop::NOTIFICATION_WM_QUIT_REQUEST);
	}

	swkbdInlineClose(&inline_keyboard);
	main_loop->finish();
}

bool OS_Switch::has_touchscreen_ui_hint() const {
	return true;
}

bool OS_Switch::has_virtual_keyboard() const {
	return true;
}

int OS_Switch::get_virtual_keyboard_height() const {
	// todo: actually figure this out
	if (!g_swkbd_open) {
		return 0;
	}
	return 300;
}

void OS_Switch::show_virtual_keyboard(const String &p_existing_text, const Rect2 &p_screen_rect, VirtualKeyboardType p_type, int p_max_input_length, int p_cursor_start, int p_cursor_end) {
	if (!g_swkbd_open) {
		g_swkbd_open = true;

		SwkbdAppearArg appear_arg;
		swkbdInlineMakeAppearArg(&appear_arg, SwkbdType_Normal);
		swkbdInlineSetInputText(&inline_keyboard, p_existing_text.utf8().get_data());
		swkbdInlineSetCursorPos(&inline_keyboard, p_existing_text.size() - 1);

		g_eat_string_events = 2;

		swkbdInlineAppear(&inline_keyboard, &appear_arg);
	}
}

void OS_Switch::hide_virtual_keyboard() {
	printf("Hiding kbd!\n");
	g_swkbd_open = false;
	swkbdInlineDisappear(&inline_keyboard);
}

OS::PowerState OS_Switch::get_power_state() {
	return power_manager->get_power_state();
}

int OS_Switch::get_power_seconds_left() {
	return power_manager->get_power_seconds_left();
}

int OS_Switch::get_power_percent_left() {
	return power_manager->get_power_percent_left();
}

String OS_Switch::get_executable_path() const {
	return switch_execpath;
}

void OS_Switch::set_executable_path(const char *p_execpath) {
	switch_execpath = p_execpath;
}

String OS_Switch::get_data_path() const {
	return "sdmc:/switch";
}

String OS_Switch::get_user_data_dir() const {
	String appname = get_safe_dir_name(ProjectSettings::get_singleton()->get("application/config/name"));
	if (appname != "") {
		bool use_custom_dir = ProjectSettings::get_singleton()->get("application/config/use_custom_user_dir");
		if (use_custom_dir) {
			String custom_dir = get_safe_dir_name(ProjectSettings::get_singleton()->get("application/config/custom_user_dir_name"), true);
			if (custom_dir == "") {
				custom_dir = appname;
			}
			return get_data_path().plus_file(custom_dir);
		} else {
			return get_data_path().plus_file(get_godot_dir_name()).plus_file("app_userdata").plus_file(appname);
		}
	}
	return get_data_path().plus_file(get_godot_dir_name()).plus_file("app_userdata").plus_file("__unknown");
}

OS_Switch *OS_Switch::get_singleton() {
	return (OS_Switch *)OS::get_singleton();
};

OS_Switch::OS_Switch() {
	video_driver_index = 0;
	main_loop = nullptr;
	visual_server = nullptr;
	input = nullptr;
	power_manager = nullptr;
	gl_context = nullptr;
	AudioDriverManager::add_driver(&driver_switch);

	swkbdInlineCreate(&inline_keyboard);
}
