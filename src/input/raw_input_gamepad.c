/*
 * raw_input_gamepad.c -- generic HID gamepad fallback on Windows.
 *
 * A hidden window registers for Raw Input on Generic Desktop joystick,
 * gamepad and multi-axis controller usages. Each HID report is decoded
 * through the HID parser (hid.dll) and mapped to the Xbox pad layout.
 * This covers controllers that XInput does not enumerate: plain HID
 * gamepads, and a Steam Controller used without Steam Input's virtual
 * Xbox pad.
 */

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef WINVER
#define WINVER 0x0601
#endif
#define _CRT_SECURE_NO_WARNINGS

#include "raw_input_gamepad.h"

#include <windows.h>
#include <hidsdi.h>
#include <hidpi.h>
#include <hidusage.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _MSC_VER
#pragma comment(lib, "hid.lib")
#endif

/* ---- shared state ------------------------------------------------------ */

static CRITICAL_SECTION s_lock;
static LONG s_lock_init;
static volatile LONG s_started;
static volatile LONG s_connected;
static XBOX_INPUT_STATE s_state;
static volatile LONG s_packet;

static void lock_init(void)
{
    if (InterlockedCompareExchange(&s_lock_init, 1, 0) == 0)
        InitializeCriticalSection(&s_lock);
}

int raw_input_gamepad_enabled(void)
{
    const char *e = getenv("RECOMP_HID");
    return !(e && *e && *e == '0');
}

/* ---- HID parsing ------------------------------------------------------- */

typedef struct {
    HANDLE hDevice;
    PHIDP_PREPARSED_DATA prep;      /* packed preparsed data, malloc'd */
    HIDP_CAPS caps;
} HidDevice;

static HidDevice s_dev;
static int s_have_dev;

static void hid_device_close(void)
{
    if (s_dev.prep)
        free(s_dev.prep);
    memset(&s_dev, 0, sizeof s_dev);
    s_have_dev = 0;
}

static int hid_device_open(HANDLE hDevice)
{
    UINT size = 0;
    PHIDP_PREPARSED_DATA prep;
    HIDP_CAPS caps;

    if (s_have_dev && s_dev.hDevice == hDevice)
        return 1;

    hid_device_close();
    if (!hDevice)
        return 0;

    if (GetRawInputDeviceInfoW(hDevice, RIDI_PREPARSEDDATA, NULL, &size)
            != 0 || size == 0)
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
    fprintf(stderr, "  [HID] gamepad attached (page 0x%04X usage 0x%04X,"
            " report %u bytes, %u buttons, %u values)\n",
            caps.UsagePage, caps.Usage, caps.InputReportByteLength,
            caps.NumberInputButtonCaps, caps.NumberInputValueCaps);
    fflush(stderr);
    return 1;
}

static int find_value_cap(UINT usage, HIDP_VALUE_CAPS *out)
{
    HIDP_VALUE_CAPS *arr;
    ULONG count;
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
        ULONG i;
        for (i = 0; i < count; i++) {
            int match;
            if (arr[i].UsagePage != HID_USAGE_PAGE_GENERIC)
                continue;
            match = arr[i].IsRange
                ? (usage >= arr[i].UsageMin && usage <= arr[i].UsageMax)
                : (usage == arr[i].Usage);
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

/* The report pointer is needed by HidP_GetUsageValue; keep the signature
 * separate so the axis logic stays readable. */
static int get_axis(UINT usage, const BYTE *report, DWORD report_len,
                    LONG *raw, HIDP_VALUE_CAPS *vc)
{
    ULONG value = 0;

    if (!report || !raw || !vc || !s_have_dev)
        return 0;
    if (!find_value_cap(usage, vc))
        return 0;
    if (HidP_GetUsageValue(HidP_Input, HID_USAGE_PAGE_GENERIC, 0, usage,
                           &value, s_dev.prep, (PCHAR)report, report_len)
            != HIDP_STATUS_SUCCESS)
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
        next.Gamepad.sThumbLY = axis_signed(&vc, raw);
    has_rx = get_axis(0x33, report, report_len, &raw, &vc);
    if (has_rx)
        next.Gamepad.sThumbRX = axis_signed(&vc, raw);
    has_ry = get_axis(0x34, report, report_len, &raw, &vc);
    if (has_ry)
        next.Gamepad.sThumbRY = axis_signed(&vc, raw);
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
            next.Gamepad.sThumbRY = axis_signed(&vc, raw);
        }
    }

    /* Hat switch (usage 0x39): 0=N, 1=NE, ... 7=NW, 8=null. */
    if (get_axis(0x39, report, report_len, &raw, &vc)) {
        switch (raw) {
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

    EnterCriticalSection(&s_lock);
    if (memcmp(&next.Gamepad, &s_state.Gamepad, sizeof next.Gamepad) != 0) {
        LONG pkt = InterlockedIncrement(&s_packet);
        s_state.Gamepad = next.Gamepad;
        s_state.dwPacketNumber = (DWORD)pkt;
        InterlockedExchange(&s_connected, 1);
    }
    LeaveCriticalSection(&s_lock);
}

/* ---- raw input window -------------------------------------------------- */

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
        if (ri && ri->header.dwType == RIM_TYPEHID
                && hid_device_open(ri->header.hDevice))
            decode_report(ri->data.hid.bRawData, ri->data.hid.dwSizeHid);
        free(heap);
        return;
    }
    if (GetRawInputData(h, RID_INPUT, stack_buf, &size,
                        sizeof(RAWINPUTHEADER)) == (UINT)-1)
        return;
    if (ri->header.dwType != RIM_TYPEHID)
        return;
    if (!hid_device_open(ri->header.hDevice))
        return;
    decode_report(ri->data.hid.bRawData, ri->data.hid.dwSizeHid);
}

static LRESULT CALLBACK hid_wndproc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    (void)w;
    if (m == WM_INPUT) {
        handle_raw((HRAWINPUT)l);
        return 0;
    }
    if (m == WM_CLOSE || m == WM_DESTROY)
        return 0;
    return DefWindowProcA(h, m, w, l);
}

static void mark_if_present(void)
{
    UINT n = 0, i, size;
    RAWINPUTDEVICELIST *list;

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
        if (list[i].dwType != RIM_TYPEHID)
            continue;
        size = sizeof info;
        memset(&info, 0, sizeof info);
        info.cbSize = sizeof info;
        if (GetRawInputDeviceInfoW(list[i].hDevice, RIDI_DEVICEINFO,
                                   &info, &size) == (UINT)-1)
            continue;
        if (info.hid.usUsagePage == HID_USAGE_PAGE_GENERIC
                && (info.hid.usUsage == 0x04 || info.hid.usUsage == 0x05
                    || info.hid.usUsage == 0x08)) {
            EnterCriticalSection(&s_lock);
            InterlockedExchange(&s_connected, 1);
            LeaveCriticalSection(&s_lock);
            break;
        }
    }
    free(list);
}

static DWORD WINAPI hid_thread(LPVOID unused)
{
    WNDCLASSA wc;
    HWND hwnd;
    RAWINPUTDEVICE rid[3];
    MSG msg;

    (void)unused;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc   = hid_wndproc;
    wc.hInstance     = GetModuleHandleA(NULL);
    wc.lpszClassName = "XboxRecompHIDGamepad";
    RegisterClassA(&wc);
    hwnd = CreateWindowExA(0, "XboxRecompHIDGamepad", "hid", WS_OVERLAPPED,
                           0, 0, 0, 0, NULL, NULL,
                           GetModuleHandleA(NULL), NULL);
    if (!hwnd)
        return 0;

    memset(rid, 0, sizeof rid);
    rid[0].usUsagePage = HID_USAGE_PAGE_GENERIC; rid[0].usUsage = 0x04;
    rid[1].usUsagePage = HID_USAGE_PAGE_GENERIC; rid[1].usUsage = 0x05;
    rid[2].usUsagePage = HID_USAGE_PAGE_GENERIC; rid[2].usUsage = 0x08;
    rid[0].dwFlags = RIDEV_INPUTSINK;
    rid[1].dwFlags = RIDEV_INPUTSINK;
    rid[2].dwFlags = RIDEV_INPUTSINK;
    rid[0].hwndTarget = hwnd;
    rid[1].hwndTarget = hwnd;
    rid[2].hwndTarget = hwnd;
    if (!RegisterRawInputDevices(rid, 3, sizeof(RAWINPUTDEVICE))) {
        fprintf(stderr, "  [HID] RegisterRawInputDevices failed (%lu)\n",
                (unsigned long)GetLastError());
        fflush(stderr);
        return 0;
    }

    mark_if_present();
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
    if (!raw_input_gamepad_enabled())
        return;
    lock_init();
    if (InterlockedCompareExchange(&s_started, 1, 0) == 0)
        CloseHandle(CreateThread(NULL, 0, hid_thread, NULL, 0, NULL));
}

int raw_input_gamepad_poll(XBOX_INPUT_STATE *pState)
{
    int connected;

    if (!pState)
        return 0;
    lock_init();
    connected = InterlockedCompareExchange(&s_connected, 0, 0) != 0;
    if (!connected)
        return 0;
    EnterCriticalSection(&s_lock);
    *pState = s_state;
    LeaveCriticalSection(&s_lock);
    return 1;
}
