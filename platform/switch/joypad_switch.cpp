/**************************************************************************/
/*  joypad_switch.cpp                                                     */
/**************************************************************************/

#include "joypad_switch.h"

static const u64 pad_ids[JOYPADS_MAX] = {
	(1ull << HidNpadIdType_No1) | (1ull << HidNpadIdType_Handheld),
	(1ull << HidNpadIdType_No2),
	(1ull << HidNpadIdType_No3),
	(1ull << HidNpadIdType_No4),
	(1ull << HidNpadIdType_No5),
	(1ull << HidNpadIdType_No6),
	(1ull << HidNpadIdType_No7),
	(1ull << HidNpadIdType_No8),
};

struct PadMapping {
	HidNpadButton nx;
	JoyButton godot;
};

// --switch-buttons=positional|labels (godot_switch.cpp). Labels (default): the
// button labelled A is JoyButton::A, as Xbox-style prompts in most games say.
bool switch_buttons_by_label = true;

// Positional (SDL-style) mapping: Switch B is the bottom face button. Labels
// mode swaps A/B and X/Y in the constructor.
static PadMapping pad_mapping[] = {
	{ HidNpadButton_B, JoyButton::A },
	{ HidNpadButton_A, JoyButton::B },
	{ HidNpadButton_Y, JoyButton::X },
	{ HidNpadButton_X, JoyButton::Y },
	{ HidNpadButton_L, JoyButton::LEFT_SHOULDER },
	{ HidNpadButton_R, JoyButton::RIGHT_SHOULDER },
	{ HidNpadButton_StickL, JoyButton::LEFT_STICK },
	{ HidNpadButton_StickR, JoyButton::RIGHT_STICK },
	{ HidNpadButton_Minus, JoyButton::BACK },
	{ HidNpadButton_Plus, JoyButton::START },
	{ HidNpadButton_Up, JoyButton::DPAD_UP },
	{ HidNpadButton_Down, JoyButton::DPAD_DOWN },
	{ HidNpadButton_Left, JoyButton::DPAD_LEFT },
	{ HidNpadButton_Right, JoyButton::DPAD_RIGHT },
};

JoypadSwitch::JoypadSwitch() {
	if (switch_buttons_by_label) {
		pad_mapping[0].nx = HidNpadButton_A;
		pad_mapping[1].nx = HidNpadButton_B;
		pad_mapping[2].nx = HidNpadButton_X;
		pad_mapping[3].nx = HidNpadButton_Y;
	}
	padConfigureInput(JOYPADS_MAX, HidNpadStyleSet_NpadStandard);
	for (int i = 0; i < JOYPADS_MAX; i++) {
		padInitializeWithMask(&pads[i], pad_ids[i]);
	}
	keymap.load();
}

void JoypadSwitch::process() {
	Input *input = Input::get_singleton();

	for (int index = 0; index < JOYPADS_MAX; index++) {
		padUpdate(&pads[index]);

		bool now_connected = padIsConnected(&pads[index]);
		if (now_connected != connected[index]) {
			connected[index] = now_connected;
			input->joy_connection_changed(index, now_connected, now_connected ? "Switch Controller" : "");
		}
		if (!now_connected) {
			continue;
		}

		if (index == 0) {
			keymap.process(input, &pads[0]);
			if (keymap.is_active() && !keymap.joypad_enabled()) {
				continue; // Keyboard only for player 1 (keymap "joypad = no").
			}
		}

		HidAnalogStickState l_stick = padGetStickPos(&pads[index], 0);
		HidAnalogStickState r_stick = padGetStickPos(&pads[index], 1);

		input->joy_axis(index, JoyAxis::LEFT_X, (float)l_stick.x / 32767.0f);
		input->joy_axis(index, JoyAxis::LEFT_Y, (float)-l_stick.y / 32767.0f);
		input->joy_axis(index, JoyAxis::RIGHT_X, (float)r_stick.x / 32767.0f);
		input->joy_axis(index, JoyAxis::RIGHT_Y, (float)-r_stick.y / 32767.0f);

		u64 buttons_up = padGetButtonsUp(&pads[index]);
		u64 buttons_down = padGetButtonsDown(&pads[index]);
		const u64 held = padGetButtons(&pads[index]);

		// Taps from the previous frame: release them now, so the game saw them
		// pressed for one whole frame (is_action_just_pressed etc.).
		const u64 release_now = pending_release[index];
		pending_release[index] = 0;

		// Pressed and released again between two frames: not in held/down/up.
		const u64 taps = history[index].seen_since_last(pad_ids[index]) & ~held & ~prev_held[index];
		prev_held[index] = held;

		if (buttons_up != 0 || buttons_down != 0 || release_now != 0 || taps != 0) {
			const u64 up = buttons_up | release_now;
			const u64 down = buttons_down | taps;
			for (const PadMapping &m : pad_mapping) {
				if (up & m.nx) {
					input->joy_button(index, m.godot, false);
				}
				if (down & m.nx) {
					input->joy_button(index, m.godot, true);
				}
			}

			// ZL/ZR are digital on Switch; Godot expects them as trigger axes.
			if ((down | up) & HidNpadButton_ZL) {
				input->joy_axis(index, JoyAxis::TRIGGER_LEFT, (down & HidNpadButton_ZL) ? 1.0f : 0.0f);
			}
			if ((down | up) & HidNpadButton_ZR) {
				input->joy_axis(index, JoyAxis::TRIGGER_RIGHT, (down & HidNpadButton_ZR) ? 1.0f : 0.0f);
			}
			pending_release[index] = taps;
		}
	}
}
