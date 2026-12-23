/* blit.c: what one redraw of the framebuffer window costs (gdi_blit in src/video/fb_present.c) */
#include <windows.h>
#include <stdio.h>
#include "cc.h"
int main(void)
{
    static uint32_t px[640 * 480]; int i, k; HWND h; HDC dc; BITMAPINFO bi; RECT r;
    static const struct { int w, h, mode; const char *name; } c[] = {
        {1280, 960, HALFTONE, "1280x960 HALFTONE (as now)"}, {1280, 960, COLORONCOLOR, "1280x960 COLORONCOLOR"},
        {640, 480, HALFTONE, "640x480 HALFTONE"}, {640, 480, COLORONCOLOR, "640x480 COLORONCOLOR"}, {1920, 1080, HALFTONE, "1920x1080 HALFTONE"} };
    for (i = 0; i < 640 * 480; i++) px[i] = (uint32_t)i * 2654435761u;
    printf("screen %d x %d\n", GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
    memset(&bi, 0, sizeof bi); bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = 640; bi.bmiHeader.biHeight = -480;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    h = CreateWindowExA(0, "STATIC", "blit", WS_POPUP | WS_VISIBLE, 0, 0, 1920, 1080, NULL, NULL, NULL, NULL); dc = GetDC(h); GetClientRect(h, &r);
    for (k = 0; k < 5; k++) { double t; SetStretchBltMode(dc, c[k].mode); SetBrushOrgEx(dc, 0, 0, NULL); t = now();
        for (i = 0; i < 100; i++) { px[i]++; StretchDIBits(dc, 0, 0, c[k].w, c[k].h, 0, 0, 640, 480, px, &bi, DIB_RGB_COLORS, SRCCOPY); GdiFlush(); }
        printf("%-30s %6.2f ms a redraw\n", c[k].name, (now() - t) / 1e8); }
    { static uint32_t a[640 * 480]; double t = now(); volatile int s = 0; for (i = 0; i < 200; i++) { memcpy(a, px, sizeof a); s += memcmp(a, px, sizeof a); } printf("copy and compare a frame        %6.3f ms\n", (now() - t) / 2e8); (void)s; }
    return 0;
}
