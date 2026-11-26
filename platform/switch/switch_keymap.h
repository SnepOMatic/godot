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
/* Same format as the Godot 4 port.                                       */
/**************************************************************************/

#ifndef SWITCH_KEYMAP_H
#define SWITCH_KEYMAP_H

#include "core/hash_map.h"
#include "core/ustring.h"
#include "core/vector.h"
#include "main/input_default.h"
#include "switch_wrapper.h"

// Set from godot_switch.cpp before the OS initialises (empty = none).
void switch_keymap_set_path(const char *p_path);

class SwitchKeymap {
	struct Binding {
		u64 button = 0; // HidNpadButton bit, or 0 for a stick direction.
		int stick = -1; // 0 = left, 1 = right.
		int dir = 0; // 0 up, 1 down, 2 left, 3 right.
		uint32_t scancode = 0;
		bool held = false;
	};
	Vector<Binding> bindings;
	HashMap<uint32_t, int> key_refs; // Several inputs may share a key (D-pad + stick).
	bool send_joypad = true;
	bool actions_logged = false;

	void _send(InputDefault *p_input, uint32_t p_scancode, bool p_pressed);
	void _log_game_actions();

public:
	void load();
	bool is_active() const { return !bindings.empty(); }
	bool joypad_enabled() const { return send_joypad; }
	void process(InputDefault *p_input, PadState *p_pad);
};

#endif // SWITCH_KEYMAP_H
