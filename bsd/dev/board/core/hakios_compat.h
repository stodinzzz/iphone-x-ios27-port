/*
 * Compatibility shim: maps the sashayop1/hackios-ios27toIPHONEx A11 driver macros onto this
 * repository's own facilities, so the iPhone X drivers compile here.
 */
#pragma once

#include "log.h"
#include <sys/board/input.h>

#define HAKIOS_DEFINE_SAY(x)   /* hakios logs through darwin_say, always on */
#define say(...) darwin_say(__VA_ARGS__)

/* touch event types of the sashayop1 drivers -> this tree's DARWIN_TOUCH_* */
#define HAKIOS_TOUCH_DOWN DARWIN_TOUCH_DOWN
#define HAKIOS_TOUCH_UP   DARWIN_TOUCH_UP
#define HAKIOS_TOUCH_MOVE DARWIN_TOUCH_MOVE
#define hakios_touch_post(type, finger, x, y) darwin_touch_post((type), (finger), (x), (y))
