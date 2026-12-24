/* guest_cpu_test, "blocked: the waiter ran on the hook, not on its poll":
 * how long after xbox_GuestCpuBlocked does the waiter run? The test takes
 * eight samples a run, this takes eight times argv[1]. It stands in for
 * test_main.c, which is there as original.c. Work branch only. */
#define main guest_cpu_test_main
#include "original.c"
#undef main

static int by_value(const void *x, const void *y)
{
    uint64_t a = *(const uint64_t *)x, b = *(const uint64_t *)y;
    return (a > b) - (a < b);
}

int main(int argc, char **argv)
{
    int n = argc > 1 ? atoi(argv[1]) : 300, i, j, bad = 0, ok = 1;
    uint64_t *all = calloc((size_t)n * 8, sizeof *all);

    set_lock("1");
    set_env("RECOMP_GUEST_QUANTUM", "1000");
    xbox_GuestCpuJoin();
    for (i = 0; i < n; i++) {
        uint64_t sum = 0, worst = 0;
        for (j = 0; j < 8; j++) {
            HANDLE t;
            uint64_t t0, gap;
            s_wk_ran = 0;
            s_bl_ran_ns = 0;
            t = CreateThread(NULL, 0, blocked_waiter, NULL, 0, NULL);
            ok &= wait_waiting(1, 5000);
            xbox_GuestCpuRelease(XBOX_GUEST_CPU_KERNEL, 277);
            t0 = xbox_HostNowNs();
            xbox_GuestCpuBlocked();
            ok &= wait_for(&s_wk_ran, 2, 5000);
            join(t);
            gap = s_bl_ran_ns > t0 ? s_bl_ran_ns - t0 : 0;
            all[i * 8 + j] = gap;
            sum += gap;
            if (gap > worst)
                worst = gap;
            xbox_GuestCpuAcquire();
        }
        bad += worst >= 1500000ull || sum >= 4000000ull;
    }
    qsort(all, (size_t)n * 8, sizeof *all, by_value);
    printf("%s  %d of %d rounds too late   gap: median %.3f  90%% %.3f  99%% %.3f  worst %.3f ms\n",
           ok ? "ok" : "BROKEN", bad, n, all[n * 4] / 1e6, all[n * 8 * 9 / 10] / 1e6,
           all[n * 8 * 99 / 100] / 1e6, all[n * 8 - 1] / 1e6);
    return !ok;
}
