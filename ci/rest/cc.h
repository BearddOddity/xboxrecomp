/* cc.h: a clock, setenv and a pause for the three benchmarks, on each host */
#include <stdint.h>
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#define setenv(n, v, o) _putenv_s(n, v)
#define cpu_pause() YieldProcessor()
static double now(void) { LARGE_INTEGER f, c; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c); return (double)c.QuadPart * 1e9 / (double)f.QuadPart; }
/* Seconds of CPU used by every thread but this one. In cycles: the thread times go by whole
 * clock ticks here, and a thread that is up for 0.2 ms at a time escapes them. */
static double cpu_other(void)
{
    static double hz; ULONG64 p, t;
    if (!hz) { double a = now(); unsigned __int64 c = __rdtsc(); Sleep(100); hz = (double)(__rdtsc() - c) / ((now() - a) / 1e9); }
    QueryProcessCycleTime(GetCurrentProcess(), &p); QueryThreadCycleTime(GetCurrentThread(), &t);
    return (double)(p - t) / hz;
}
#else
#include <time.h>
#if defined(__x86_64__)
#define cpu_pause() __builtin_ia32_pause()
#else
#define cpu_pause() __asm__ __volatile__("yield")
#endif
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e9 + t.tv_nsec; }
static double cpu_other(void)
{
    struct timespec p, t; clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &p); clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return (p.tv_sec - t.tv_sec) + (p.tv_nsec - t.tv_nsec) / 1e9;
}
#endif
