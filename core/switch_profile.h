/**************************************************************************/
/*  switch_profile.h                                                      */
/**************************************************************************/
/* Switch port: opt-in load profiling (--switch-profile). Timed scopes   */
/* around resource loads and scene instancing log anything slower than   */
/* 20 ms, indented by nesting depth, so a slow startup shows which files */
/* and scenes the time goes to. Compiles to nothing on other platforms.  */
/**************************************************************************/

#ifndef SWITCH_PROFILE_H
#define SWITCH_PROFILE_H

#ifdef HORIZON_ENABLED

#include "core/os/os.h"
#include "core/print_string.h"
#include "core/ustring.h"

extern bool switch_profile_enabled; // platform/switch/os_switch.cpp

// Totals per kind + file type ("load .png"), counting every scope (not just the
// slow ones): count, and self time (excluding nested loads/instances).
void switch_profile_account(const char *p_what, const String &p_detail, uint64_t p_self_usec); // os_switch.cpp

struct SwitchProfileScope {
	static thread_local int depth;
	static thread_local uint64_t *child_usec; // Parent's accumulator for nested scopes.
	const char *what = nullptr;
	String detail;
	uint64_t t0 = 0;
	uint64_t children = 0;
	uint64_t *parent_children = nullptr;

	SwitchProfileScope(const char *p_what, const String &p_detail) {
		if (!switch_profile_enabled) {
			return;
		}
		what = p_what;
		detail = p_detail;
		t0 = OS::get_singleton()->get_ticks_usec();
		depth++;
		parent_children = child_usec;
		child_usec = &children;
	}
	~SwitchProfileScope() {
		if (!what) {
			return;
		}
		depth--;
		child_usec = parent_children;
		const uint64_t total = OS::get_singleton()->get_ticks_usec() - t0;
		if (parent_children) {
			*parent_children += total;
		}
		switch_profile_account(what, detail, total > children ? total - children : 0);
		const uint64_t ms = total / 1000;
		if (ms >= 20) {
			// Inner scopes print first; the indent shows what they were part of.
			print_line(vformat("[prof] %s%6d ms %s %s", String("  ").repeat(depth), (int)ms, what, detail));
		}
	}
};

#define SWITCH_PROFILE_SCOPE(m_what, m_detail) SwitchProfileScope _switch_profile_scope(m_what, m_detail)

#else

#define SWITCH_PROFILE_SCOPE(m_what, m_detail)

#endif // HORIZON_ENABLED

#endif // SWITCH_PROFILE_H
