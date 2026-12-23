/* How late do the waits of src/platform/win32_compat.c end? Built once with
 * main's copy and once with the one of the fixes, to compare the two. */
#include "platform/xbox_winnt.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static int by_value(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static void show(const char *what, double *v, int n)
{
    int i, over = 0;
    for (i = 0; i < n; i++) over += v[i] > 44;
    qsort(v, n, sizeof *v, by_value);
    printf("%-26s median %7.3f  90%% %7.3f  99%% %7.3f  worst %7.3f ms  over 44 ms: %d of %d\n",
           what, v[n / 2], v[n * 9 / 10], v[n * 99 / 100], v[n - 1], over, n);
}

static HANDLE ping, pong;
static volatile double sent;
static double late[20000];

static DWORD WINAPI answer(LPVOID n)
{
    int i;
    for (i = 0; i < (int)(size_t)n; i++) {
        WaitForSingleObject(ping, INFINITE);
        late[i] = now_ms() - sent;
        SetEvent(pong);
    }
    return 0;
}

int main(int argc, char **argv)
{
    static double v[2000];
    int i, n16 = argc > 1 ? atoi(argv[1]) : 400;
    HANDLE t, e = CreateEventA(NULL, FALSE, FALSE, NULL);

    for (i = 0; i < n16; i++) {
        double t0 = now_ms();
        WaitForSingleObject(e, 16);
        v[i] = now_ms() - t0 - 16;
    }
    show("wait of 16 ms, too late", v, n16);
    for (i = 0; i < 2000; i++) {
        double t0 = now_ms();
        WaitForSingleObject(e, 1);
        v[i] = now_ms() - t0 - 1;
    }
    show("wait of 1 ms, too late", v, 2000);
    ping = CreateEventA(NULL, FALSE, FALSE, NULL);
    pong = CreateEventA(NULL, FALSE, FALSE, NULL);
    t = CreateThread(NULL, 0, answer, (LPVOID)(size_t)20000, 0, NULL);
    for (i = 0; i < 20000; i++) {
        sent = now_ms();
        SetEvent(ping);
        WaitForSingleObject(pong, INFINITE);
    }
    WaitForSingleObject(t, INFINITE);
    show("SetEvent to the waiter", late, 20000);
    return 0;
}
