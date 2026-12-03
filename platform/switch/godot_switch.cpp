/**************************************************************************/
/*  godot_switch.cpp                                                      */
/**************************************************************************/

#include "switch_wrapper.h"

#include <limits.h>
#include <pthread.h>
#include <sys/stat.h>
#include <stdio.h>
#include <string.h>
#include <locale.h>
#include <stdlib.h>
#include <unistd.h>
#include <zlib.h>
#include <dirent.h>
#include <time.h>

#include "core/io/dir_access.h"
#include "core/io/logger.h"
#include "main/main.h"
#include "scene/main/scene_tree.h"
#include "scene/main/window.h"
#include "os_switch.h"
#include "switch_keymap.h"
#include "switch_clocks.h"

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

#define FB_WIDTH 1280
#define FB_HEIGHT 720

// Applets (album, user page, ...) get too little memory to run the engine;
// show the "please launch as application" splash instead, as the 3.x port does.
static int applet_splash_main() {
	NWindow *win = nwindowGetDefault();
	Framebuffer fb;
	framebufferCreate(&fb, win, FB_WIDTH, FB_HEIGHT, PIXEL_FORMAT_RGBA_8888, 1);
	framebufferMakeLinear(&fb);

	u32 stride;
	u32 *framebuf = (u32 *)framebufferBegin(&fb, &stride);

	FILE *splash = fopen("romfs:/applet_splash.rgba.gz", "rb");
	if (splash) {
		fseek(splash, 0, SEEK_END);
		size_t splash_size = ftell(splash);
		u8 *compressed_splash = (u8 *)malloc(splash_size);
		fseek(splash, 0, SEEK_SET);
		fread(compressed_splash, 1, splash_size, splash);
		fclose(splash);

		memset(framebuf, 0, stride * FB_HEIGHT);

		struct z_stream_s stream;
		memset(&stream, 0, sizeof(stream));
		stream.next_in = compressed_splash;
		stream.avail_in = splash_size;
		stream.next_out = (u8 *)framebuf;
		stream.avail_out = stride * FB_HEIGHT;
		if (inflateInit2(&stream, 16 + MAX_WBITS) == Z_OK) {
			inflate(&stream, 0);
			inflateEnd(&stream);
		}
		free(compressed_splash);
	}
	framebufferEnd(&fb);

	PadState pad;
	padConfigureInput(1, HidNpadStyleSet_NpadStandard);
	padInitializeDefault(&pad);
	while (appletMainLoop()) {
		padUpdate(&pad);
		if (padGetButtonsDown(&pad) != 0) {
			break;
		}
	}
	framebufferClose(&fb);
	return 0;
}

// [Switch fork] Draw the bundled splash to the framebuffer and release it, WITHOUT
// waiting for input. The last presented frame stays on screen until GL renders, so
// calling this right before the (slow) engine init paints over the otherwise-grey
// boot. 
static void draw_boot_splash() {
	NWindow *win = nwindowGetDefault();
	Framebuffer fb;
	framebufferCreate(&fb, win, FB_WIDTH, FB_HEIGHT, PIXEL_FORMAT_RGBA_8888, 1);
	framebufferMakeLinear(&fb);

	u32 stride;
	u32 *framebuf = (u32 *)framebufferBegin(&fb, &stride);
	memset(framebuf, 0, stride * FB_HEIGHT);

	FILE *splash = fopen("romfs:/applet_splash.rgba.gz", "rb");
	if (splash) {
		fseek(splash, 0, SEEK_END);
		size_t splash_size = ftell(splash);
		u8 *compressed_splash = (u8 *)malloc(splash_size);
		fseek(splash, 0, SEEK_SET);
		fread(compressed_splash, 1, splash_size, splash);
		fclose(splash);

		struct z_stream_s stream;
		memset(&stream, 0, sizeof(stream));
		stream.next_in = compressed_splash;
		stream.avail_in = splash_size;
		stream.next_out = (u8 *)framebuf;
		stream.avail_out = stride * FB_HEIGHT;
		if (inflateInit2(&stream, 16 + MAX_WBITS) == Z_OK) {
			inflate(&stream, 0);
			inflateEnd(&stream);
		}
		free(compressed_splash);
	}
	framebufferEnd(&fb);
	framebufferClose(&fb);
}

// platform/switch thread wrapper (C).
extern "C" int godot_switch_pause_stray_threads(void);
extern "C" void godot_switch_exit_trace(const char *p_msg);
extern "C" void switch_exit_begin(void); // switch_exit.c: HOME -> Close handling
extern "C" void switch_exit_finish(void);
extern "C" void switch_log_flush(void); // core/io/logger.cpp
extern bool switch_buttons_by_label; // joypad_switch.cpp: --switch-buttons=
extern "C" u64 switch_module_base(void); // switch_crash_handler.c
extern "C" void switch_cpu_sampler_start(void); // switch_cpu_sampler.c

int main(int argc, char *argv[]) {
	socketInitializeDefault();
	nxlinkStdio();
	romfsInit();

	// Enable Mesa's on-disk shader cache; it normally keys off $HOME, which
	// doesn't exist on Horizon. Caches the GLSL -> GPU ISA compilation in
	// the driver, on top of Godot's own program-binary cache. Both env var
	// spellings are set (Mesa <= 21 used MESA_GLSL_*). Harmless if the
	// portlibs Mesa build has the disk cache compiled out.
	mkdir("sdmc:/switch", 0777);
	mkdir("sdmc:/switch/godot4", 0777);
	mkdir("sdmc:/switch/godot4/cache", 0777);
	mkdir("sdmc:/switch/godot4/cache/mesa", 0777);
	mkdir("sdmc:/godot", 0777);
	setenv("MESA_GLSL_CACHE_DIR", "sdmc:/switch/godot4/cache/mesa", 1);
	setenv("MESA_SHADER_CACHE_DIR", "sdmc:/switch/godot4/cache/mesa", 1);
	setenv("MESA_GLSL_CACHE_MAX_SIZE", "256M", 1);
	setenv("MESA_SHADER_CACHE_MAX_SIZE", "256M", 1);
	// Marshal GL calls on a driver-side thread; draw-call submission is the
	// main bottleneck in heavy scenes and this offloads it from the main
	// thread onto another core. No-op if this Mesa build lacks glthread.
	setenv("mesa_glthread", "true", 1);

	int apptype = appletGetAppletType();
	if (apptype != AppletType_Application && apptype != AppletType_SystemApplication) {
		int ret = applet_splash_main();
		romfsExit();
		socketExit();
		return ret;
	}

	// [Switch fork] Boot splash during engine init (application mode). Bridges the
	// grey gap before Godot's own boot splash / first GL frame appears.
	draw_boot_splash();

	// HOME -> Close becomes an exit request the engine shuts down cleanly for,
	// instead of Horizon killing the process mid-frame (see switch_exit.c).
	switch_exit_begin();

	// Clock policy: use the system defaults, exactly like a regular title.
	// The loader (or the user) can opt into boost-profile clocks per game
	// with --switch-clocks=boost. The clkrst sessions always open read-only
	// so --switch-perf can report the live GPU clock.
	bool has_clkrst = switch_clocks_init();

	OS_Switch os;
	os.set_executable_path(argv[0]);

	setlocale(LC_CTYPE, "");

	// Consume platform-specific arguments before Godot sees them.
	// --switch-os-name=<Name>: identity reported to the game (see os_switch.cpp).
	char **args = (char **)malloc(sizeof(char *) * (argc + 2)); // +2: default --log-file below.
	int arg_count = 0;
	const char *keymap_arg = nullptr;
	int debug_draw = 0; // --switch-debug-draw
	String project_overrides; // --switch-setting, one "path=value" per line
	const char *main_pack_arg = nullptr;
	bool has_log_file = false;
	for (int i = 1; i < argc; i++) {
		const char *prefix = "--switch-os-name=";
		const char *dksh_prefix = "--switch-dksh=";
		if (strncmp(argv[i], prefix, strlen(prefix)) == 0) {
			os.set_reported_os_name(String::utf8(argv[i] + strlen(prefix)));
		} else if (strncmp(argv[i], dksh_prefix, strlen(dksh_prefix)) == 0 || (strcmp(argv[i], "--switch-dksh") == 0 && i + 1 < argc)) {
			// Path to the baked DKSH shader cache for this game (set by the
			// engine-picker when a .god / <pck>.dksh is present). The deko3d
			// shader system loads modules from here instead of compiling.
			// Forms: --switch-dksh=<path> or --switch-dksh "<path with spaces>"
			// (libnx only honours quotes at the start of an argument).
			const char *value = argv[i][strlen("--switch-dksh")] == '=' ? argv[i] + strlen(dksh_prefix) : argv[++i];
			String dksh_path = String::utf8(value);
			if (dksh_path.length() >= 2 && dksh_path.begins_with("\"") && dksh_path.ends_with("\"")) {
				dksh_path = dksh_path.substr(1, dksh_path.length() - 2);
			}
			os.set_dksh_cache_path(dksh_path);
			// Exposed to ProjectSettings (core) via the environment so it can be
			// overlaid as a resource pack right after the main pack loads, without
			// core depending on the Switch OS type.
			os.set_environment("GODOT_DEKO3D_SHADER_CACHE", dksh_path);
		} else if (strncmp(argv[i], "--switch-shaders=", 17) == 0) {
			// deko3d material shaders: "lazy" (default, each variant compiles on
			// first use) or "upfront" (all variants at once, Godot's behaviour).
			// Read by ShaderRD (servers/rendering/renderer_rd/shader_rd.cpp).
			os.set_environment("GODOT_DEKO3D_SHADERS", String::utf8(argv[i] + 17));
		} else if (strncmp(argv[i], "--switch-env=", 13) == 0 && strchr(argv[i] + 13, '=')) {
			// Diagnosis switches read with getenv (e.g. DEKO3D_NO_ETC2=1).
			char kv[256];
			snprintf(kv, sizeof kv, "%s", argv[i] + 13);
			char *eq = strchr(kv, '=');
			*eq = 0;
			setenv(kv, eq + 1, 1);
		} else if (strncmp(argv[i], "--switch-debug-draw=", 20) == 0) {
			// Rendering diagnosis: the root viewport's debug draw mode, by name
			// (unshaded, lighting, overdraw, wireframe, normal) or Viewport::DebugDraw number.
			const char *v = argv[i] + 20;
			static const char *const names[] = { "disabled", "unshaded", "lighting", "overdraw", "wireframe", "normal" };
			debug_draw = atoi(v);
			for (int n = 0; n < 6; n++) {
				if (strcmp(v, names[n]) == 0) {
					debug_draw = n;
				}
			}
		} else if (strncmp(argv[i], "--switch-physics=", 17) == 0) {
			// The picker's "Physics rate": physics ticks per second, and at most 3
			// physics steps per rendered frame. At 60 Hz a slow game runs up to 8
			// steps a frame (Godot's default), which makes it slower still (In one game,
			// Jolt took half the frame; 30 Hz + 3 steps: 8 -> 12 fps).
			const int hz = atoi(argv[i] + 17);
			if (hz >= 10 && hz <= 240) {
				project_overrides += vformat("physics/common/physics_ticks_per_second=%d\n", hz);
				project_overrides += "physics/common/max_physics_steps_per_frame=3\n";
				if (hz < 60) {
					// Fewer ticks: fast bodies can tunnel through thin colliders;
					// continuous collision on all moving Jolt bodies (modules/jolt_physics/objects/jolt_body_3d.cpp).
					setenv("SWITCH_FORCE_CCD", "1", 1);
				}
			}
		} else if (strncmp(argv[i], "--switch-setting=", 17) == 0 && strchr(argv[i] + 17, '=')) {
			// Project-setting override (the picker's quality rows): applied by
			// ProjectSettings::setup via GODOT_SWITCH_PROJECT_SETTINGS. MSAA and
			// screen-space AA are also held on the root viewport every frame (games
			// often set those from their own options).
			const char *kv = argv[i] + 17;
			project_overrides += String::utf8(kv) + "\n";
			const char *eq = strchr(kv, '=');
			const String key = String::utf8(kv, (int)(eq - kv));
			if (key == "rendering/anti_aliasing/quality/msaa_3d") {
				os.forced_msaa_3d = atoi(eq + 1);
			} else if (key == "rendering/anti_aliasing/quality/screen_space_aa") {
				os.forced_screen_space_aa = atoi(eq + 1);
			}
		} else if (strncmp(argv[i], "--switch-quality=", 17) == 0) {
			// Compact quality overrides (the picker's quality rows), comma-separated:
			//   msaa:N     3D MSAA (0 off, 1 2x, 2 4x)          -> project setting + held on root
			//   ssaa:N     screen-space AA (0 off, 1 FXAA, 2 SMAA) -> project setting + held on root
			//   glow:0     environment glow off                -> SWITCH_NO_GLOW
			//   shadows:N  soft-shadow filter quality (0 = hard) -> directional + positional
			char buf[256];
			snprintf(buf, sizeof buf, "%s", argv[i] + 17);
			for (char *tok = strtok(buf, ","); tok; tok = strtok(nullptr, ",")) {
				char *colon = strchr(tok, ':');
				if (!colon) {
					continue;
				}
				*colon = 0;
				const int v = atoi(colon + 1);
				if (!strcmp(tok, "msaa")) {
					project_overrides += vformat("rendering/anti_aliasing/quality/msaa_3d=%d\n", v);
					os.forced_msaa_3d = v;
				} else if (!strcmp(tok, "ssaa")) {
					project_overrides += vformat("rendering/anti_aliasing/quality/screen_space_aa=%d\n", v);
					os.forced_screen_space_aa = v;
				} else if (!strcmp(tok, "glow") && v == 0) {
					setenv("SWITCH_NO_GLOW", "1", 1);
				} else if (!strcmp(tok, "shadows")) {
					project_overrides += vformat("rendering/lights_and_shadows/directional_shadow/soft_shadow_filter_quality=%d\n", v);
					project_overrides += vformat("rendering/lights_and_shadows/positional_shadow/soft_shadow_filter_quality=%d\n", v);
				}
			}
		} else if (strncmp(argv[i], "--switch-render-scale=", 22) == 0) {
			// 3D render scale (the picker's "3D render scale" row): the 3D scene is
			// rendered at this fraction of the resolution and upscaled; 2D/UI stays
			// sharp. Held every frame by OS_Switch::run.
			const float s = (float)atof(argv[i] + 22);
			if (s >= 0.25f && s < 1.0f) {
				os.forced_render_scale = s;
			}
		} else if (strcmp(argv[i], "--switch-perf") == 0) {
			os.perf_logging = true;
		} else if (strncmp(argv[i], "--switch-buttons=", 17) == 0) {
			// positional: Switch B (bottom) = JoyButton::A, SDL-style.
			// labels (default): Switch A = JoyButton::A ("A" in Xbox-style prompts).
			switch_buttons_by_label = strcmp(argv[i] + 17, "positional") != 0;
		} else if (strcmp(argv[i], "--switch-dotnet") == 0) {
			// C# game: already acted on in __libnx_initheap (switch_dotnet.cpp),
			// which reserves the .NET managed heap only when this is present.
		} else if (strcmp(argv[i], "--switch-clocks=boost") == 0) {
			if (has_clkrst) {
				switch_clocks_set_boost(true);
				switch_clocks_apply(appletGetOperationMode() == AppletOperationMode_Console);
			}
		} else if ((strcmp(argv[i], "--switch-keymap") == 0 && i + 1 < argc) || strncmp(argv[i], "--switch-keymap=", 16) == 0) {
			keymap_arg = argv[i][15] == '=' ? argv[i] + 16 : argv[++i];
		} else {
			if (strcmp(argv[i], "--log-file") == 0) {
				has_log_file = true;
			}
			if (strcmp(argv[i], "--main-pack") == 0 && i + 1 < argc) {
				main_pack_arg = argv[i + 1]; // Passed on to Main; only peeked at for <pck>.keymap.
			}
			args[arg_count++] = argv[i];
		}
	}

	{
		// Joypad -> keyboard keymap (switch_keymap.h): --switch-keymap <path>, else
		// <main pack>.keymap when it exists (engine-picker writes it there).
		char path[1024] = "";
		const char *src = keymap_arg ? keymap_arg : main_pack_arg;
		if (src) {
			size_t n = strlen(src);
			if (n >= 2 && src[0] == '"' && src[n - 1] == '"') {
				src++;
				n -= 2; // libnx keeps quotes that aren't at the start of an argument.
			}
			snprintf(path, sizeof path, "%.*s%s", (int)n, src, keymap_arg ? "" : ".keymap");
		}
		switch_keymap_set_path(path);
	}
	if (main_pack_arg) {
		// For the C# module (godotsharp_dirs.cpp): desktop exports keep their
		// assemblies in a data_* folder next to the pack. Main consumes the flag.
		size_t n = strlen(main_pack_arg);
		const char *src = main_pack_arg;
		if (n >= 2 && src[0] == '"' && src[n - 1] == '"') {
			src++;
			n -= 2;
		}
		os.set_environment("GODOT_SWITCH_MAIN_PACK", String::utf8(src, (int)n));
	}
	if (!project_overrides.is_empty()) {
		os.set_environment("GODOT_SWITCH_PROJECT_SETTINGS", project_overrides); // Read by ProjectSettings::setup.
	}

	// Always keep a log: Godot only writes one by default on PC (project setting
	// debug/file_logging/enable_file_logging.pc), so games launched from the
	// picker left nothing behind. run_game.sh / the picker can still choose the
	// path with --log-file.
	static char log_path[256];
	if (!has_log_file) {
		switch_make_log_path("godot4", log_path, sizeof log_path);
		args[arg_count++] = (char *)"--log-file";
		args[arg_count++] = log_path;
	}

	switch_cpu_sampler_start(); // SWITCH_CPU_SAMPLE=1 (switch_cpu_sampler.c)
	Error err = Main::setup(argv[0], arg_count, args);
	if (err == OK) {
		// What the picker launched us with (settings / "extra" diagnosis switches).
		String line;
		for (int i = 1; i < argc; i++) {
			line += String(" ") + String::utf8(argv[i]);
		}
		print_line("Switch: launch arguments:" + line);
		print_line(vformat("Switch: module base 0x%x (crash offsets: sdmc:/godot/crash_godot4.txt)", (int64_t)switch_module_base()));
	}
	// (The log file flushes errors at once and other lines every 250 ms, see
	// RotatedFileLogger::logv; flushing every line slowed print-heavy games.)
	if (err == OK) {
		// Godot creates user://logs/ only when it logs there itself (PC default).
		// We log to the SD card instead, so make it: games' own loggers (e.g. the
		// Godot Mod Loader) write user://logs/*.log and get null files otherwise.
		DirAccess::make_dir_recursive_absolute(OS::get_singleton()->get_user_data_dir().path_join("logs"));
	}
	free(args);
	if (err != OK) {
		switch_exit_finish();
		romfsExit();
		socketExit();
		if (err == ERR_HELP) {
			return EXIT_SUCCESS;
		}
		return EXIT_FAILURE;
	}

	if (Main::start() == EXIT_SUCCESS) {
		SceneTree *tree = SceneTree::get_singleton();
		if (debug_draw > 0 && tree && tree->get_root()) {
			tree->get_root()->set_debug_draw((Viewport::DebugDraw)debug_draw);
			print_line(vformat("Switch: root viewport debug draw = %d (--switch-debug-draw).", debug_draw));
		}
		if (os.forced_render_scale > 0.0f) {
			print_line(vformat("Switch: 3D render scale %d%% (--switch-render-scale).", (int)(os.forced_render_scale * 100.0f + 0.5f)));
		}
		os.run();
	} else {
		os.set_exit_code(EXIT_FAILURE);
	}
	godot_switch_exit_trace("main loop finished, Main::cleanup() starting");
	switch_log_flush(); // If cleanup hangs, the log still has everything up to here.
	Main::cleanup();
	{
		const int paused = godot_switch_pause_stray_threads();
		char msg[96];
		snprintf(msg, sizeof msg, "Main::cleanup() done; paused %d stray thread(s)", paused);
		godot_switch_exit_trace(msg);
	}

	if (has_clkrst) {
		switch_clocks_shutdown();
	}

	romfsExit();
	socketExit();
	godot_switch_exit_trace("returning from main");
	switch_exit_finish(); // Closed from HOME: the process ends here.
	return os.get_exit_code();
}

// --- Clock management (see switch_clocks.h) ---

static ClkrstSession g_cpu_session = {};
static ClkrstSession g_gpu_session = {};
static ClkrstSession g_emc_session = {};
static bool g_cpu_ok = false, g_gpu_ok = false, g_emc_ok = false;
static bool g_clkrst_ok = false;
static bool g_boost = false;

bool switch_clocks_init() {
	g_clkrst_ok = R_SUCCEEDED(clkrstInitialize());
	if (g_clkrst_ok) {
		g_cpu_ok = R_SUCCEEDED(clkrstOpenSession(&g_cpu_session, PcvModuleId_CpuBus, 3));
		g_gpu_ok = R_SUCCEEDED(clkrstOpenSession(&g_gpu_session, PcvModuleId_GPU, 3));
		g_emc_ok = R_SUCCEEDED(clkrstOpenSession(&g_emc_session, PcvModuleId_EMC, 3));
	}
	return g_clkrst_ok;
}

void switch_clocks_set_boost(bool p_boost) {
	g_boost = p_boost;
}

bool switch_clocks_boost_enabled() {
	return g_boost;
}

void switch_clocks_apply(bool p_docked) {
	if (!g_clkrst_ok || !g_boost) {
		return;
	}
	if (g_cpu_ok) {
		clkrstSetClockRate(&g_cpu_session, 1785000000);
	}
	if (g_gpu_ok) {
		clkrstSetClockRate(&g_gpu_session, p_docked ? 768000000 : 460800000);
	}
	if (g_emc_ok) {
		clkrstSetClockRate(&g_emc_session, p_docked ? 1600000000 : 1331200000);
	}
	printf("Boost clocks applied (%s: CPU 1785 MHz, GPU %d MHz).\n", p_docked ? "docked" : "handheld", p_docked ? 768 : 460);
	fflush(stdout);
}

// On-device shader compiles (drivers/deko3d/deko3d_uam.cpp) are long, purely
// CPU-bound and serialised; run them at the boost CPU clock and drop back to
// whatever was set before once none is in flight. No effect with
// --switch-clocks=boost (already at the top clock).
static int g_compile_boosts = 0;
static uint32_t g_compile_saved_hz = 0;
static pthread_mutex_t g_compile_boost_mutex = PTHREAD_MUTEX_INITIALIZER;

// Compiles in flight and when the last one ended (armGetSystemTick), for
// switch_clocks_poll's auto-sleep block. Any thread; read on the main thread.
static volatile int g_compiles_active = 0;
static volatile uint64_t g_compile_last_end_tick = 0;

// Main thread, every frame (DisplayServerSwitch::process_events), acting every 2 s:
// - boost clocks: the OS resets clocks on sleep/resume (and dock changes), so
//   re-apply them when the CPU clock is found below the boost rate.
// - auto-sleep: a first launch can compile shaders for 15+ minutes without any
//   input; the console then fell asleep mid-compile. Block auto-sleep while
//   compiling and for 60 s after the last compile.
void switch_clocks_poll(bool p_docked) {
	static uint64_t last_check = 0;
	const uint64_t now = armGetSystemTick();
	if (now - last_check < armNsToTicks(2000000000ULL)) {
		return;
	}
	last_check = now;

	if (g_clkrst_ok && g_boost && g_cpu_ok) {
		u32 hz = 0;
		if (R_SUCCEEDED(clkrstGetClockRate(&g_cpu_session, &hz)) && hz < 1785000000) {
			printf("Boost clocks were reset (CPU %u MHz), re-applying.\n", hz / 1000000);
			switch_clocks_apply(p_docked);
		}
	}

	static bool sleep_blocked = false;
	const bool want_block = g_compiles_active > 0 ||
			(g_compile_last_end_tick && now - g_compile_last_end_tick < armNsToTicks(60000000000ULL));
	if (want_block != sleep_blocked && R_SUCCEEDED(appletSetAutoSleepDisabled(want_block))) {
		sleep_blocked = want_block;
	}
}

extern "C" void switch_clocks_compile_begin(void) {
	__atomic_add_fetch(&g_compiles_active, 1, __ATOMIC_SEQ_CST);
	if (!g_clkrst_ok || !g_cpu_ok || g_boost) {
		return;
	}
	pthread_mutex_lock(&g_compile_boost_mutex);
	if (g_compile_boosts++ == 0) {
		u32 hz = 0;
		g_compile_saved_hz = R_SUCCEEDED(clkrstGetClockRate(&g_cpu_session, &hz)) ? hz : 1020000000;
		if (g_compile_saved_hz < 1785000000) {
			clkrstSetClockRate(&g_cpu_session, 1785000000);
		}
	}
	pthread_mutex_unlock(&g_compile_boost_mutex);
}

extern "C" void switch_clocks_compile_end(void) {
	g_compile_last_end_tick = armGetSystemTick();
	__atomic_sub_fetch(&g_compiles_active, 1, __ATOMIC_SEQ_CST);
	if (!g_clkrst_ok || !g_cpu_ok || g_boost) {
		return;
	}
	pthread_mutex_lock(&g_compile_boost_mutex);
	if (g_compile_boosts > 0 && --g_compile_boosts == 0 && g_compile_saved_hz && g_compile_saved_hz < 1785000000) {
		clkrstSetClockRate(&g_cpu_session, g_compile_saved_hz);
	}
	pthread_mutex_unlock(&g_compile_boost_mutex);
}

uint32_t switch_clocks_get_gpu_mhz() {
	if (!g_clkrst_ok || !g_gpu_ok) {
		return 0;
	}
	u32 hz = 0;
	if (R_FAILED(clkrstGetClockRate(&g_gpu_session, &hz))) {
		return 0;
	}
	return hz / 1000000;
}

void switch_clocks_shutdown() {
	if (!g_clkrst_ok) {
		return;
	}
	if (g_emc_ok) {
		clkrstCloseSession(&g_emc_session);
	}
	if (g_gpu_ok) {
		clkrstCloseSession(&g_gpu_session);
	}
	if (g_cpu_ok) {
		clkrstCloseSession(&g_cpu_session);
	}
	clkrstExit();
}
