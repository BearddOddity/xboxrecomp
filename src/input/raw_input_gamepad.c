/*
 * raw_input_gamepad.c -- generic HID gamepad fallback on Windows.
 *
 * A hidden window registers for Raw Input on Generic Desktop joystick,
 * gamepad and multi-axis controller usages. Each HID report is decoded
 * through the HID parser (hid.dll) and mapped to the Xbox pad layout.
 * This covers controllers that XInput does not enumerate: plain HID
 * gamepads, and a Steam Controller used without Steam Input's virtual
 * Xbox pad.
 *
 * What is read is chosen by controller profile (RECOMP_HID, parsed in
 * hid_profiles.c): "generic" is the Raw Input listener; a vendor profile
 * such as "steam2026" opens its device's own HID collection and decodes its
 * reports. Only the named profiles start, so asking for one controller never
 * changes how another is read.
 */

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef WINVER
#define WINVER 0x0601
#endif
#define _CRT_SECURE_NO_WARNINGS

#include "raw_input_gamepad.h"
#include "hid_profiles.h"

#include <windows.h>
#include <hidsdi.h>
#include <hidpi.h>
#include <hidusage.h>
#include <setupapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#ifdef _MSC_VER
#pragma comment(lib, "hid.lib")
#endif

#ifndef RIDEV_DEVNOTIFY
#define RIDEV_DEVNOTIFY 0x00002000
#endif

/* ---- shared state ------------------------------------------------------ */

static CRITICAL_SECTION s_lock;
static INIT_ONCE s_lock_once = INIT_ONCE_STATIC_INIT;
static volatile LONG s_started;
static volatile LONG s_connected;
static XBOX_INPUT_STATE s_state;
static volatile LONG s_packet;

static BOOL CALLBACK lock_init_once(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    (void)once;
    (void)param;
    (void)ctx;
    InitializeCriticalSection(&s_lock);
    return TRUE;
}

static void lock_init(void)
{
    InitOnceExecuteOnce(&s_lock_once, lock_init_once, NULL, NULL);
}

/* The profiles RECOMP_HID names, read once. */
static unsigned hid_profiles(void)
{
    static volatile LONG done;
    static unsigned bits;

    if (!InterlockedCompareExchange(&done, 0, 0)) {
        char unknown[32];
        unsigned b = hid_profiles_parse(getenv("RECOMP_HID"), unknown,
                                        sizeof unknown);
        if (unknown[0]) {
            size_t i;
            fprintf(stderr, "  [HID] RECOMP_HID: unknown profile '%s'; known:",
                    unknown);
            for (i = 0; i < hid_profile_count; i++)
                fprintf(stderr, " %s", hid_profile_table[i].name);
            fprintf(stderr, " (also 1, all)\n");
            fflush(stderr);
        }
        bits = b;
        InterlockedExchange(&done, 1);
    }
    return bits;
}

int raw_input_gamepad_enabled(void)
{
    return hid_profiles() != 0;
}

/* ---- HID parsing ------------------------------------------------------- */

typedef struct {
    HANDLE hDevice;
    PHIDP_PREPARSED_DATA prep;      /* packed preparsed data, malloc'd */
    HIDP_CAPS caps;
} HidDevice;

static HidDevice s_dev;
static int s_have_dev;

/* Raw report logging: the first reports show the layout even when a pad
 * sends no input, then only changes and a periodic sample are logged. */
static unsigned long s_report_count;
static unsigned long s_report_changes;
static DWORD s_last_len;
static BYTE s_last_report[64];

static void device_name(HANDLE hDevice, char *out, size_t cap)
{
    UINT size = 0;
    WCHAR *w;

    if (!out || cap == 0)
        return;
    out[0] = 0;
    if (!hDevice)
        return;
    if (GetRawInputDeviceInfoW(hDevice, RIDI_DEVICENAME, NULL, &size)
            == (UINT)-1 || size == 0)
        return;
    w = (WCHAR *)malloc((size_t)size * sizeof(WCHAR));
    if (!w)
        return;
    if (GetRawInputDeviceInfoW(hDevice, RIDI_DEVICENAME, w, &size)
            != (UINT)-1) {
        w[size < 1 ? 0 : size - 1] = 0;
        WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
    }
    free(w);
}

static void hid_device_close(void)
{
    if (s_dev.prep)
        free(s_dev.prep);
    memset(&s_dev, 0, sizeof s_dev);
    s_have_dev = 0;
    s_report_count = 0;
    s_report_changes = 0;
    s_last_len = 0;
    memset(s_last_report, 0, sizeof s_last_report);
}

static int hid_device_open(HANDLE hDevice)
{
    UINT size = 0;
    PHIDP_PREPARSED_DATA prep;
    HIDP_CAPS caps;
    char name[192];

    if (s_have_dev && s_dev.hDevice == hDevice)
        return 1;

    hid_device_close();
    if (!hDevice)
        return 0;

    if (GetRawInputDeviceInfoW(hDevice, RIDI_PREPARSEDDATA, NULL, &size)
            == (UINT)-1 || size == 0)
        return 0;
    prep = (PHIDP_PREPARSED_DATA)malloc(size);
    if (!prep)
        return 0;
    if (GetRawInputDeviceInfoW(hDevice, RIDI_PREPARSEDDATA, prep, &size)
            == (UINT)-1) {
        free(prep);
        return 0;
    }
    memset(&caps, 0, sizeof caps);
    if (HidP_GetCaps(prep, &caps) != HIDP_STATUS_SUCCESS) {
        free(prep);
        return 0;
    }
    s_dev.hDevice = hDevice;
    s_dev.prep = prep;
    s_dev.caps = caps;
    s_have_dev = 1;
    device_name(hDevice, name, sizeof name);
    fprintf(stderr, "  [HID] gamepad attached (page 0x%04X usage 0x%04X,"
            " report %u bytes, %u button caps, %u value caps, name=%s)\n",
            (unsigned)caps.UsagePage, (unsigned)caps.Usage,
            (unsigned)caps.InputReportByteLength,
            (unsigned)caps.NumberInputButtonCaps,
            (unsigned)caps.NumberInputValueCaps, name);
    fflush(stderr);
    return 1;
}

static int find_value_cap(USAGE usage, HIDP_VALUE_CAPS *out)
{
    HIDP_VALUE_CAPS *arr;
    USHORT count;
    int found = 0;

    if (!s_have_dev || !out)
        return 0;
    count = s_dev.caps.NumberInputValueCaps;
    if (!count)
        return 0;
    arr = (HIDP_VALUE_CAPS *)calloc(count, sizeof *arr);
    if (!arr)
        return 0;
    if (HidP_GetValueCaps(HidP_Input, arr, &count, s_dev.prep)
            == HIDP_STATUS_SUCCESS) {
        USHORT i;
        for (i = 0; i < count; i++) {
            int match;
            if (arr[i].UsagePage != HID_USAGE_PAGE_GENERIC)
                continue;
            match = arr[i].IsRange
                ? (usage >= arr[i].Range.UsageMin
                   && usage <= arr[i].Range.UsageMax)
                : (usage == arr[i].NotRange.Usage);
            if (match) {
                *out = arr[i];
                found = 1;
                break;
            }
        }
    }
    free(arr);
    return found;
}

static int get_axis(USAGE usage, const BYTE *report, DWORD report_len,
                    LONG *raw, HIDP_VALUE_CAPS *vc)
{
    ULONG value = 0;

    if (!report || !raw || !vc || !s_have_dev)
        return 0;
    if (!find_value_cap(usage, vc))
        return 0;
    if (HidP_GetUsageValue(HidP_Input, vc->UsagePage, vc->LinkCollection,
                           usage, &value, s_dev.prep, (PCHAR)report,
                           report_len) != HIDP_STATUS_SUCCESS)
        return 0;
    *raw = (LONG)value;
    return 1;
}

static SHORT axis_signed(const HIDP_VALUE_CAPS *vc, LONG raw)
{
    double lo = (double)vc->LogicalMin;
    double hi = (double)vc->LogicalMax;
    double x;

    if (hi <= lo)
        return 0;
    if (lo < 0.0)
        x = ((double)raw - lo) / (hi - lo) * 65535.0 - 32768.0;
    else
        x = ((double)raw - (lo + hi) / 2.0)
            / ((hi - lo) / 2.0) * 32767.0;
    if (x < -32768.0) x = -32768.0;
    if (x > 32767.0) x = 32767.0;
    return (SHORT)(x < 0.0 ? x - 0.5 : x + 0.5);
}

/* HID Y axes commonly run minimum at the top, maximum at the bottom.
 * Xbox LY/RY are positive up, so flip them. */
static SHORT axis_up(SHORT v)
{
    return v == -32768 ? 32767 : (SHORT)(-v);
}

static BYTE axis_trigger(const HIDP_VALUE_CAPS *vc, LONG raw)
{
    double lo = (double)vc->LogicalMin;
    double hi = (double)vc->LogicalMax;
    double x;

    if (hi <= lo)
        return 0;
    if (lo < 0.0)
        x = (double)raw < 0.0 ? 0.0 : (double)raw / hi * 255.0;
    else
        x = ((double)raw - lo) / (hi - lo) * 255.0;
    if (x < 0.0) x = 0.0;
    if (x > 255.0) x = 255.0;
    return (BYTE)(x + 0.5);
}

static void decode_buttons(const BYTE *report, DWORD report_len,
                           XBOX_INPUT_STATE *st)
{
    USAGE usages[128];
    ULONG count, i;

    if (!s_have_dev || !report || !st)
        return;
    count = HidP_MaxUsageListLength(HidP_Input, HID_USAGE_PAGE_BUTTON,
                                    s_dev.prep);
    if (!count)
        return;
    if (count > 128)
        count = 128;
    if (HidP_GetUsages(HidP_Input, HID_USAGE_PAGE_BUTTON, 0, usages, &count,
                       s_dev.prep, (PCHAR)report, report_len)
            != HIDP_STATUS_SUCCESS)
        return;

    for (i = 0; i < count; i++) {
        switch (usages[i]) {
        case 1: st->Gamepad.bAnalogButtons[XBOX_BUTTON_A] = 255; break;
        case 2: st->Gamepad.bAnalogButtons[XBOX_BUTTON_B] = 255; break;
        case 3: st->Gamepad.bAnalogButtons[XBOX_BUTTON_X] = 255; break;
        case 4: st->Gamepad.bAnalogButtons[XBOX_BUTTON_Y] = 255; break;
        case 5: st->Gamepad.bAnalogButtons[XBOX_BUTTON_BLACK] = 255; break;
        case 6: st->Gamepad.bAnalogButtons[XBOX_BUTTON_WHITE] = 255; break;
        case 7: st->Gamepad.wButtons |= XBOX_GAMEPAD_BACK; break;
        case 8: st->Gamepad.wButtons |= XBOX_GAMEPAD_START; break;
        case 9: st->Gamepad.wButtons |= XBOX_GAMEPAD_LEFT_THUMB; break;
        case 10: st->Gamepad.wButtons |= XBOX_GAMEPAD_RIGHT_THUMB; break;
        default: break;
        }
    }
}

static void publish_state(const XBOX_INPUT_STATE *next)
{
    EnterCriticalSection(&s_lock);
    if (memcmp(&next->Gamepad, &s_state.Gamepad, sizeof next->Gamepad) != 0) {
        LONG pkt = InterlockedIncrement(&s_packet);
        s_state.Gamepad = next->Gamepad;
        s_state.dwPacketNumber = (DWORD)pkt;
    }
    InterlockedExchange(&s_connected, 1);
    LeaveCriticalSection(&s_lock);
}

static void decode_report(const BYTE *report, DWORD report_len)
{
    XBOX_INPUT_STATE next;
    HIDP_VALUE_CAPS vc;
    LONG raw;
    int has_rx, has_ry, has_z, has_rz;

    memset(&next, 0, sizeof next);
    if (!s_have_dev || !report || report_len < 2)
        return;

    /* Sticks. HID generic desktop: X/Y = left stick, Rx/Ry = right stick
     * when present; otherwise Z/Rz is the right stick. Z/Rz are triggers
     * when Rx/Ry exist and their range is unsigned (0..max). */
    if (get_axis(0x30, report, report_len, &raw, &vc))
        next.Gamepad.sThumbLX = axis_signed(&vc, raw);
    if (get_axis(0x31, report, report_len, &raw, &vc))
        next.Gamepad.sThumbLY = axis_up(axis_signed(&vc, raw));
    has_rx = get_axis(0x33, report, report_len, &raw, &vc);
    if (has_rx)
        next.Gamepad.sThumbRX = axis_signed(&vc, raw);
    has_ry = get_axis(0x34, report, report_len, &raw, &vc);
    if (has_ry)
        next.Gamepad.sThumbRY = axis_up(axis_signed(&vc, raw));
    has_z = get_axis(0x32, report, report_len, &raw, &vc);
    if (has_z) {
        if (has_rx || has_ry) {
            if (vc.LogicalMin >= 0)
                next.Gamepad.bAnalogButtons[XBOX_BUTTON_LTRIGGER] =
                    axis_trigger(&vc, raw);
        } else {
            next.Gamepad.sThumbRX = axis_signed(&vc, raw);
        }
    }
    has_rz = get_axis(0x35, report, report_len, &raw, &vc);
    if (has_rz) {
        if (has_rx || has_ry) {
            if (vc.LogicalMin >= 0)
                next.Gamepad.bAnalogButtons[XBOX_BUTTON_RTRIGGER] =
                    axis_trigger(&vc, raw);
        } else {
            next.Gamepad.sThumbRY = axis_up(axis_signed(&vc, raw));
        }
    }

    /* Hat switch (usage 0x39): 0=N, 1=NE, ... 7=NW, 8=null. Some
     * descriptors number 1..8 with 0 as null. */
    if (get_axis(0x39, report, report_len, &raw, &vc)) {
        LONG hat = raw - vc.LogicalMin;
        if (hat < 0 || hat > 8)
            hat = 8;
        switch (hat) {
        case 0: next.Gamepad.wButtons |= XBOX_GAMEPAD_DPAD_UP; break;
        case 1: next.Gamepad.wButtons |= XBOX_GAMEPAD_DPAD_UP
                                       | XBOX_GAMEPAD_DPAD_RIGHT; break;
        case 2: next.Gamepad.wButtons |= XBOX_GAMEPAD_DPAD_RIGHT; break;
        case 3: next.Gamepad.wButtons |= XBOX_GAMEPAD_DPAD_DOWN
                                       | XBOX_GAMEPAD_DPAD_RIGHT; break;
        case 4: next.Gamepad.wButtons |= XBOX_GAMEPAD_DPAD_DOWN; break;
        case 5: next.Gamepad.wButtons |= XBOX_GAMEPAD_DPAD_DOWN
                                       | XBOX_GAMEPAD_DPAD_LEFT; break;
        case 6: next.Gamepad.wButtons |= XBOX_GAMEPAD_DPAD_LEFT; break;
        case 7: next.Gamepad.wButtons |= XBOX_GAMEPAD_DPAD_UP
                                       | XBOX_GAMEPAD_DPAD_LEFT; break;
        default: break;
        }
    }

    decode_buttons(report, report_len, &next);

    publish_state(&next);
}

/* ---- raw report logging ----------------------------------------------- */

static void log_report(const BYTE *report, DWORD len)
{
    char hex[3 * 64 + 4];
    size_t pos = 0;
    DWORD shown = len > 64 ? 64 : len;
    DWORD i;
    int changed;

    if (!report || !len)
        return;
    changed = (len != s_last_len)
        || memcmp(report, s_last_report, shown < sizeof s_last_report
                                          ? shown : sizeof s_last_report) != 0;

    if (s_report_count < 8
            || (changed && s_report_changes < 64)
            || (s_report_count > 0 && s_report_count % 600 == 0)) {
        for (i = 0; i < shown; i++)
            pos += (size_t)snprintf(hex + pos, sizeof hex - pos, "%s%02X",
                                    i ? " " : "", report[i]);
        if (len > shown)
            snprintf(hex + pos, sizeof hex - pos, " ...");
        fprintf(stderr, "  [HID] report #%lu len=%lu%s %s\n",
                s_report_count, (unsigned long)len,
                len > shown ? " (truncated)" : "", hex);
        fflush(stderr);
    }
    if (changed) {
        s_report_changes++;
        s_last_len = len;
        memset(s_last_report, 0, sizeof s_last_report);
        memcpy(s_last_report, report,
               len < sizeof s_last_report ? len : sizeof s_last_report);
    }
    s_report_count++;
}

/* ---- raw input window -------------------------------------------------- */

static void process_raw_hid(RAWINPUT *ri)
{
    DWORD i;

    if (!ri || ri->header.dwType != RIM_TYPEHID)
        return;
    if (!hid_device_open(ri->header.hDevice))
        return;
    if (!ri->data.hid.dwSizeHid)
        return;
    for (i = 0; i < ri->data.hid.dwCount; i++) {
        const BYTE *rep = ri->data.hid.bRawData
                        + (size_t)i * ri->data.hid.dwSizeHid;
        log_report(rep, ri->data.hid.dwSizeHid);
        decode_report(rep, ri->data.hid.dwSizeHid);
    }
}

static void handle_raw(HRAWINPUT h)
{
    UINT size = 0;
    BYTE stack_buf[sizeof(RAWINPUT) + 256];
    RAWINPUT *ri = (RAWINPUT *)stack_buf;

    if (GetRawInputData(h, RID_INPUT, NULL, &size, sizeof(RAWINPUTHEADER))
            == (UINT)-1 || size == 0)
        return;
    if (size > sizeof stack_buf) {
        BYTE *heap = (BYTE *)malloc(size);
        if (!heap)
            return;
        if (GetRawInputData(h, RID_INPUT, heap, &size,
                            sizeof(RAWINPUTHEADER)) != (UINT)-1)
            ri = (RAWINPUT *)heap;
        else
            ri = NULL;
        if (ri)
            process_raw_hid(ri);
        free(heap);
        return;
    }
    if (GetRawInputData(h, RID_INPUT, stack_buf, &size,
                        sizeof(RAWINPUTHEADER)) == (UINT)-1)
        return;
    process_raw_hid(ri);
}

static void log_hid_devices(void);

static LRESULT CALLBACK hid_wndproc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_INPUT) {
        handle_raw((HRAWINPUT)l);
        return 0;
    }
    if (m == WM_INPUT_DEVICE_CHANGE) {
        if (w == GIDC_REMOVAL) {
            if (s_have_dev && s_dev.hDevice == (HANDLE)(ULONG_PTR)l) {
                fprintf(stderr, "  [HID] device removed\n");
                fflush(stderr);
                hid_device_close();
                EnterCriticalSection(&s_lock);
                memset(&s_state, 0, sizeof s_state);
                InterlockedExchange(&s_connected, 0);
                LeaveCriticalSection(&s_lock);
            }
        } else if (w == GIDC_ARRIVAL) {
            log_hid_devices();
        }
        return 0;
    }
    if (m == WM_CLOSE || m == WM_DESTROY)
        return 0;
    return DefWindowProcA(h, m, w, l);
}

static void log_hid_devices(void)
{
    UINT n = 0, i, size;
    RAWINPUTDEVICELIST *list;
    int found_gamepad = 0;

    if (GetRawInputDeviceList(NULL, &n, sizeof(RAWINPUTDEVICELIST)) == (UINT)-1
            || !n)
        return;
    list = (RAWINPUTDEVICELIST *)calloc(n, sizeof *list);
    if (!list)
        return;
    if (GetRawInputDeviceList(list, &n, sizeof(RAWINPUTDEVICELIST))
            == (UINT)-1) {
        free(list);
        return;
    }
    for (i = 0; i < n; i++) {
        RID_DEVICE_INFO info;
        char name[192];
        if (list[i].dwType != RIM_TYPEHID)
            continue;
        size = sizeof info;
        memset(&info, 0, sizeof info);
        info.cbSize = sizeof info;
        if (GetRawInputDeviceInfoW(list[i].hDevice, RIDI_DEVICEINFO,
                                   &info, &size) == (UINT)-1)
            continue;
        device_name(list[i].hDevice, name, sizeof name);
        fprintf(stderr, "  [HID] raw device: page=0x%04X usage=0x%04X"
                " vid=0x%04lX pid=0x%04lX name=%s\n",
                (unsigned)info.hid.usUsagePage,
                (unsigned)info.hid.usUsage,
                (unsigned long)info.hid.dwVendorId,
                (unsigned long)info.hid.dwProductId, name);
        fflush(stderr);
        if (info.hid.usUsagePage == HID_USAGE_PAGE_GENERIC
                && (info.hid.usUsage == 0x04 || info.hid.usUsage == 0x05
                    || info.hid.usUsage == 0x08))
            found_gamepad = 1;
    }
    free(list);
    if (found_gamepad) {
        EnterCriticalSection(&s_lock);
        InterlockedExchange(&s_connected, 1);
        LeaveCriticalSection(&s_lock);
    }
}

/* ---- Steam Controller vendor collections (Triton family) ---- */

typedef struct VendorProfile VendorProfile;

typedef struct {
    HANDLE h;
    char path[512];
    const VendorProfile *profile;
} VendorReader;

static WCHAR lower_w(WCHAR c)
{
    return (c >= L'A' && c <= L'Z') ? (WCHAR)(c + (L'a' - L'A')) : c;
}

static int path_contains_ci(const WCHAR *s, const WCHAR *needle)
{
    size_t n = wcslen(needle);
    if (!n)
        return 0;
    for (; *s; s++) {
        size_t j;
        for (j = 0; j < n; j++) {
            if (!s[j] || lower_w(s[j]) != lower_w(needle[j]))
                break;
        }
        if (j == n)
            return 1;
    }
    return 0;
}

static void path_to_utf8(const WCHAR *w, char *out, size_t cap)
{
    if (!out || cap == 0)
        return;
    out[0] = 0;
    if (!w)
        return;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
    out[cap - 1] = 0;
}

static WORD steam_u16(const BYTE *p)
{
    return (WORD)(p[0] | ((WORD)p[1] << 8));
}

static DWORD steam_u32(const BYTE *p)
{
    return (DWORD)p[0] | ((DWORD)p[1] << 8)
         | ((DWORD)p[2] << 16) | ((DWORD)p[3] << 24);
}

static BYTE steam_trigger(BYTE lo, BYTE hi)
{
    DWORD raw = (DWORD)(lo | ((WORD)hi << 8));
    if (raw > 32767)
        raw = 32767;
    return (BYTE)((raw * 255u + 16383u) / 32767u);
}

static int s_steam_log_ready;
static DWORD s_steam_log_btn;
static WORD s_steam_log_lt, s_steam_log_rt;

/* Steam Controller 2026 (Triton): report 0x42, 54 bytes, little-endian.
 * Buttons 2..5; triggers 6..7 and 8..9 (0..32767); sticks 10..17 (i16,
 * Y positive up). Reports 0x45 and 0x47 share this prefix. */
static void decode_steam_triton(const BYTE *report, DWORD report_len)
{
    XBOX_INPUT_STATE next;
    DWORD btn;
    WORD lt, rt;
    SHORT lx, ly, rx, ry;

    if (!report || report_len < 18)
        return;
    if (report[0] != 0x42 && report[0] != 0x45 && report[0] != 0x47)
        return;

    btn = steam_u32(report + 2);
    lt = steam_u16(report + 6);
    rt = steam_u16(report + 8);
    lx = (SHORT)steam_u16(report + 10);
    ly = (SHORT)steam_u16(report + 12);
    rx = (SHORT)steam_u16(report + 14);
    ry = (SHORT)steam_u16(report + 16);

    memset(&next, 0, sizeof next);
    next.Gamepad.sThumbLX = lx;
    next.Gamepad.sThumbLY = ly;
    next.Gamepad.sThumbRX = rx;
    next.Gamepad.sThumbRY = ry;
    next.Gamepad.bAnalogButtons[XBOX_BUTTON_LTRIGGER] =
        steam_trigger(report[6], report[7]);
    next.Gamepad.bAnalogButtons[XBOX_BUTTON_RTRIGGER] =
        steam_trigger(report[8], report[9]);

    if (btn & 0x00000001u) next.Gamepad.bAnalogButtons[XBOX_BUTTON_A] = 255;
    if (btn & 0x00000002u) next.Gamepad.bAnalogButtons[XBOX_BUTTON_B] = 255;
    if (btn & 0x00000004u) next.Gamepad.bAnalogButtons[XBOX_BUTTON_X] = 255;
    if (btn & 0x00000008u) next.Gamepad.bAnalogButtons[XBOX_BUTTON_Y] = 255;
    if (btn & 0x00080000u) next.Gamepad.bAnalogButtons[XBOX_BUTTON_BLACK] = 255;
    if (btn & 0x00000200u) next.Gamepad.bAnalogButtons[XBOX_BUTTON_WHITE] = 255;

    if (btn & 0x00000040u) next.Gamepad.wButtons |= XBOX_GAMEPAD_START;
    if (btn & 0x00004000u) next.Gamepad.wButtons |= XBOX_GAMEPAD_BACK;
    if (btn & 0x00000020u) next.Gamepad.wButtons |= XBOX_GAMEPAD_RIGHT_THUMB;
    if (btn & 0x00008000u) next.Gamepad.wButtons |= XBOX_GAMEPAD_LEFT_THUMB;
    if (btn & 0x00000400u) next.Gamepad.wButtons |= XBOX_GAMEPAD_DPAD_DOWN;
    if (btn & 0x00000800u) next.Gamepad.wButtons |= XBOX_GAMEPAD_DPAD_RIGHT;
    if (btn & 0x00001000u) next.Gamepad.wButtons |= XBOX_GAMEPAD_DPAD_LEFT;
    if (btn & 0x00002000u) next.Gamepad.wButtons |= XBOX_GAMEPAD_DPAD_UP;

    if (!s_steam_log_ready || btn != s_steam_log_btn
            || lt != s_steam_log_lt || rt != s_steam_log_rt) {
        fprintf(stderr, "  [HID] vendor state rawbtn=0x%08lX rawlt=%u rawrt=%u"
                " lx=%d ly=%d rx=%d ry=%d -> buttons=0x%04X"
                " a=%u b=%u x=%u y=%u black=%u white=%u lt=%u rt=%u\n",
                (unsigned long)btn, (unsigned)lt, (unsigned)rt,
                (int)lx, (int)ly, (int)rx, (int)ry,
                (unsigned)next.Gamepad.wButtons,
                (unsigned)next.Gamepad.bAnalogButtons[XBOX_BUTTON_A],
                (unsigned)next.Gamepad.bAnalogButtons[XBOX_BUTTON_B],
                (unsigned)next.Gamepad.bAnalogButtons[XBOX_BUTTON_X],
                (unsigned)next.Gamepad.bAnalogButtons[XBOX_BUTTON_Y],
                (unsigned)next.Gamepad.bAnalogButtons[XBOX_BUTTON_BLACK],
                (unsigned)next.Gamepad.bAnalogButtons[XBOX_BUTTON_WHITE],
                (unsigned)next.Gamepad.bAnalogButtons[XBOX_BUTTON_LTRIGGER],
                (unsigned)next.Gamepad.bAnalogButtons[XBOX_BUTTON_RTRIGGER]);
        fflush(stderr);
        s_steam_log_ready = 1;
        s_steam_log_btn = btn;
        s_steam_log_lt = lt;
        s_steam_log_rt = rt;
    }

    publish_state(&next);
}

/* A controller read from its own vendor HID collection instead of Raw
 * Input. One row per profile bit in hid_profiles.h; a new controller is a
 * new row and a decoder. */
struct VendorProfile {
    unsigned bit;                 /* HID_PROFILE_* */
    const WCHAR *vid;             /* device path fragment, e.g. L"vid_28de" */
    const WCHAR *pids[4];         /* path fragments, NULL-terminated */
    DWORD stride;                 /* bytes per report in a batched read */
    DWORD min_len;                /* shortest report the decoder reads */
    void (*decode)(const BYTE *report, DWORD report_len);
};

static const VendorProfile s_vendor_profiles[] = {
    { HID_PROFILE_STEAM2026, L"vid_28de",
      { L"pid_1302", L"pid_1303", L"pid_1304", NULL },
      54, 18, decode_steam_triton },
};

static DWORD WINAPI vendor_reader_thread(LPVOID arg)
{
    VendorReader *r = (VendorReader *)arg;
    BYTE buf[256];
    DWORD got = 0;
    unsigned long count = 0;
    unsigned long changes = 0;
    DWORD last_len = 0;
    BYTE last[64];

    memset(last, 0, sizeof last);
    for (;;) {
        DWORD i;
        char hex[3 * 64 + 4];
        size_t pos = 0;
        DWORD shown;
        int changed;

        if (!ReadFile(r->h, buf, sizeof buf, &got, NULL) || got == 0) {
            DWORD err = GetLastError();
            fprintf(stderr, "  [HID] vendor read ended: %s (err=%lu)\n",
                    r->path, (unsigned long)err);
            fflush(stderr);
            break;
        }
        shown = got > 64 ? 64 : got;
        changed = (got != last_len)
            || memcmp(buf, last, shown < sizeof last ? shown : sizeof last) != 0;
        if (count < 8 || (changed && changes < 64)
                || (count > 0 && count % 600 == 0)) {
            for (i = 0; i < shown; i++)
                pos += (size_t)snprintf(hex + pos, sizeof hex - pos,
                                        "%s%02X", i ? " " : "", buf[i]);
            if (got > shown)
                snprintf(hex + pos, sizeof hex - pos, " ...");
            fprintf(stderr, "  [HID] vendor report #%lu len=%lu%s %s path=%s\n",
                    count, (unsigned long)got,
                    got > shown ? " (truncated)" : "", hex, r->path);
            fflush(stderr);
        }
        {
            DWORD off;
            const VendorProfile *vp = r->profile;
            for (off = 0; off + vp->min_len <= got; off += vp->stride)
                vp->decode(buf + off, got - off);
        }
        if (changed) {
            changes++;
            last_len = got;
            memset(last, 0, sizeof last);
            memcpy(last, buf, got < sizeof last ? got : sizeof last);
        }
        count++;
    }
    CloseHandle(r->h);
    free(r);
    return 0;
}

static const VendorProfile *vendor_profile_for(const WCHAR *path,
                                               unsigned enabled)
{
    size_t i, j;

    for (i = 0; i < sizeof s_vendor_profiles / sizeof s_vendor_profiles[0]; i++) {
        const VendorProfile *vp = &s_vendor_profiles[i];
        if (!(enabled & vp->bit) || !path_contains_ci(path, vp->vid))
            continue;
        for (j = 0; vp->pids[j]; j++)
            if (path_contains_ci(path, vp->pids[j]))
                return vp;
    }
    return NULL;
}

static void open_vendor_collections(unsigned enabled)
{
    GUID guid;
    HDEVINFO devs;
    DWORD index;

    HidD_GetHidGuid(&guid);
    devs = SetupDiGetClassDevsW(&guid, NULL, NULL,
                                DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (devs == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "  [HID] SetupDiGetClassDevs failed (%lu)\n",
                (unsigned long)GetLastError());
        fflush(stderr);
        return;
    }
    for (index = 0; ; index++) {
        SP_DEVICE_INTERFACE_DATA iface;
        DWORD required = 0;
        SP_DEVICE_INTERFACE_DETAIL_DATA_W *detail;
        char path[512];
        HANDLE h;
        VendorReader *r;
        HANDLE th;
        const VendorProfile *vp;

        memset(&iface, 0, sizeof iface);
        iface.cbSize = sizeof iface;
        if (!SetupDiEnumDeviceInterfaces(devs, NULL, &guid, index, &iface))
            break;
        SetupDiGetDeviceInterfaceDetailW(devs, &iface, NULL, 0,
                                         &required, NULL);
        if (!required)
            continue;
        detail = (SP_DEVICE_INTERFACE_DETAIL_DATA_W *)malloc(required);
        if (!detail)
            continue;
        memset(detail, 0, required);
        detail->cbSize = (DWORD)sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (!SetupDiGetDeviceInterfaceDetailW(devs, &iface, detail,
                                              required, NULL, NULL)) {
            free(detail);
            continue;
        }
        vp = vendor_profile_for(detail->DevicePath, enabled);
        if (!vp) {
            free(detail);
            continue;
        }
        path_to_utf8(detail->DevicePath, path, sizeof path);
        fprintf(stderr, "  [HID] vendor path: %s\n", path);
        fflush(stderr);

        h = CreateFileW(detail->DevicePath, GENERIC_READ,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                        OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            DWORD err = GetLastError();
            free(detail);
            fprintf(stderr, "  [HID] vendor open failed: %s (err=%lu)\n",
                    path, (unsigned long)err);
            fflush(stderr);
            continue;
        }
        free(detail);
        fprintf(stderr, "  [HID] vendor opened: %s\n", path);
        fflush(stderr);
        r = (VendorReader *)calloc(1, sizeof *r);
        if (!r) {
            CloseHandle(h);
            continue;
        }
        r->h = h;
        r->profile = vp;
        snprintf(r->path, sizeof r->path, "%s", path);
        th = CreateThread(NULL, 0, vendor_reader_thread, r, 0, NULL);
        if (!th) {
            fprintf(stderr, "  [HID] vendor reader thread failed (%lu)\n",
                    (unsigned long)GetLastError());
            fflush(stderr);
            CloseHandle(h);
            free(r);
            continue;
        }
        CloseHandle(th);
    }
    SetupDiDestroyDeviceInfoList(devs);
}

static DWORD WINAPI hid_thread(LPVOID unused)
{
    WNDCLASSA wc;
    HWND hwnd;
    RAWINPUTDEVICE rid[3];
    MSG msg;

    (void)unused;
    lock_init();
    {
        unsigned enabled = hid_profiles();
        size_t i;
        fprintf(stderr, "  [HID] profiles:");
        for (i = 0; i < hid_profile_count; i++)
            if (enabled & hid_profile_table[i].bit)
                fprintf(stderr, " %s", hid_profile_table[i].name);
        fprintf(stderr, "\n");
        fflush(stderr);
        if (enabled & ~HID_PROFILE_GENERIC)
            open_vendor_collections(enabled);
        if (!(enabled & HID_PROFILE_GENERIC))
            return 0;   /* vendor readers run on their own threads */
    }
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc   = hid_wndproc;
    wc.hInstance     = GetModuleHandleA(NULL);
    wc.lpszClassName = "XboxRecompHIDGamepad";
    RegisterClassA(&wc);
    hwnd = CreateWindowExA(0, "XboxRecompHIDGamepad", "hid", WS_OVERLAPPED,
                           0, 0, 0, 0, NULL, NULL,
                           GetModuleHandleA(NULL), NULL);
    if (!hwnd) {
        fprintf(stderr, "  [HID] window creation failed (%lu)\n",
                (unsigned long)GetLastError());
        fflush(stderr);
        return 0;
    }

    memset(rid, 0, sizeof rid);
    rid[0].usUsagePage = HID_USAGE_PAGE_GENERIC; rid[0].usUsage = 0x04;
    rid[1].usUsagePage = HID_USAGE_PAGE_GENERIC; rid[1].usUsage = 0x05;
    rid[2].usUsagePage = HID_USAGE_PAGE_GENERIC; rid[2].usUsage = 0x08;
    rid[0].dwFlags = RIDEV_INPUTSINK | RIDEV_DEVNOTIFY;
    rid[1].dwFlags = RIDEV_INPUTSINK | RIDEV_DEVNOTIFY;
    rid[2].dwFlags = RIDEV_INPUTSINK | RIDEV_DEVNOTIFY;
    rid[0].hwndTarget = hwnd;
    rid[1].hwndTarget = hwnd;
    rid[2].hwndTarget = hwnd;
    if (!RegisterRawInputDevices(rid, 3, sizeof(RAWINPUTDEVICE))) {
        fprintf(stderr, "  [HID] RegisterRawInputDevices failed (%lu)\n",
                (unsigned long)GetLastError());
        fflush(stderr);
        return 0;
    }

    log_hid_devices();
    fprintf(stderr, "  [HID] Raw Input gamepad fallback on\n");
    fflush(stderr);

    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    return 0;
}

void raw_input_gamepad_init(void)
{
    HANDLE th;

    if (!raw_input_gamepad_enabled())
        return;
    lock_init();
    if (InterlockedCompareExchange(&s_started, 1, 0) != 0)
        return;
    th = CreateThread(NULL, 0, hid_thread, NULL, 0, NULL);
    if (!th) {
        fprintf(stderr, "  [HID] CreateThread failed (%lu)\n",
                (unsigned long)GetLastError());
        fflush(stderr);
        InterlockedExchange(&s_started, 0);
        return;
    }
    CloseHandle(th);
}

int raw_input_gamepad_poll(XBOX_INPUT_STATE *pState)
{
    int connected;

    if (!pState)
        return 0;
    lock_init();
    EnterCriticalSection(&s_lock);
    connected = InterlockedCompareExchange(&s_connected, 0, 0) != 0;
    if (connected)
        *pState = s_state;
    LeaveCriticalSection(&s_lock);
    return connected;
}
