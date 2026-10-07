/**************************************************************************/
/*  godot_switch.cpp                                                      */
/**************************************************************************/

#include "switch_wrapper.h"

#include <limits.h>
#include <sys/stat.h>
#include <stdio.h>
#include <string.h>
#include <locale.h>
#include <stdlib.h>
#include <unistd.h>
#include <zlib.h>

#include "main/main.h"
#include "os_switch.h"
#include "switch_clocks.h"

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
	char **args = (char **)malloc(sizeof(char *) * argc);
	int arg_count = 0;
	for (int i = 1; i < argc; i++) {
		const char *prefix = "--switch-os-name=";
		const char *dksh_prefix = "--switch-dksh=";
		if (strncmp(argv[i], prefix, strlen(prefix)) == 0) {
			os.set_reported_os_name(String::utf8(argv[i] + strlen(prefix)));
		} else if (strncmp(argv[i], dksh_prefix, strlen(dksh_prefix)) == 0) {
			// Path to the baked DKSH shader cache for this game (set by the
			// engine-picker when a .god / <pck>.dksh is present). The deko3d
			// shader system loads modules from here instead of compiling.
			String dksh_path = String::utf8(argv[i] + strlen(dksh_prefix));
			os.set_dksh_cache_path(dksh_path);
			// Exposed to ProjectSettings (core) via the environment so it can be
			// overlaid as a resource pack right after the main pack loads, without
			// core depending on the Switch OS type.
			os.set_environment("GODOT_DEKO3D_SHADER_CACHE", dksh_path);
		} else if (strcmp(argv[i], "--switch-perf") == 0) {
			os.perf_logging = true;
		} else if (strcmp(argv[i], "--switch-clocks=boost") == 0) {
			if (has_clkrst) {
				switch_clocks_set_boost(true);
				switch_clocks_apply(appletGetOperationMode() == AppletOperationMode_Console);
			}
		} else {
			args[arg_count++] = argv[i];
		}
	}

	Error err = Main::setup(argv[0], arg_count, args);
	free(args);
	if (err != OK) {
		romfsExit();
		socketExit();
		if (err == ERR_HELP) {
			return EXIT_SUCCESS;
		}
		return EXIT_FAILURE;
	}

	if (Main::start() == EXIT_SUCCESS) {
		os.run();
	} else {
		os.set_exit_code(EXIT_FAILURE);
	}
	Main::cleanup();

	if (has_clkrst) {
		switch_clocks_shutdown();
	}

	romfsExit();
	socketExit();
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
