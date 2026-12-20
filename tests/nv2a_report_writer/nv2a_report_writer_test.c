/* The executor's stderr output is written off the executor's thread.
 *
 * Where a stderr write is slow (a log the virus scanner watches, a console),
 * writing the report's hundred lines on the executor held the title 250-400
 * ms a report, and a line every 200 draws cost a tenth of the thread. Here
 * the output goes to a sink that takes 150 ms a write, and:
 *
 *   a report         returns in well under the sink's 150 ms;
 *   its lines        all arrive, whole and in order, once drained;
 *   two reports      back to back (the second while the first is still
 *                    being written) both arrive, the first before the second;
 *   outside a report a line (a clear's colour) goes to the writer as it is
 *                    printed, without waiting, in the order printed, and
 *                    nothing is written to stderr on the printing thread.
 *
 * Harness as tests/nv2a_raster_batch: no back end. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <windows.h>
static void sleep_ms(unsigned ms) { Sleep(ms); }
static double now_ms(void) { return (double)GetTickCount64(); }
#else
#include <time.h>
static void sleep_ms(unsigned ms)
{
    struct timespec ts = { ms / 1000u, (long)(ms % 1000u) * 1000000L };
    nanosleep(&ts, NULL);
}
static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}
#endif

#define MEM_BYTES 0x80000u
static uint8_t s_mem[MEM_BYTES];

/* ---- what the executor expects the runtime to provide ------------------ */
ptrdiff_t xbox_GetMemoryOffset(void) { return (ptrdiff_t)s_mem; }
uint32_t g_xbox_image_lo, g_xbox_image_hi;
uint32_t g_xbox_stack_base, g_xbox_stack_size;
uint32_t xbox_ContiguousAllocatedBytes(void) { return 0; }
void xbox_FramebufferWindowSet(uint32_t va, uint32_t pitch) { (void)va; (void)pitch; }
void xbox_FramebufferWindowSetAA(uint32_t sy) { (void)sy; }
uint32_t xbox_Nv2aFenceWordVa(void) { return 0; }
/* The D3D semaphore hooks: an executor that tracks the title's GPU
 * semaphore calls them, one that does not leaves them unused. */
uint32_t xbox_D3dSemaphoreVa(void) { return 0; }
int xbox_D3dCaughtUpFillEnabled(void) { return 0; }
int nv2a_pb_dma_walk(void) { return 1; }
void xbox_FramebufferWindowStart(void) {}
void xbox_FramebufferWindowFrameStats(uint32_t draws) { (void)draws; }
void xbox_FramebufferWindowPresent(uint32_t va, uint32_t pitch) { (void)va; (void)pitch; }
void xbox_Nv2aFrameCounterFlip(void) {}
int nv2a_pb_scan_in_call(void) { return 0; }
uint32_t xbox_VblankCount(void) { return 0; }
uint64_t xbox_HostNowNs(void) { return 0; }
uint32_t xbox_Nv2aFrameCountersOwned(void) { return 0; }
int xbox_Nv2aPgraphRaise(uint32_t addr, uint32_t data) { (void)addr; (void)data; return 0; }
int xbox_Nv2aPgraphWaitAck(uint32_t timeout_ms) { (void)timeout_ms; return 1; }
volatile uint32_t *xbox_Nv2aRegPtr(uint32_t offset) { (void)offset; return NULL; }

extern void nv2a_pb_exec_method(uint32_t subch, uint32_t method, uint32_t param);
extern void nv2a_pb_exec_report(void);
extern void nv2a_pb_exec_report_sink(int (*fn)(const char *, size_t));
extern int nv2a_pb_exec_report_drain(unsigned ms, unsigned long *dropped);
extern void nv2a_pb_exec_log(const char *fmt, ...);

static int s_fail;
#define CHECK(cond, ...) do { if (!(cond)) { s_fail++; printf("FAIL: " __VA_ARGS__); printf("\n"); } else { printf("ok: " __VA_ARGS__); printf("\n"); } } while (0)

/* The slow stderr: 150 ms a write. Written only by the writer thread. */
static char s_got[1 << 20];
static size_t s_got_len;
static volatile int s_writes;
static size_t s_first_len;                  /* bytes in the first write */
static int slow_sink(const char *p, size_t n)
{
    sleep_ms(150);
    if (!s_writes)
        s_first_len = n;
    if (s_got_len + n < sizeof s_got) {
        memcpy(s_got + s_got_len, p, n);
        s_got_len += n;
    }
    s_writes++;
    return (int)n;
}

static unsigned count(const char *hay, const char *needle)
{
    unsigned c = 0;
    const char *p = hay;
    while ((p = strstr(p, needle)) != NULL) {
        c++;
        p += strlen(needle);
    }
    return c;
}

/* Lines from several threads at once: each logs LOG_LINES of its own. */
#define LOG_THREADS 4
#define LOG_LINES   2000
#if defined(_WIN32)
static DWORD WINAPI log_thread(LPVOID arg)
#else
#include <pthread.h>
static void *log_thread(void *arg)
#endif
{
    int t = (int)(intptr_t)arg, i;
    for (i = 0; i < LOG_LINES; i++)
        nv2a_pb_exec_log("  [T%d] line %03d of the threaded log\n", t, i);
    return 0;
}

/* Every threaded line exactly once and whole: parse each line of the text. */
static int logged_whole(const char *text)
{
    static unsigned char seen[LOG_THREADS][LOG_LINES];
    const char *p = text;
    int t, i, bad = 0;

    memset(seen, 0, sizeof seen);
    while ((p = strstr(p, "  [T")) != NULL) {
        char tail[64];
        if (sscanf(p, "  [T%d] line %d of the threaded %8[a-z]", &t, &i, tail) != 3
                || strncmp(tail, "log", 3) || t < 0 || t >= LOG_THREADS
                || i < 0 || i >= LOG_LINES || seen[t][i]++)
            bad++;
        p = strchr(p, '\n');
        if (!p)
            break;
    }
    for (t = 0; t < LOG_THREADS; t++)
        for (i = 0; i < LOG_LINES; i++)
            if (seen[t][i] != 1)
                bad++;
    return bad == 0;
}

int main(void)
{
    double t0, t1;
    unsigned long dropped = 0;
    const char *a, *b;

    /* The executor's direct output, to read back at the end. */
    if (!freopen("report_writer_stderr.txt", "w", stderr)) {
        printf("FAIL: cannot redirect stderr\n");
        return 1;
    }
    nv2a_pb_exec_report_sink(slow_sink);

    /* Some state for the report to describe. */
    nv2a_pb_exec_method(0, 0x0208, 0x0008);         /* SET_SURFACE_FORMAT */
    nv2a_pb_exec_method(0, 0x020C, 1024);           /* SET_SURFACE_PITCH */

    t0 = now_ms();
    nv2a_pb_exec_report();
    t1 = now_ms();
    printf("report returned in %.1f ms\n", t1 - t0);
    CHECK(t1 - t0 < 75, "a report does not wait for a 150 ms write (%.1f ms)", t1 - t0);

    t0 = now_ms();
    nv2a_pb_exec_report();                          /* the first is still being written */
    t1 = now_ms();
    CHECK(t1 - t0 < 75, "a second report does not wait either (%.1f ms)", t1 - t0);

    CHECK(nv2a_pb_exec_report_drain(5000, &dropped), "both reports are written once drained");
    s_got[s_got_len] = 0;
    CHECK(dropped == 0, "nothing dropped (%lu bytes)", dropped);
    CHECK(count(s_got, "[GPU] surface ") == 2, "two [GPU] surface lines arrived (%u)",
          count(s_got, "[GPU] surface "));
    CHECK(count(s_got, "[GPU] draws ") == 2, "two [GPU] draws lines arrived");
    /* In order within each report, and the first report before the second. */
    a = strstr(s_got, "[GPU] surface ");
    b = a ? strstr(a, "[GPU] draws ") : NULL;
    CHECK(a && b && (!strstr(a + 1, "[GPU] surface ") || strstr(a + 1, "[GPU] surface ") > b),
          "a report's lines arrive in order, not interleaved with the next");
    CHECK(s_got_len > 0 && s_got[s_got_len - 1] == '\n', "the text ends with a whole line");
    CHECK(strstr(s_got, "(src/dst):\n[GPU]   program attribute") != NULL,
          "a line ended with fputc stays whole (its newline in the report too)");
    CHECK(s_writes >= 1 && s_writes <= 2, "written in one or two pieces, not a write a line (%d)",
          s_writes);
    a = strstr(s_got, "[GPU] surface ");
    a = a ? strstr(a + 1, "[GPU] surface ") : NULL;
    CHECK(a && s_first_len >= (size_t)(a - s_got),
          "the first report went over whole, in the first write (%u bytes)",
          (unsigned)s_first_len);

    /* Outside a report, a line goes to the writer as it is printed: a clear
     * logs its colour, and the clear does not wait for that write either. */
    {
        nv2a_pb_exec_method(0, 0x0200, 64u << 16);     /* CLIP_HORIZONTAL */
        nv2a_pb_exec_method(0, 0x0204, 64u << 16);     /* CLIP_VERTICAL */
        nv2a_pb_exec_method(0, 0x0210, 0x10000);       /* SET_SURFACE_COLOR_OFFSET */
        nv2a_pb_exec_method(0, 0x1D90, 0xFF123456u);   /* SET_COLOR_CLEAR_VALUE */
        t0 = now_ms();
        nv2a_pb_exec_method(0, 0x1D94, 0xF0u);         /* CLEAR_SURFACE: colour */
        nv2a_pb_exec_method(0, 0x1D90, 0xFF654321u);   /* a new colour, logged too, */
        nv2a_pb_exec_method(0, 0x1D94, 0xF0u);         /* while the first line is written */
        t1 = now_ms();
        CHECK(t1 - t0 < 75, "two clears do not wait for their lines' writes (%.1f ms)", t1 - t0);
        nv2a_pb_exec_report();
        nv2a_pb_exec_report_drain(5000, NULL);
        s_got[s_got_len] = 0;
        CHECK(count(s_got, "[GPU] surface ") == 3, "the third report arrived");
        a = strstr(s_got, "clear colour 0xFF123456");
        b = strstr(s_got, "clear colour 0xFF654321");
        CHECK(a && b, "both clears' lines went to the writer");
        CHECK(a && b && a < b && count(b, "[GPU] surface ") == 1,
              "in the order printed: first clear, second clear, then the third report");
    }
    /* A back end's periodic line goes the same way: back at once, to the
     * writer, not to stderr. */
    t0 = now_ms();
    nv2a_pb_exec_log("  [BACKEND] %d draws\n", 1234);
    t1 = now_ms();
    CHECK(t1 - t0 < 75, "a logged line does not wait for the write (%.1f ms)", t1 - t0);
    nv2a_pb_exec_report_drain(5000, NULL);
    s_got[s_got_len] = 0;
    CHECK(strstr(s_got, "  [BACKEND] 1234 draws\n") != NULL, "the logged line arrived whole");

    /* From several threads at once: every line arrives once, whole. */
    {
        int t;
#if defined(_WIN32)
        HANDLE th[LOG_THREADS];
        for (t = 0; t < LOG_THREADS; t++)
            th[t] = CreateThread(NULL, 0, log_thread, (LPVOID)(intptr_t)t, 0, NULL);
        WaitForMultipleObjects(LOG_THREADS, th, TRUE, INFINITE);
        for (t = 0; t < LOG_THREADS; t++)
            CloseHandle(th[t]);
#else
        pthread_t th[LOG_THREADS];
        for (t = 0; t < LOG_THREADS; t++)
            pthread_create(&th[t], NULL, log_thread, (void *)(intptr_t)t);
        for (t = 0; t < LOG_THREADS; t++)
            pthread_join(th[t], NULL);
#endif
        CHECK(nv2a_pb_exec_report_drain(5000, &dropped) && dropped == 0,
              "the threads' lines are all written, none dropped");
        s_got[s_got_len] = 0;
        CHECK(logged_whole(s_got), "%d threads x %d lines: each arrived once, whole",
              LOG_THREADS, LOG_LINES);
    }
    {
        static char direct[65536];
        size_t n;
        FILE *f;
        fflush(stderr);
        f = fopen("report_writer_stderr.txt", "r");
        n = f ? fread(direct, 1, sizeof direct - 1, f) : 0;
        direct[n] = 0;
        if (f)
            fclose(f);
        CHECK(!strstr(direct, "clear colour"),
              "a line outside a report is not written on the printing thread");
        CHECK(!strstr(direct, "[GPU] surface "), "the reports do not go to stderr directly either");
        CHECK(!strstr(direct, "[BACKEND]"), "nor does the logged line");
    }

    printf("%s\n", s_fail ? "FAIL" : "PASS");
    return s_fail ? 1 : 0;
}
