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
#include "os_switch.h"

#include <string.h>

#ifdef DEKO3D_ENABLED
#include "drivers/deko3d/deko3d_selftest.h"
#include "drivers/deko3d/rasterizer_deko3d.h"
#endif

extern bool switch_file_log; // os_switch.cpp
extern const char *switch_log_path; // os_switch.cpp

#define FB_WIDTH 1280
#define FB_HEIGHT 720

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
		} else {
			consumed = false;
		}
		if (!consumed) {
			main_argv[main_argc++] = argv[i];
		}
	}
	main_argv[main_argc] = nullptr;

	OS_Switch os;
	os.set_executable_path(argv[0]);

	char *cwd = (char *)malloc(PATH_MAX);
	getcwd(cwd, PATH_MAX);

	Error err = Main::setup(main_argv[0], main_argc - 1, &main_argv[1]);
	if (err != OK) {
		free(cwd);

		socketExit();
		return 255;
	}

	if (Main::start()) {
		os.run(); // it is actually the OS that decides how to run
	}
	Main::cleanup();

	chdir(cwd);
	free(cwd);

	romfsExit();
	socketExit();
	return os.get_exit_code();
}
