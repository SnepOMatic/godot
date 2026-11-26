/**************************************************************************/
/*  godot_switch.cpp                                                      */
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

#include "switch_wrapper.h"
#include <limits.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <zlib.h>

#include "main/main.h"
#include "switch_keymap.h"
#include "os_switch.h"

#include <string.h>

#ifdef DEKO3D_ENABLED
#include "drivers/deko3d/deko3d_selftest.h"
#include "drivers/deko3d/rasterizer_deko3d.h"
#endif

extern bool switch_file_log; // os_switch.cpp
extern bool switch_render_thread_explicit; // os_switch.cpp
extern bool switch_physics_thread; // os_switch.cpp
extern bool switch_profile_enabled; // os_switch.cpp: --switch-profile
void switch_profile_begin(); // os_switch.cpp
extern const char *switch_log_path; // os_switch.cpp
extern bool switch_buttons_by_label; // joypad_switch.cpp: --switch-buttons=

#define FB_WIDTH 1280
#define FB_HEIGHT 720

// platform/switch thread wrapper (C).
extern "C" int godot_switch_pause_stray_threads(void);
extern "C" void godot_switch_exit_trace(const char *p_msg);
extern "C" void switch_exit_begin(void); // switch_exit.c: HOME -> Close handling
extern "C" void switch_exit_finish(void);
extern "C" void switch_log_flush(void); // os_switch.cpp

extern "C" u64 switch_module_base(void); // switch_crash_handler.c
extern String switch_startup_note; // os_switch.cpp: printed once logging is up.

// --- Performance mode (--switch-clocks=boost), mirrors godot-switch ---
// Boost-profile clocks: CPU 1785 MHz, GPU 768 (docked) / 460.8 (handheld) MHz,
// EMC 1600 / 1331.2 MHz. Re-applied by OS_Switch::run on dock/undock.
static ClkrstSession g_cpu_session, g_gpu_session, g_emc_session;
static bool g_clkrst_ok = false, g_cpu_ok = false, g_gpu_ok = false, g_emc_ok = false;
static bool g_clocks_boost = false;

bool switch_clocks_boost_enabled() {
	return g_clocks_boost;
}

void switch_clocks_apply(bool p_docked) {
	if (!g_clkrst_ok || !g_clocks_boost) {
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
}

uint32_t switch_clocks_get_gpu_mhz() {
	u32 hz = 0;
	if (!g_clkrst_ok || !g_gpu_ok || R_FAILED(clkrstGetClockRate(&g_gpu_session, &hz))) {
		return 0;
	}
	return hz / 1000000;
}

static void switch_clocks_boost() {
	if (!g_clkrst_ok) {
		g_clkrst_ok = R_SUCCEEDED(clkrstInitialize());
		if (g_clkrst_ok) {
			g_cpu_ok = R_SUCCEEDED(clkrstOpenSession(&g_cpu_session, PcvModuleId_CpuBus, 3));
			g_gpu_ok = R_SUCCEEDED(clkrstOpenSession(&g_gpu_session, PcvModuleId_GPU, 3));
			g_emc_ok = R_SUCCEEDED(clkrstOpenSession(&g_emc_session, PcvModuleId_EMC, 3));
		}
	}
	g_clocks_boost = true;
	switch_clocks_apply(appletGetOperationMode() == AppletOperationMode_Console);
}

static void switch_clocks_shutdown() {
	if (!g_clkrst_ok) {
		return;
	}
	// Closing the sessions hands the clocks back to the system's profile.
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
	g_clkrst_ok = false;
}

int main(int argc, char *argv[]) {
	socketInitializeDefault();
	nxlinkStdio();

	romfsInit();

	int apptype = appletGetAppletType();
	if (apptype != AppletType_Application && apptype != AppletType_SystemApplication) {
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
			memset(compressed_splash, 0, splash_size);
			fseek(splash, 0, SEEK_SET);

			fread(compressed_splash, 1, splash_size, splash);
			fclose(splash);

			memset(framebuf, 0, stride * FB_HEIGHT);

			struct z_stream_s stream;
			memset(&stream, 0, sizeof(stream));
			stream.zalloc = NULL;

			stream.zfree = NULL;
			stream.next_in = compressed_splash;
			stream.avail_in = splash_size;
			stream.next_out = (u8 *)framebuf;
			stream.avail_out = stride * FB_HEIGHT;

			if (inflateInit2(&stream, 16 + MAX_WBITS) == Z_OK) {
				int err = 0;
				if ((err = inflate(&stream, 0)) != Z_STREAM_END) {
					// idk
				}

				inflateEnd(&stream);
			}
		} else {
			// this REALLY shouldn't fail. Hm.
		}

		framebufferEnd(&fb);

		// set up input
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

		romfsExit();
		socketExit();

		return 0;
	}

	// HOME -> "Close software" becomes an exit request we shut down cleanly for,
	// instead of Horizon killing the process mid-frame (see switch_exit.c).
	switch_exit_begin();

	// Command line, matching the Godot 4 Switch port (run_game.sh etc.):
	//   --rendering-driver deko3d|opengl3|gles3|gles2   (also --rendering-driver=X)
	//   --rendering-method <any>                         (accepted, ignored: Godot 3 has one 2D/3D path per driver)
	//   --log-file <path>                                (all Godot output to a file, flushed per line)
	//   --switch-dksh <path> / --switch-dksh=<path>      (accepted, ignored: Godot 3 compiles shaders on device)
	// plus Godot-3-only extras: --deko3d (= --rendering-driver deko3d), --switch-log,
	// --deko3d-selftest. These are consumed here; everything else goes to Main.
	char **main_argv = (char **)malloc(sizeof(char *) * (argc + 2));
	int main_argc = 0;
	main_argv[main_argc++] = argv[0];
	const char *keymap_arg = nullptr;
	const char *main_pack_arg = nullptr;
	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];
		const char *value = nullptr;
		bool consumed = true;
		if (strncmp(a, "--rendering-driver=", 19) == 0) {
			value = a + 19;
		} else if (strcmp(a, "--rendering-driver") == 0 && i + 1 < argc) {
			value = argv[++i];
		}
		if (value) {
			if (strcmp(value, "deko3d") == 0) {
#ifdef DEKO3D_ENABLED
				switch_use_deko3d = true;
#else
				printf("Switch: this build has no deko3d renderer (build with deko3d=yes); using GL.\n");
#endif
			} else if (strcmp(value, "gles2") == 0 || strcmp(value, "GLES2") == 0) {
				main_argv[main_argc++] = (char *)"--video-driver";
				main_argv[main_argc++] = (char *)"GLES2";
			} else {
				// opengl3 / gles3 / anything else: the GLES3 renderer (the default).
				main_argv[main_argc++] = (char *)"--video-driver";
				main_argv[main_argc++] = (char *)"GLES3";
			}
			continue;
		}
		if (strcmp(a, "--rendering-method") == 0 && i + 1 < argc) {
			i++;
		} else if (strncmp(a, "--rendering-method=", 19) == 0) {
		} else if (strcmp(a, "--log-file") == 0 && i + 1 < argc) {
			switch_file_log = true;
			switch_log_path = argv[++i];
		} else if (strcmp(a, "--switch-dksh") == 0 && i + 1 < argc) {
			i++;
		} else if (strncmp(a, "--switch-dksh=", 14) == 0) {
		} else if (strcmp(a, "--switch-profile") == 0) {
			switch_profile_enabled = true;
		} else if (strcmp(a, "--switch-physics-thread") == 0) {
			switch_physics_thread = true;
		} else if (strcmp(a, "--switch-log") == 0) {
			switch_file_log = true;
#ifdef DEKO3D_ENABLED
		} else if (strcmp(a, "--deko3d") == 0) {
			switch_use_deko3d = true;
		} else if (strcmp(a, "--deko3d-selftest") == 0) {
			const int rc = deko3d_selftest_run();
			romfsExit();
			socketExit();
			return rc;
#endif
		} else if (strncmp(a, "--switch-buttons=", 17) == 0) {
			// positional: Switch B (bottom) = joypad button 0, SDL-style.
			// labels (default): Switch A = button 0 ("A" in Xbox-style prompts).
			switch_buttons_by_label = strcmp(a + 17, "positional") != 0;
		} else if (strcmp(a, "--switch-clocks=boost") == 0) {
			// The picker's "Performance mode": boost-profile clocks (same values as the
			// Godot 4 port). More speed, more power draw / heat in handheld mode.
			switch_clocks_boost();
		} else if ((strcmp(a, "--switch-keymap") == 0 && i + 1 < argc) || strncmp(a, "--switch-keymap=", 16) == 0) {
			keymap_arg = a[15] == '=' ? a + 16 : argv[++i];
		} else {
			if (strcmp(a, "--main-pack") == 0 && i + 1 < argc) {
				main_pack_arg = argv[i + 1]; // Passed on to Main; only peeked at for <pck>.keymap.
			}
			if (strcmp(a, "--render-thread") == 0) {
				switch_render_thread_explicit = true; // Passed on to Main as usual.
			}
			consumed = false;
		}
		if (!consumed) {
			main_argv[main_argc++] = argv[i];
		}
	}
	main_argv[main_argc] = nullptr;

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

	OS_Switch os;
	os.set_executable_path(argv[0]);
	{
		// Where the NRO is loaded, for GDB (scripts/switch_gdb_profile.py) and for
		// decoding addresses by hand. Printed once the log exists (Main::setup).
		char base_msg[96];
		snprintf(base_msg, sizeof base_msg, "Switch: module base 0x%llx (GDB: add-symbol-file <elf> -o 0x%llx)", (unsigned long long)switch_module_base(), (unsigned long long)switch_module_base());
		switch_startup_note = base_msg;
	}

	char *cwd = (char *)malloc(PATH_MAX);
	getcwd(cwd, PATH_MAX);

	Error err = Main::setup(main_argv[0], main_argc - 1, &main_argv[1]);
	if (err != OK) {
		free(cwd);

		switch_clocks_shutdown();
		socketExit();
		switch_exit_finish();
		return 255;
	}

	switch_profile_begin(); // After Main::setup (script languages exist), before autoloads load.
	if (Main::start()) {
		os.run(); // it is actually the OS that decides how to run
	}
	godot_switch_exit_trace("main loop finished, Main::cleanup() starting");
	Main::cleanup();
	{
		const int paused = godot_switch_pause_stray_threads();
		char msg[96];
		snprintf(msg, sizeof msg, "Main::cleanup() done; paused %d stray thread(s)", paused);
		godot_switch_exit_trace(msg);
	}

	chdir(cwd);
	free(cwd);

	switch_clocks_shutdown();
	romfsExit();
	socketExit();
	godot_switch_exit_trace("returning from main");
	switch_log_flush(); // The process may end in switch_exit_finish, before the logger closes.
	switch_exit_finish(); // Closed from HOME: the process ends here.
	return os.get_exit_code();
}
