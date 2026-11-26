/**************************************************************************/
/*  switch_pad_history.h                                                  */
/**************************************************************************/
/* Switch port: catch button taps shorter than a frame.                   */
/*                                                                        */
/* padUpdate() only looks at the newest HID sample, so at a low frame     */
/* rate a quick press + release between two engine frames is never seen. */
/* HID keeps a short ring of samples (~17); this returns every button    */
/* that was down in any sample newer than the previous call, so the       */
/* caller can turn "pressed and already released" into a tap.            */
/* (Same file in godot-switch and godot3-switch.)                         */
/**************************************************************************/

#pragma once

#include <switch.h>

struct SwitchPadHistory {
	u64 last_sampling[9] = {};
	bool primed[9] = {};

	// Union of the buttons held in all samples since the last call, for the
	// npad ids in p_id_mask (bit n = HidNpadIdType n). Standard (two-handed)
	// styles only; single sideways Joy-Cons are left to padUpdate's remap.
	u64 seen_since_last(u64 p_id_mask) {
		u64 seen = 0;
		for (int id = 0; id < 64; id++) {
			if (!(p_id_mask & (1ull << id))) {
				continue;
			}
			const int slot = id < 8 ? id : 8;
			const HidNpadIdType npad = (HidNpadIdType)id;
			const u32 style = hidGetNpadStyleSet(npad);
			HidNpadCommonState st[17];
			size_t n = 0;
			if (style & HidNpadStyleTag_NpadFullKey) {
				n = hidGetNpadStatesFullKey(npad, st, 17);
			} else if (style & HidNpadStyleTag_NpadHandheld) {
				n = hidGetNpadStatesHandheld(npad, st, 17);
			} else if (style & HidNpadStyleTag_NpadJoyDual) {
				n = hidGetNpadStatesJoyDual(npad, st, 17);
			} else {
				continue;
			}
			u64 newest = last_sampling[slot];
			for (size_t i = 0; i < n; i++) {
				if (!(st[i].attributes & HidNpadAttribute_IsConnected)) {
					continue;
				}
				if (primed[slot] && st[i].sampling_number > last_sampling[slot]) {
					seen |= st[i].buttons;
				}
				if (st[i].sampling_number > newest) {
					newest = st[i].sampling_number;
				}
			}
			last_sampling[slot] = newest;
			primed[slot] = true;
		}
		return seen;
	}
};
