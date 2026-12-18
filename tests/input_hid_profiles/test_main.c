/* RECOMP_HID names controller profiles: each controller is opted into by
 * name, "1" keeps its old meaning (the plain HID fallback only), and an
 * unknown name is reported without switching anything else on. */

#include "hid_profiles.h"

#include <stdio.h>
#include <string.h>

static int failures;

static void check(int ok, const char *what)
{
    printf("%s: %s\n", ok ? "ok" : "FAIL", what);
    if (!ok)
        failures++;
}

int main(void)
{
    const unsigned G = HID_PROFILE_GENERIC, S = HID_PROFILE_STEAM2026;
    unsigned all = 0;
    char unknown[32];
    size_t i;

    for (i = 0; i < hid_profile_count; i++)
        all |= hid_profile_table[i].bit;

    check(hid_profiles_parse(NULL, NULL, 0) == 0, "unset is off");
    check(hid_profiles_parse("", NULL, 0) == 0, "empty is off");
    check(hid_profiles_parse("0", NULL, 0) == 0, "0 is off");
    check(hid_profiles_parse("off", NULL, 0) == 0, "off is off");
    check(hid_profiles_parse("1", NULL, 0) == G, "1 is the plain HID fallback only");
    check(hid_profiles_parse("on", NULL, 0) == G, "on is the plain HID fallback only");
    check(hid_profiles_parse("generic", NULL, 0) == G, "generic");
    check(hid_profiles_parse("steam2026", NULL, 0) == S,
          "steam2026 alone does not start the generic listener");
    check(hid_profiles_parse("STEAM-Triton", NULL, 0) == S, "alias, any case");
    check(hid_profiles_parse("generic,steam2026", NULL, 0) == (G | S), "comma list");
    check(hid_profiles_parse(" 1 + steam2026 ", NULL, 0) == (G | S), "spaces and +");
    check(hid_profiles_parse("all", NULL, 0) == all, "all");

    check(hid_profiles_parse("steam2026,nosuchpad", unknown, sizeof unknown) == S
              && strcmp(unknown, "nosuchpad") == 0,
          "unknown name reported, known ones kept");
    check(hid_profiles_parse("generic", unknown, sizeof unknown) == G
              && unknown[0] == 0,
          "no unknown name leaves the buffer empty");
    check(hid_profiles_parse("averyveryverylongcontrollername", unknown, 8) == 0
              && strlen(unknown) == 7,
          "a long unknown name is truncated safely");

    for (i = 0; i < hid_profile_count; i++) {
        size_t j;
        check(hid_profile_table[i].bit && !(hid_profile_table[i].bit
                                            & (hid_profile_table[i].bit - 1)),
              "each profile has one bit");
        for (j = i + 1; j < hid_profile_count; j++)
            check(hid_profile_table[i].bit != hid_profile_table[j].bit,
                  "profile bits are distinct");
    }

    printf("%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
