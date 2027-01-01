/* Stub: full SMC/SPMI button driver pending; buttons are a later milestone. */
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <mach/mach_types.h>
#include "kernel.h"
#include "hakios_compat.h"
#include "board.h"
void hakios_apple_smc_init(void) { darwin_say("smc: buttons driver not ported yet (later milestone)\n"); }
