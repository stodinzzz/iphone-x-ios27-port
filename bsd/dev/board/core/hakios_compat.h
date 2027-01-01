/*
 * Compatibility shim: maps the sashayop1/hackios-ios27toIPHONEx driver macros onto this
 * repository's own logging (darwin_say in core/log.h), so the A11 drivers compile here.
 */
#pragma once

#include "log.h"

#define HAKIOS_DEFINE_SAY(x)   /* hakios logs through darwin_say, always on */
#define say(...) darwin_say(__VA_ARGS__)
