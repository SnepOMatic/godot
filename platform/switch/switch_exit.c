/**************************************************************************/
/*  switch_exit.c                                                         */
/**************************************************************************/
/* Switch port: HOME -> "Close software".                                 */
/*                                                                        */
/* Without appletLockExit() Horizon terminates the process the moment the */
/* user closes the game, mid-frame: GPU work in flight, the swapchain     */
/* still attached, audio and render threads running. With deko3d/nvidia   */
/* that can hard-lock the console. So we lock exit at startup: the close  */
/* then arrives as an exit request (appletMainLoop() returns false), the  */
/* engine shuts down normally (GPU idled, device destroyed), and          */
/* switch_exit_finish() unlocks, which lets Horizon close the app.        */
/*                                                                        */
/* Watchdog: if the clean shutdown hangs, the game could never be closed. */
/* After SWITCH_EXIT_TIMEOUT_NS the watchdog pauses every engine thread   */
/* (main included) so nothing new reaches the GPU, gives in-flight work a */
/* moment to drain, and unlocks anyway.                                    */
/**************************************************************************/

#include <stdatomic.h>
#include <stdio.h>
#include <switch.h>

#define SWITCH_EXIT_TIMEOUT_NS (8000000000ULL)

int godot_switch_pause_stray_threads(void); // switch_thread_wrap.c
void godot_switch_exit_trace(const char *p_msg); // switch_thread_wrap.c

static AppletHookCookie exit_hook_cookie;
static atomic_bool exit_locked = false;
static atomic_bool exit_requested = false;
static atomic_bool exit_done = false;
static Thread watchdog_thread;
static Handle main_thread = INVALID_HANDLE;

static void _switch_exit_watchdog(void *p_arg) {
	(void)p_arg;
	for (u64 waited = 0; waited < SWITCH_EXIT_TIMEOUT_NS; waited += 100000000ULL) {
		if (atomic_load(&exit_done)) {
			return;
		}
		svcSleepThread(100000000ULL);
	}
	if (atomic_load(&exit_done)) {
		return;
	}
	godot_switch_exit_trace("exit watchdog: clean shutdown took too long, forcing the close");
	// Stop everything that could still submit GPU work, then let it drain.
	if (main_thread != INVALID_HANDLE) {
		svcSetThreadActivity(main_thread, ThreadActivity_Paused);
	}
	char msg[96];
	snprintf(msg, sizeof msg, "exit watchdog: paused main + %d engine thread(s)", godot_switch_pause_stray_threads());
	godot_switch_exit_trace(msg);
	svcSleepThread(250000000ULL);
	atomic_store(&exit_done, true);
	appletUnlockExit(); // Exit was requested, so Horizon closes us here.
	for (;;) {
		svcSleepThread(1000000000ULL);
	}
}

static void _switch_exit_hook(AppletHookType p_hook, void *p_param) {
	(void)p_param;
	if (p_hook != AppletHookType_OnExitRequest || atomic_exchange(&exit_requested, true)) {
		return;
	}
	godot_switch_exit_trace("HOME close requested: shutting down cleanly");
	// Own libnx thread (not pthread): not in the engine's thread list, so the
	// watchdog never pauses itself. Small stack, any core.
	if (R_SUCCEEDED(threadCreate(&watchdog_thread, _switch_exit_watchdog, NULL, NULL, 0x4000, 0x2C, -2))) {
		threadStart(&watchdog_thread);
	}
}

// Call once at startup, in application mode only.
void switch_exit_begin(void) {
	if (R_FAILED(appletLockExit())) {
		return;
	}
	atomic_store(&exit_locked, true);
	main_thread = threadGetCurHandle();
	appletHook(&exit_hook_cookie, _switch_exit_hook, NULL);
}

// True once HOME -> Close was chosen.
bool switch_exit_requested(void) {
	return atomic_load(&exit_requested);
}

// Call after the engine has shut down. If the user closed the game from HOME,
// this ends the process (instead of returning to hbmenu).
void switch_exit_finish(void) {
	if (!atomic_load(&exit_locked) || atomic_exchange(&exit_done, true)) {
		return;
	}
	appletUnhook(&exit_hook_cookie);
	if (atomic_load(&exit_requested)) {
		godot_switch_exit_trace("clean shutdown done, closing");
	}
	appletUnlockExit();
}
