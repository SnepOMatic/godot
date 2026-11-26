/**************************************************************************/
/*  joypad_switch.h                                                       */
/**************************************************************************/

#pragma once

#include "core/input/input.h"
#include "switch_keymap.h"
#include "switch_pad_history.h"
#include "switch_wrapper.h"

#define JOYPADS_MAX 8

class JoypadSwitch {
	PadState pads[JOYPADS_MAX];
	bool connected[JOYPADS_MAX] = {};
	SwitchPadHistory history[JOYPADS_MAX];
	u64 prev_held[JOYPADS_MAX] = {};
	u64 pending_release[JOYPADS_MAX] = {}; // Taps: released on the next frame.
	SwitchKeymap keymap; // Player 1 buttons -> keyboard keys (switch_keymap.h).

public:
	void process();

	JoypadSwitch();
	~JoypadSwitch() {}
};
