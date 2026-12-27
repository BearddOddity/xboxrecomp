/* meter.h - TEST ONLY, never part of a pull request. One line every 5 s: the
 * frame times, what the GPU thread and the process cost, and how the title
 * submits. Included by xbox_memory_layout.c; every count is made there. */
#ifndef METER_H
#define METER_H
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "platform/host_time.h"

static volatile LONG s_meter_flush, s_meter_rings;
static LONG s_meter_puts, s_meter_early;  /* early: asleep at once, the title still ringing */

static int meter_cmp(const void *a, const void *b)
{
    float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

/* CPU time so far in seconds. Counted in cycles on Windows: the thread times
 * there go by whole clock ticks, and a thread that is up for a moment at a
 * time escapes them. */
static double meter_cpu(int process)
{
#ifdef _WIN32
    static double hz;
    ULONG64 c = 0;
    if (!hz) {
        uint64_t t = xbox_HostNowNs(), a = __rdtsc();
        while (xbox_HostNowNs() - t < 50000000ull) ;
        hz = (double)(__rdtsc() - a) / ((double)(xbox_HostNowNs() - t) / 1e9);
    }
    if (process) QueryProcessCycleTime(GetCurrentProcess(), &c);
    else QueryThreadCycleTime(GetCurrentThread(), &c);
    return (double)c / hz;
#else
    struct timespec t;
    clock_gettime(process ? CLOCK_PROCESS_CPUTIME_ID : CLOCK_THREAD_CPUTIME_ID, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
#endif
}

/* Once per pass of the GPU thread, after its nap. Also how long the title lets
 * it wait: from the end of the work to the next submission. */
static void meter_pass(uint32_t put, uint32_t get)
{
    extern uint32_t nv2a_pb_exec_flip_count(void);
    static float ft[20000];
    static int n;
    static uint32_t flips, last_put, last_get;
    static uint64_t t0, last, last_now, done;
    static int waits[4];
    static double c0, p0;
    uint64_t now = xbox_HostNowNs();
    uint32_t f = nv2a_pb_exec_flip_count();

    if (put != last_put) {      /* seen before this pass, or walked in the last one */
        uint64_t from = get == last_get ? now : last_now;
        uint64_t w = from > done ? from - done : 0;
        waits[w < 50000 ? 0 : w < 200000 ? 1 : w < 1000000 ? 2 : 3]++;
        last_put = put; s_meter_puts++;
        done = from;            /* a wait counts once */
    }
    if (get != last_get) { last_get = get; done = now; }
    last_now = now;
    if (f != flips) {
        if (last && n < 20000) ft[n++] = (float)((double)(now - last) / 1e6 / (f - flips));
        last = now; flips = f;
    }
    if (!t0) { t0 = now; c0 = meter_cpu(0); p0 = meter_cpu(1); return; }
    if (now - t0 >= 5000000000ull) {
        double s = (double)(now - t0) / 1e9, c = meter_cpu(0), p = meter_cpu(1);
        qsort(ft, (size_t)n, sizeof ft[0], meter_cmp);
        fprintf(stderr, "[METER] %.1f fps | frame ms: median %.2f p95 %.2f p99 %.2f max %.2f"
                " | GPU thread %.1f %% of a core, whole process %.1f %%"
                " | %.0f flushes/s, %.0f submissions/s, %.0f wakes/s"
                " | waits/s: %.0f under 50 us, %.0f to 200, %.0f to 1000, %.0f longer | %.0f early sleeps/s\n",
                n / s, n ? ft[n / 2] : 0.f, n ? ft[n * 95 / 100] : 0.f,
                n ? ft[n * 99 / 100] : 0.f, n ? ft[n - 1] : 0.f,
                100 * (c - c0) / s, 100 * (p - p0) / s,
                InterlockedExchange(&s_meter_flush, 0) / s, s_meter_puts / s,
                InterlockedExchange(&s_meter_rings, 0) / s,
                waits[0] / s, waits[1] / s, waits[2] / s, waits[3] / s, s_meter_early / s);
        fflush(stderr);
        waits[0] = waits[1] = waits[2] = waits[3] = 0; s_meter_early = 0;
        n = 0; s_meter_puts = 0; t0 = xbox_HostNowNs(); c0 = meter_cpu(0); p0 = meter_cpu(1);
    }
}
#endif
