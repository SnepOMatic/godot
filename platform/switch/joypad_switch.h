/**************************************************************************/
/*  joypad_switch.h                                                       */
/**************************************************************************/

#pragma once

#include "core/input/input.h"
#include "switch_wrapper.h"

#define JOYPADS_MAX 8

class JoypadSwitch {
	PadState pads[JOYPADS_MAX];
	bool connected[JOYPADS_MAX] = {};

public:
	void process();

	JoypadSwitch();
	~JoypadSwitch() {}
};
