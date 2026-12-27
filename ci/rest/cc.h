/* cc.h: a clock, setenv and a pause for the three benchmarks, on each host */
#include <stdint.h>
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#define setenv(n, v, o) _putenv_s(n, v)
#define cpu_pause() YieldProcessor()
static double now(void) { LARGE_INTEGER f, c; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c); return (double)c.QuadPart * 1e9 / (double)f.QuadPart; }
#else
#include <time.h>
#if defined(__x86_64__)
#define cpu_pause() __builtin_ia32_pause()
#else
#define cpu_pause() __asm__ __volatile__("yield")
#endif
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e9 + t.tv_nsec; }
#endif
