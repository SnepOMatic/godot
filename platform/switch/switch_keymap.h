/**************************************************************************/
/*  switch_keymap.h                                                       */
/**************************************************************************/
/* Switch port: joypad -> keyboard mapper, for games that only read the   */
/* keyboard. A plain-text file next to the game (<game>.pck.keymap, or    */
/* --switch-keymap <path>) maps Switch buttons and stick directions to    */
/* Godot key names; player 1's pad then also sends those key events.     */
/* engine-picker writes the file (Y on a game -> Controls).              */
/*                                                                        */
/*   # <Switch button> = <Godot key name>                                 */
/*   enabled = yes                                                        */
/*   joypad = yes        # keep sending normal joypad events too         */
/*   A = Enter                                                            */
/*   Up = Up                                                              */
/*   LStickUp = Up                                                        */
/*                                                                        */
/* Buttons (physical Switch labels): A B X Y L R ZL ZR Plus Minus Up Down */
/* Left Right LStick RStick, LStickUp/Down/Left/Right, RStickUp/...       */
/* Same format as the Godot 3 port.                                       */
/*                                                                        */
/* Mouse, for PC games aimed with the mouse:                              */
/*   RStickLeft = LookLeft   # stick direction -> relative mouse motion  */
/*   RStickRight = LookRight / RStickUp = LookUp / RStickDown = LookDown  */
/*   ZR = MouseLeft          # MouseLeft / MouseRight / MouseMiddle       */
/*   look_speed = 900        # pixels per second at full tilt            */
/**************************************************************************/

#pragma once

#include "core/input/input.h"
#include "core/string/ustring.h"
#include "core/templates/hash_map.h"
#include "core/templates/vector.h"
#include "switch_wrapper.h"

// Set from godot_switch.cpp before the OS initialises (empty = none).
void switch_keymap_set_path(const char *p_path);

class SwitchKeymap {
	enum Target {
		TARGET_KEY,
		TARGET_MOUSE_BUTTON, // scancode holds the MouseButton.
		TARGET_LOOK, // scancode holds the look direction (0 up, 1 down, 2 left, 3 right).
	};
	struct Binding {
		u64 button = 0; // HidNpadButton bit, or 0 for a stick direction.
		int stick = -1; // 0 = left, 1 = right.
		int dir = 0; // 0 up, 1 down, 2 left, 3 right.
		Target target = TARGET_KEY;
		uint32_t scancode = 0;
		bool held = false;
	};
	float look_speed = 900.0f; // Mouse pixels per second at full stick tilt.
	uint64_t look_last_usec = 0;
	Vector2 look_remainder; // Sub-pixel motion carried to the next frame.
	BitField<MouseButtonMask> mouse_mask;
	Vector<Binding> bindings;
	HashMap<uint32_t, int> key_refs; // Several inputs may share a key (D-pad + stick).
	bool send_joypad = true;
	bool actions_logged = false;

	void _send(Input *p_input, uint32_t p_scancode, bool p_pressed);
	void _send_mouse_button(Input *p_input, MouseButton p_button, bool p_pressed);
	void _log_game_actions();

public:
	void load();
	bool is_active() const { return !bindings.is_empty(); }
	bool joypad_enabled() const { return send_joypad; }
	void process(Input *p_input, PadState *p_pad);
};

// Virtual mouse position the keymap's mouse events use (screen centre).
Point2i switch_keymap_mouse_position();
BitField<MouseButtonMask> switch_keymap_mouse_buttons();
