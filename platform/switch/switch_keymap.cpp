/**************************************************************************/
/*  switch_keymap.cpp                                                     */
/**************************************************************************/
/* Switch port: joypad -> keyboard mapper. See switch_keymap.h.           */
/**************************************************************************/

#include "switch_keymap.h"

#include "core/input/input_event.h"
#include "core/input/input_map.h"
#include "core/os/keyboard.h"
#include "core/string/print_string.h"

#include <stdio.h>
#include <string.h>

static char keymap_path[1024] = "";

void switch_keymap_set_path(const char *p_path) {
	snprintf(keymap_path, sizeof keymap_path, "%s", p_path ? p_path : "");
}

struct KeymapInput {
	const char *name;
	u64 button;
	int stick;
	int dir;
};

static const KeymapInput keymap_inputs[] = {
	{ "A", HidNpadButton_A, -1, 0 },
	{ "B", HidNpadButton_B, -1, 0 },
	{ "X", HidNpadButton_X, -1, 0 },
	{ "Y", HidNpadButton_Y, -1, 0 },
	{ "L", HidNpadButton_L, -1, 0 },
	{ "R", HidNpadButton_R, -1, 0 },
	{ "ZL", HidNpadButton_ZL, -1, 0 },
	{ "ZR", HidNpadButton_ZR, -1, 0 },
	{ "Plus", HidNpadButton_Plus, -1, 0 },
	{ "Minus", HidNpadButton_Minus, -1, 0 },
	{ "Up", HidNpadButton_Up, -1, 0 },
	{ "Down", HidNpadButton_Down, -1, 0 },
	{ "Left", HidNpadButton_Left, -1, 0 },
	{ "Right", HidNpadButton_Right, -1, 0 },
	{ "LStick", HidNpadButton_StickL, -1, 0 },
	{ "RStick", HidNpadButton_StickR, -1, 0 },
	{ "LStickUp", 0, 0, 0 },
	{ "LStickDown", 0, 0, 1 },
	{ "LStickLeft", 0, 0, 2 },
	{ "LStickRight", 0, 0, 3 },
	{ "RStickUp", 0, 1, 0 },
	{ "RStickDown", 0, 1, 1 },
	{ "RStickLeft", 0, 1, 2 },
	{ "RStickRight", 0, 1, 3 },
};

static uint32_t keymap_find_key(const String &p_name) {
	Key code = find_keycode(p_name);
	if (code == Key::NONE && p_name.nocasecmp_to("Control") == 0) {
		code = Key::CTRL; // Godot 3 spelling.
	}
	return (uint32_t)code;
}

static bool keymap_truthy(const String &p_value) {
	const String v = p_value.to_lower();
	return v == "yes" || v == "true" || v == "on" || v == "1";
}

void SwitchKeymap::load() {
	bindings.clear();
	if (!keymap_path[0]) {
		return;
	}
	FILE *f = fopen(keymap_path, "r");
	if (!f) {
		return;
	}
	bool enabled = true;
	Vector<Binding> parsed;
	char line[256];
	int line_no = 0;
	while (fgets(line, sizeof line, f)) {
		line_no++;
		String s = String::utf8(line);
		const int hash = s.find("#");
		if (hash >= 0) {
			s = s.substr(0, hash);
		}
		s = s.strip_edges();
		if (s.is_empty()) {
			continue;
		}
		const int eq = s.find("=");
		if (eq < 0) {
			print_line(vformat("[keymap] line %d: expected <button> = <key>", line_no));
			continue;
		}
		const String name = s.substr(0, eq).strip_edges();
		const String value = s.substr(eq + 1, s.length()).strip_edges();
		if (name.nocasecmp_to("enabled") == 0) {
			enabled = keymap_truthy(value);
			continue;
		}
		if (name.nocasecmp_to("joypad") == 0) {
			send_joypad = keymap_truthy(value);
			continue;
		}
		if (value.is_empty() || value.nocasecmp_to("None") == 0) {
			continue;
		}
		const KeymapInput *in = nullptr;
		for (const KeymapInput &k : keymap_inputs) {
			if (name.nocasecmp_to(k.name) == 0) {
				in = &k;
				break;
			}
		}
		if (!in) {
			print_line(vformat("[keymap] line %d: unknown Switch button '%s'", line_no, name));
			continue;
		}
		const uint32_t sc = keymap_find_key(value);
		if (sc == 0) {
			print_line(vformat("[keymap] line %d: unknown key '%s'", line_no, value));
			continue;
		}
		Binding b;
		b.button = in->button;
		b.stick = in->stick;
		b.dir = in->dir;
		b.scancode = sc;
		parsed.push_back(b);
	}
	fclose(f);

	if (!enabled) {
		send_joypad = true;
		print_line(vformat("[keymap] %s: disabled", keymap_path));
		return;
	}
	bindings = parsed;
	print_line(vformat("[keymap] %s: %d mapping(s), joypad events %s", keymap_path, bindings.size(), send_joypad ? "on" : "off"));
}

void SwitchKeymap::_send(Input *p_input, uint32_t p_scancode, bool p_pressed) {
	int *refs = key_refs.getptr(p_scancode);
	int count = refs ? *refs : 0;
	const int before = count;
	count += p_pressed ? 1 : -1;
	if (count < 0) {
		count = 0;
	}
	key_refs[p_scancode] = count;
	if ((before == 0) == (count == 0)) {
		return; // Another input still holds this key, or it was already up.
	}

	const Key key = (Key)p_scancode;
	Ref<InputEventKey> ev;
	ev.instantiate();
	ev->set_device(InputEvent::DEVICE_ID_KEYBOARD);
	ev->set_keycode(key);
	ev->set_physical_keycode(key);
	ev->set_key_label(key);
	ev->set_pressed(p_pressed);
	if (p_pressed) {
		// Text the key would type (lower case, no modifiers), for LineEdit etc.
		if (key >= Key::A && key <= Key::Z) {
			ev->set_unicode(p_scancode - (uint32_t)Key::A + 'a');
		} else if ((key >= Key::KEY_0 && key <= Key::KEY_9) || key == Key::SPACE) {
			ev->set_unicode(p_scancode);
		}
	}
	p_input->parse_input_event(ev);
}

void SwitchKeymap::_log_game_actions() {
	// What the game listens for, so a keymap can be written without the source.
	InputMap *im = InputMap::get_singleton();
	if (!im) {
		return;
	}
	TypedArray<StringName> actions = im->get_actions();
	actions.sort();
	print_line("[keymap] game input actions (keys | joypad):");
	for (int i = 0; i < actions.size(); i++) {
		const StringName action = actions[i];
		const List<Ref<InputEvent>> *events = im->action_get_events(action);
		if (!events) {
			continue;
		}
		String keys;
		int joy = 0;
		for (const Ref<InputEvent> &e : *events) {
			Ref<InputEventKey> k = e;
			if (k.is_valid()) {
				Key code = k->get_keycode() != Key::NONE ? k->get_keycode() : k->get_physical_keycode();
				if (code == Key::NONE) {
					code = k->get_key_label();
				}
				keys += (keys.is_empty() ? "" : ", ") + keycode_get_string(code);
			} else if (Ref<InputEventJoypadButton>(e).is_valid() || Ref<InputEventJoypadMotion>(e).is_valid()) {
				joy++;
			}
		}
		if (String(action).begins_with("ui_") && joy > 0) {
			continue; // Godot's defaults; the pad already drives these.
		}
		print_line(vformat("[keymap]   %s: %s | %s", action, keys.is_empty() ? String("-") : keys, joy ? itos(joy) + " joypad" : String("NO JOYPAD")));
	}
}

void SwitchKeymap::process(Input *p_input, PadState *p_pad) {
	if (!actions_logged) {
		actions_logged = true;
		_log_game_actions();
	}
	if (bindings.is_empty()) {
		return;
	}
	const u64 buttons = padGetButtons(p_pad);
	const HidAnalogStickState sticks[2] = { padGetStickPos(p_pad, 0), padGetStickPos(p_pad, 1) };
	for (int i = 0; i < bindings.size(); i++) {
		Binding &b = bindings.write[i];
		bool now;
		if (b.stick < 0) {
			now = (buttons & b.button) != 0;
		} else {
			const HidAnalogStickState &st = sticks[b.stick];
			float v;
			switch (b.dir) {
				case 0: v = st.y / 32767.0f; break;
				case 1: v = -st.y / 32767.0f; break;
				case 2: v = -st.x / 32767.0f; break;
				default: v = st.x / 32767.0f; break;
			}
			// Hysteresis so a stick resting near the edge doesn't chatter.
			now = b.held ? v > 0.35f : v > 0.5f;
		}
		if (now != b.held) {
			b.held = now;
			_send(p_input, b.scancode, now);
		}
	}
}
