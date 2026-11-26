/**************************************************************************/
/*  switch_thread_wrap.c                                                  */
/**************************************************************************/
/* Linked with -Wl,--wrap=pthread_create (platform/switch/detect.py).     */
/*                                                                        */
/* 1. Core spreading. libnx creates pthreads on the process's default     */
/*    core (the main thread's core 0) with an affinity of just that core, */
/*    so every Godot thread (loading, audio, physics, workers) shares one  */
/*    core while cores 1 and 2 idle. Each new thread gets an ideal core    */
/*    round-robin over the application cores (starting away from the main  */
/*    thread) and affinity to all three, so the scheduler can balance.     */
/*    Threads that pin themselves later keep their own setting.           */
/* 2. Stack size. devkitA64 pthreads default to small stacks; give every  */
/*    thread at least 2 MB, like the Godot 4 port.                         */
/**************************************************************************/

#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <switch.h>

#define GODOT_SWITCH_MIN_THREAD_STACK (2u * 1024u * 1024u)
#define GODOT_SWITCH_CORE_MASK 0x7u // Cores 0-2 (core 3 belongs to the system).

int __real_pthread_create(pthread_t *thread, const pthread_attr_t *attr, void *(*start_routine)(void *), void *arg);

typedef struct {
	void *(*start_routine)(void *);
	void *arg;
	int core;
} GodotSwitchThreadStart;

// ---------------------------------------------------------------------------
// Stray-thread handling at exit.
//
// Threads a game starts and never joins keep running after Main::cleanup(): on
// the Switch an NRO "exits" by returning to the homebrew loader *inside the same
// process*, so they're never killed. They then run game/engine code against
// freed memory -> the app hangs on exit (has to be killed) or takes Atmosphere
// down with it. Every thread is registered here (by the trampoline), and the
// ones still alive after cleanup are paused for good before main returns.

#define GODOT_SWITCH_MAX_TRACKED_THREADS 128
static Mutex _godot_switch_threads_lock;
static Handle _godot_switch_threads[GODOT_SWITCH_MAX_TRACKED_THREADS];

static void _godot_switch_thread_register(Handle p_handle, bool p_add) {
	mutexLock(&_godot_switch_threads_lock);
	for (int i = 0; i < GODOT_SWITCH_MAX_TRACKED_THREADS; i++) {
		if (p_add ? _godot_switch_threads[i] == 0 : _godot_switch_threads[i] == p_handle) {
			_godot_switch_threads[i] = p_add ? p_handle : 0;
			break;
		}
	}
	mutexUnlock(&_godot_switch_threads_lock);
}

// Pauses every registered thread except the caller. Returns how many.
int godot_switch_pause_stray_threads(void) {
	int count = 0;
	const Handle self = threadGetCurHandle();
	mutexLock(&_godot_switch_threads_lock);
	for (int i = 0; i < GODOT_SWITCH_MAX_TRACKED_THREADS; i++) {
		const Handle h = _godot_switch_threads[i];
		if (h != 0 && h != self && R_SUCCEEDED(svcSetThreadActivity(h, ThreadActivity_Paused))) {
			count++;
		}
	}
	mutexUnlock(&_godot_switch_threads_lock);
	return count;
}

// Appends a line to sdmc:/godot/exit_trace.txt (plain stdio: works after the
// engine's loggers are gone). Truncated by the first call of each run.
void godot_switch_exit_trace(const char *p_msg) {
	static bool first = true;
	FILE *f = fopen("sdmc:/godot/exit_trace.txt", first ? "w" : "a");
	first = false;
	if (f) {
		fprintf(f, "%s\n", p_msg);
		fclose(f);
	}
}

// libnx hook: runs after static destructors, just before services are closed.
void userAppExit(void) {
	godot_switch_exit_trace("userAppExit: static destructors done, closing services");
}

static void *_godot_switch_thread_trampoline(void *p_data) {
	GodotSwitchThreadStart start = *(GodotSwitchThreadStart *)p_data;
	free(p_data);
	svcSetThreadCoreMask(CUR_THREAD_HANDLE, start.core, GODOT_SWITCH_CORE_MASK); // Best effort.
	const Handle self = threadGetCurHandle();
	_godot_switch_thread_register(self, true);
	void *ret = start.start_routine(start.arg);
	_godot_switch_thread_register(self, false);
	return ret;
}

static int _godot_switch_next_core = 0;

int __wrap_pthread_create(pthread_t *thread, const pthread_attr_t *attr, void *(*start_routine)(void *), void *arg) {
	pthread_attr_t local;
	if (attr != NULL) {
		local = *attr;
	} else {
		pthread_attr_init(&local);
	}

	size_t stack_size = 0;
	pthread_attr_getstacksize(&local, &stack_size);
	if (stack_size < GODOT_SWITCH_MIN_THREAD_STACK) {
		pthread_attr_setstacksize(&local, GODOT_SWITCH_MIN_THREAD_STACK);
	}

	int result;
	GodotSwitchThreadStart *start = (GodotSwitchThreadStart *)malloc(sizeof(GodotSwitchThreadStart));
	if (start) {
		start->start_routine = start_routine;
		start->arg = arg;
		// Ideal cores 1, 2, 1, 2, ...: core 0 is the main thread's. The affinity
		// mask still includes core 0, so the scheduler can use it when it's idle.
		start->core = 1 + (__atomic_fetch_add(&_godot_switch_next_core, 1, __ATOMIC_RELAXED) & 1);
		result = __real_pthread_create(thread, &local, _godot_switch_thread_trampoline, start);
		if (result != 0) {
			free(start);
		}
	} else {
		result = __real_pthread_create(thread, &local, start_routine, arg);
	}

	if (attr == NULL) {
		pthread_attr_destroy(&local);
	}
	return result;
}
