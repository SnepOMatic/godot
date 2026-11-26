/**************************************************************************/
/*  switch_exit.c                                                         */
/**************************************************************************/
/* Switch port: HOME -> "Close software" (ported from the 3.x port).      */
/*                                                                        */
/* Without appletLockExit() Horizon terminates the process the moment the */
/* user closes the game, mid-frame: GPU work in flight, the swapchain     */
/* still attached, audio and render threads running. With deko3d/nvidia   */
/* that can hard-lock the console. So we lock exit at startup: the close  */
/* then arrives as an exit request (switch_exit_main_loop() returns       */
/* false), the engine shuts down normally (GPU idled, device destroyed),  */
/* and switch_exit_finish() unlocks, which lets Horizon close the app.    */
/*                                                                        */
/* Message poller: applet messages (the exit request among them) are only */
/* read by appletMainLoop(), which the main thread calls once per frame.  */
/* On-device shader compiles can keep the main thread away for minutes,   */
/* so when it hasn't been there for POLL_AFTER_NS a helper thread runs    */
/* appletMainLoop() in its place (never both at once: poll_mutex).        */
/*                                                                        */
/* Watchdog: if the clean shutdown hangs (or a compile is still running), */
/* the game could never be closed. After SWITCH_EXIT_TIMEOUT_NS the       */
/* watchdog flushes the log, pauses every engine thread (main included)   */
/* so nothing new reaches the GPU, gives in-flight work a moment to       */
/* drain, and unlocks anyway. Shader cache files are written atomically   */
/* (temp file + rename), so a forced close never leaves a half-written    */
/* one behind.                                                            */
/**************************************************************************/

#include <stdatomic.h>
#include <stdio.h>
#include <switch.h>

#define SWITCH_EXIT_TIMEOUT_NS (8000000000ULL)
#define SWITCH_EXIT_POLL_AFTER_NS (1000000000ULL)
#define SWITCH_EXIT_POLL_EVERY_NS (200000000ULL)

int godot_switch_pause_stray_threads(void); // switch_mbedtls_entropy.c (thread wrapper)
void godot_switch_exit_trace(const char *p_msg); // switch_mbedtls_entropy.c
void switch_log_flush(void); // core/io/logger.cpp

static AppletHookCookie exit_hook_cookie;
static atomic_bool exit_locked = false;
static atomic_bool exit_requested = false;
static atomic_bool exit_done = false;
static Thread watchdog_thread;
static Thread poller_thread;
static atomic_bool poller_running = false;
static Mutex poll_mutex;
static atomic_ullong main_loop_tick = 0; // armGetSystemTick() of the main thread's last visit.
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
	switch_log_flush(); // Before pausing: a paused thread could hold the file lock.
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

static void _switch_exit_poller(void *p_arg) {
	(void)p_arg;
	const u64 poll_after_ticks = armNsToTicks(SWITCH_EXIT_POLL_AFTER_NS);
	while (atomic_load(&poller_running) && !atomic_load(&exit_requested)) {
		svcSleepThread(SWITCH_EXIT_POLL_EVERY_NS);
		if (armGetSystemTick() - atomic_load(&main_loop_tick) < poll_after_ticks) {
			continue; // The main thread reads the messages itself.
		}
		if (!mutexTryLock(&poll_mutex)) {
			continue;
		}
		// May block here while the game is in the background (focus
		// handling), like the main thread would; the main thread then waits
		// on poll_mutex at its next visit, i.e. it's suspended as usual.
		if (!appletMainLoop()) {
			atomic_store(&exit_requested, true); // Also set by the hook; covers unlocked mode.
		}
		mutexUnlock(&poll_mutex);
	}
}

// Call once at startup, in application mode only.
void switch_exit_begin(void) {
	if (R_FAILED(appletLockExit())) {
		return;
	}
	atomic_store(&exit_locked, true);
	main_thread = threadGetCurHandle();
	mutexInit(&poll_mutex);
	atomic_store(&main_loop_tick, armGetSystemTick());
	appletHook(&exit_hook_cookie, _switch_exit_hook, NULL);
	atomic_store(&poller_running, true);
	if (R_SUCCEEDED(threadCreate(&poller_thread, _switch_exit_poller, NULL, NULL, 0x4000, 0x2C, -2))) {
		threadStart(&poller_thread);
	} else {
		atomic_store(&poller_running, false);
	}
}

// The main loop's appletMainLoop(): false once the game should quit.
bool switch_exit_main_loop(void) {
	if (atomic_load(&exit_requested)) {
		return false;
	}
	if (!atomic_load(&exit_locked)) {
		return appletMainLoop();
	}
	mutexLock(&poll_mutex);
	const bool keep_running = appletMainLoop();
	atomic_store(&main_loop_tick, armGetSystemTick());
	mutexUnlock(&poll_mutex);
	if (!keep_running) {
		atomic_store(&exit_requested, true);
	}
	return keep_running && !atomic_load(&exit_requested);
}

// True once HOME -> Close was chosen.
bool switch_exit_requested(void) {
	return atomic_load(&exit_requested);
}

// Call after the engine has shut down. If the user closed the game from HOME,
// this ends the process (instead of returning to hbmenu).
void switch_exit_finish(void) {
	if (!atomic_load(&exit_locked)) {
		return;
	}
	if (atomic_exchange(&poller_running, false)) {
		threadWaitForExit(&poller_thread);
		threadClose(&poller_thread);
	}
	if (atomic_exchange(&exit_done, true)) {
		return;
	}
	appletUnhook(&exit_hook_cookie);
	if (atomic_load(&exit_requested)) {
		godot_switch_exit_trace("clean shutdown done, closing");
	}
	switch_log_flush();
	appletUnlockExit();
}
