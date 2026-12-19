/* The periodic [GPU] report is written off the executor's thread.
 *
 * Where a stderr write is slow (a log the virus scanner watches, a console),
 * writing the report's hundred lines on the executor held the title 250-400
 * ms a report. Here the report's output goes to a sink that takes 150 ms a
 * write, and:
 *
 *   a report         returns in well under the sink's 150 ms;
 *   its lines        all arrive, whole and in order, once drained;
 *   two reports      back to back (the second while the first is still
 *                    being written) both arrive, the first before the second;
 *   outside a report the executor's own lines go straight to stderr, not to
 *                    the sink.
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
static int slow_sink(const char *p, size_t n)
{
    sleep_ms(150);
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

    /* Outside a report, the executor prints straight to stderr: a clear
     * logs its colour there, and neither it nor the next report hands that
     * line to the writer. */
    {
        nv2a_pb_exec_method(0, 0x0200, 64u << 16);     /* CLIP_HORIZONTAL */
        nv2a_pb_exec_method(0, 0x0204, 64u << 16);     /* CLIP_VERTICAL */
        nv2a_pb_exec_method(0, 0x0210, 0x10000);       /* SET_SURFACE_COLOR_OFFSET */
        nv2a_pb_exec_method(0, 0x1D90, 0xFF123456u);   /* SET_COLOR_CLEAR_VALUE */
        nv2a_pb_exec_method(0, 0x1D94, 0xF0u);         /* CLEAR_SURFACE: colour */
        nv2a_pb_exec_report();
        nv2a_pb_exec_report_drain(5000, NULL);
        s_got[s_got_len] = 0;
        CHECK(count(s_got, "[GPU] surface ") == 3, "the third report arrived");
        CHECK(!strstr(s_got, "clear colour"), "a line outside a report does not go to the writer");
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
        CHECK(strstr(direct, "clear colour 0xFF123456") != NULL,
              "it goes straight to stderr, as before");
        CHECK(!strstr(direct, "[GPU] surface "), "the reports do not also go to stderr");
        CHECK(!strstr(direct, "[BACKEND]"), "nor does the logged line");
    }

    printf("%s\n", s_fail ? "FAIL" : "PASS");
    return s_fail ? 1 : 0;
}
