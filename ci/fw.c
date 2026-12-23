/* fw.c: the CPU that the framebuffer window (RECOMP_FB_WINDOW=1) takes at N new pictures a second */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define xbox_GetMemoryOffset fw_offset
#include FB_C
#undef xbox_GetMemoryOffset
typedef void (*recomp_func_t)(void);
static uint8_t *guest;
ptrdiff_t fw_offset(void) { return (ptrdiff_t)guest; }
recomp_func_t recomp_lookup(uint32_t v) { (void)v; return NULL; }
recomp_func_t recomp_lookup_manual(uint32_t v) { (void)v; return NULL; }
static double cpu(void)
{
    FILETIME c, e, k, u;
    GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
    return ((double)(((uint64_t)k.dwHighDateTime << 32) | k.dwLowDateTime) + (double)(((uint64_t)u.dwHighDateTime << 32) | u.dwLowDateTime)) / 1e7;
}
int main(void)
{
    static const int fps[] = {0, 15, 30, 60};
    int i, k;
    LARGE_INTEGER f, a, b;
    uint32_t *px;
    guest = calloc(1, 0x1000 + 640 * 480 * 4); px = (uint32_t *)(guest + 0x1000);
    for (i = 0; i < 640 * 480; i++) px[i] = (uint32_t)i * 2654435761u;
    _putenv_s("RECOMP_FB_WINDOW", "1");
    timeBeginPeriod(1);
    xbox_FramebufferWindowSet(0x1000, 640 * 4); xbox_FramebufferWindowStart(); Sleep(1000);
    QueryPerformanceFrequency(&f);
    for (k = 0; k < 4; k++) {
        double t = cpu(), s; int n = 0;
        QueryPerformanceCounter(&a);
        for (;;) {
            QueryPerformanceCounter(&b); s = (double)(b.QuadPart - a.QuadPart) / f.QuadPart;
            if (s >= 4) break;
            if (fps[k] && s * fps[k] >= n) { n++; for (i = 0; i < 640; i++) px[i] += 257; xbox_FramebufferWindowPresent(0x1000, 640 * 4); }
            Sleep(1);
        }
        printf("%2d new pictures a second: %5.1f %% of a core\n", fps[k], (cpu() - t) * 100 / s); fflush(stdout);
    }
    TerminateProcess(GetCurrentProcess(), 0);
    return 0;
}
