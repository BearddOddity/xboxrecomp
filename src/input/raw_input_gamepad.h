/**
 * raw_input_gamepad.h -- generic HID gamepad fallback for Windows.
 *
 * XInput only sees XInput-compatible pads (and Steam Input's virtual pad
 * while Steam is running in the same session). A controller that appears
 * as a plain HID joystick/gamepad is read through Raw Input and mapped to
 * the Xbox pad layout, so titles using either the USB pad or XInput
 * ordinals get a working controller without a vendor driver.
 *
 *   RECOMP_HID=<profiles>   enables it for the named controller profiles
 *                           (default: off). See hid_profiles.h.
 */

#ifndef XBOXRECOMP_RAW_INPUT_GAMEPAD_H
#define XBOXRECOMP_RAW_INPUT_GAMEPAD_H

#include "xinput_xbox.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Start the Raw Input listener once. Safe to call repeatedly. */
void raw_input_gamepad_init(void);

/*
 * Read the first HID gamepad into *pState. Returns 1 while a HID pad is
 * present and has sent a report, 0 otherwise. Port 0 only.
 */
int raw_input_gamepad_poll(XBOX_INPUT_STATE *pState);

/* Nonzero when RECOMP_HID names at least one controller profile. */
int raw_input_gamepad_enabled(void);

#ifdef __cplusplus
}
#endif

#endif /* XBOXRECOMP_RAW_INPUT_GAMEPAD_H */
