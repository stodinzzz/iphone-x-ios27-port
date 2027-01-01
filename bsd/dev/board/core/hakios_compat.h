/*
 * Compatibility shim: maps the sashayop1/hackios-ios27toIPHONEx A11 driver macros onto this
 * repository's own facilities, so the iPhone X drivers compile here.
 */
#pragma once

#include "log.h"
#include "board.h"
#include <kern/thread.h>
#include <sys/board/input.h>

#define HAKIOS_DEFINE_SAY(x)   /* hakios logs through darwin_say, always on */
#define say(...) darwin_say(__VA_ARGS__)

/* their board accessor -> ours (struct hakios_board -> struct darwin_board via token macro) */
#define hakios_board darwin_board

/* touch event types of the sashayop1 drivers -> this tree's DARWIN_TOUCH_* */
#define HAKIOS_TOUCH_DOWN DARWIN_TOUCH_DOWN
#define HAKIOS_TOUCH_UP   DARWIN_TOUCH_UP
#define HAKIOS_TOUCH_MOVE DARWIN_TOUCH_MOVE
#define HAKIOS_BUTTON_DOWN DARWIN_BUTTON_DOWN
#define HAKIOS_BUTTON_UP   DARWIN_BUTTON_UP
#define hakios_touch_post(type, finger, x, y) darwin_touch_post((type), (finger), (x), (y))
