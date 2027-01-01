#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <mach/mach_types.h>
#include <mach/vm_types.h>
#include <libkern/libkern.h>
#include "kernel.h"
#include "hakios_compat.h"
#include "board.h"
	 *   gpio[58] (active-low, d2422[0x1076] bit 1): Side / Power / Lock button
	 *   gpio[59] (active-low, d2422[0x1076] bit 0): Volume Down
	 *   d2422[0x1076] bit 2 (0x04, active-low):     Volume Up
	bool lock_down = ((rd(gpio_va + 58u * 4u) & 1u) == 0u);
	bool vdn_down  = ((rd(gpio_va + 59u * 4u) & 1u) == 0u);
	say("apple_smc: physical buttons active (Lock=gpio[58], Vol+=d2422[0x1076].2, Vol-=gpio[59], ev=0x%02x)\n",
		bool cur_lock = ((rd(gpio_va + 58u * 4u) & 1u) == 0u);
		if (cur_lock != lock_down) {
			lock_down = cur_lock;
			hakios_touch_post(lock_down ? HAKIOS_BUTTON_DOWN : HAKIOS_BUTTON_UP,
			    HAKIOS_BUTTON_LOCK, 0, 0);
			say("apple_smc: SIDE/LOCK %s\n", lock_down ? "DOWN" : "UP");
		bool cur_vdn = ((rd(gpio_va + 59u * 4u) & 1u) == 0u);
				/* Bit 2 (0x04) active-low -> Volume Up */
				if (diff & 0x04u) {
					bool vup_down = ((ev & 0x04u) == 0u);
					hakios_touch_post(vup_down ? HAKIOS_BUTTON_DOWN : HAKIOS_BUTTON_UP,
					    HAKIOS_BUTTON_VOLUME_UP, 0, 0);
					say("apple_smc: VOL+ %s\n", vup_down ? "DOWN" : "UP");
