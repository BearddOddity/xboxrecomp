/**
 * hid_profiles.h -- controller profiles named by RECOMP_HID.
 *
 * RECOMP_HID takes a list of profile names, so each kind of controller the
 * HID fallback can read is switched on by name and nothing changes for a
 * title that does not ask for it:
 *
 *   RECOMP_HID=generic              plain HID joysticks and gamepads
 *   RECOMP_HID=steam2026            Steam Controller 2026 vendor reports
 *   RECOMP_HID=generic,steam2026    both
 *   RECOMP_HID=all                  every profile this build knows
 *   RECOMP_HID=1                    the same as generic
 *   unset, 0 or off                 no HID fallback (the default)
 *
 * Names are case-insensitive and may be separated by commas, spaces or "+".
 * A controller needing its own report decoder gets a new profile: one bit
 * here, one row in hid_profile_table, and its decoder in
 * raw_input_gamepad.c. Existing values keep their meaning.
 *
 * Plain C with no Windows headers, so the parser is testable anywhere.
 */

#ifndef XBOXRECOMP_HID_PROFILES_H
#define XBOXRECOMP_HID_PROFILES_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    HID_PROFILE_GENERIC   = 1u << 0,  /* Raw Input joystick/gamepad usages */
    HID_PROFILE_STEAM2026 = 1u << 1   /* Valve Steam Controller 2026 (Triton) */
};

typedef struct {
    const char *name;     /* the RECOMP_HID token */
    const char *alias;    /* a second accepted token, or NULL */
    unsigned bit;
    const char *what;     /* one line for logs and docs */
} HidProfileName;

extern const HidProfileName hid_profile_table[];
extern const size_t hid_profile_count;

/*
 * The profile bits a RECOMP_HID value selects; 0 for NULL, "", "0" or "off".
 * The first unrecognised token, if any, is copied to unknown (when given).
 */
unsigned hid_profiles_parse(const char *spec, char *unknown, size_t unknown_cap);

#ifdef __cplusplus
}
#endif

#endif /* XBOXRECOMP_HID_PROFILES_H */
