/*
 * hid_profiles.c -- parse RECOMP_HID into controller profile bits.
 * See hid_profiles.h for the accepted values.
 */

#include "hid_profiles.h"

#include <ctype.h>
#include <string.h>

const HidProfileName hid_profile_table[] = {
    { "generic",   NULL,           HID_PROFILE_GENERIC,
      "plain HID joysticks and gamepads through Raw Input" },
    { "steam2026", "steam-triton", HID_PROFILE_STEAM2026,
      "Steam Controller 2026 vendor reports (VID 0x28DE, PID 0x1302-0x1304)" },
};
const size_t hid_profile_count =
    sizeof hid_profile_table / sizeof hid_profile_table[0];

static int token_is(const char *tok, size_t len, const char *word)
{
    size_t i;

    if (!word || strlen(word) != len)
        return 0;
    for (i = 0; i < len; i++)
        if (tolower((unsigned char)tok[i]) != word[i])
            return 0;
    return 1;
}

unsigned hid_profiles_parse(const char *spec, char *unknown, size_t unknown_cap)
{
    unsigned bits = 0;
    const char *p = spec;

    if (unknown && unknown_cap)
        unknown[0] = 0;
    if (!spec)
        return 0;
    while (*p) {
        const char *tok;
        size_t len, i;
        int known = 0;

        while (*p == ',' || *p == ' ' || *p == '+' || *p == '\t')
            p++;
        tok = p;
        while (*p && *p != ',' && *p != ' ' && *p != '+' && *p != '\t')
            p++;
        len = (size_t)(p - tok);
        if (!len)
            continue;
        if (token_is(tok, len, "0") || token_is(tok, len, "off"))
            continue;
        /* "1" and "on" keep the meaning the switch had before profiles:
         * the plain HID fallback, no vendor decoders. */
        if (token_is(tok, len, "1") || token_is(tok, len, "on")) {
            bits |= HID_PROFILE_GENERIC;
            continue;
        }
        if (token_is(tok, len, "all")) {
            for (i = 0; i < hid_profile_count; i++)
                bits |= hid_profile_table[i].bit;
            continue;
        }
        for (i = 0; i < hid_profile_count; i++) {
            if (token_is(tok, len, hid_profile_table[i].name)
                    || token_is(tok, len, hid_profile_table[i].alias)) {
                bits |= hid_profile_table[i].bit;
                known = 1;
                break;
            }
        }
        if (!known && unknown && unknown_cap && !unknown[0]) {
            size_t n = len < unknown_cap - 1 ? len : unknown_cap - 1;
            memcpy(unknown, tok, n);
            unknown[n] = 0;
        }
    }
    return bits;
}
