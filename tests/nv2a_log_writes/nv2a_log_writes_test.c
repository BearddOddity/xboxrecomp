/* What the pushbuffer executor prints: one write per line, and one for the
 * whole periodic report. Its thread waits for every write.
 *
 * nv2a_pb_exec.c is included, so that its fwrite calls can be counted. stderr
 * goes to a file (argv[1]), which must hold the same text in the same order: a
 * print that goes around the buffer would show there. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char s_got[1 << 17];
static size_t s_len;
static int s_writes;

static size_t counted_fwrite(const void *p, size_t size, size_t n, FILE *f)
{
    if (f == stderr && s_len + size * n < sizeof s_got) {
        memcpy(s_got + s_len, p, size * n);
        s_len += size * n;
        s_writes++;
    }
    return fwrite(p, size, n, f);
}
#define fwrite counted_fwrite
#include "../../src/kernel/nv2a_pb_exec.c"
#undef fwrite

/* ---- what the executor expects the runtime to provide ------------------ */
static uint8_t s_mem[0x10000];
ptrdiff_t xbox_GetMemoryOffset(void) { return (ptrdiff_t)s_mem; }
uint32_t g_xbox_image_lo, g_xbox_image_hi;
uint32_t g_xbox_stack_base, g_xbox_stack_size;
uint32_t xbox_ContiguousAllocatedBytes(void) { return 0; }
void xbox_FramebufferWindowSet(uint32_t va, uint32_t pitch) { (void)va; (void)pitch; }
void xbox_FramebufferWindowSetAA(uint32_t sy) { (void)sy; }
uint32_t xbox_Nv2aFenceWordVa(void) { return 0; }
/* Hooks an executor may or may not call; without a call they are unused. */
uint32_t xbox_D3dSemaphoreVa(void) { return 0; }
int xbox_D3dCaughtUpFillEnabled(void) { return 0; }
void xbox_Nv2aProgressNotify(void) {}
int nv2a_pb_dma_walk(void) { return 1; }
void xbox_FramebufferWindowStart(void) {}
void xbox_FramebufferWindowFrameStats(uint32_t draws) { (void)draws; }
void xbox_FramebufferWindowPresent(uint32_t va, uint32_t pitch) { (void)va; (void)pitch; }
void xbox_Nv2aFrameCounterFlip(void) {}
int nv2a_pb_scan_in_call(void) { return 0; }
uint32_t xbox_VblankCount(void) { return 0; }
uint64_t xbox_HostNowNs(void) { return 1; }
uint32_t xbox_Nv2aFrameCountersOwned(void) { return 0; }
int xbox_Nv2aPgraphRaise(uint32_t addr, uint32_t data) { (void)addr; (void)data; return 0; }
int xbox_Nv2aPgraphWaitAck(uint32_t timeout_ms) { (void)timeout_ms; return 1; }
volatile uint32_t *xbox_Nv2aRegPtr(uint32_t offset) { (void)offset; return NULL; }

static int s_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); s_fail = 1; } } while (0)

static void clear(void)
{
    memset(s_got, 0, s_len);
    s_len = 0;
    s_writes = 0;
}

#if defined(_WIN32)
static DWORD WINAPI other_thread(void *p) { (void)p; fprintf(stderr, "other\n"); return 0; }
static void print_from_other_thread(void)
{
    HANDLE t = CreateThread(NULL, 0, other_thread, NULL, 0, NULL);
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
}
#else
static void *other_thread(void *p) { (void)p; fprintf(stderr, "other\n"); return NULL; }
static void print_from_other_thread(void)
{
    pthread_t t;
    pthread_create(&t, NULL, other_thread, NULL);
    pthread_join(t, NULL);
}
#endif

int main(int argc, char **argv)
{
    static char all[sizeof s_got], big[3000];
    const char *a, *b, *path = argc > 1 ? argv[1] : "nv2a-log-writes.log";
    size_t n;
    int i;
    FILE *f;

    if (!freopen(path, "wb", stderr)) {
        printf("cannot write %s\n", path);
        return 2;
    }

    /* The whole report is one write, its lines whole and in order. */
    s_gpu.blend_npairs = 1;
    s_gpu.blend_pairs[0] = 0x00050006;
    nv2a_pb_exec_method(0, 0x1FF0, 0x3F800000);          /* one nobody decodes */
    clear();
    nv2a_pb_exec_report();
    CHECK(s_writes == 1);
    a = strstr(s_got, "[GPU] draws ");
    b = strstr(s_got, "[GPU]   blend pairs (src/dst): 5/6\n[GPU]   program attribute");
    CHECK(a && b && a < b);
    CHECK(b && strstr(b, "0x1FF0 x1        last=0x3F800000 (1.0000)\n"));
    CHECK(s_len && s_got[s_len - 1] == '\n');

    /* A line of its own goes out at once, in one write. */
    clear();
    fprintf(stderr, "  [GPU] draw #%u\n", 200u);
    CHECK(s_writes == 1 && !strcmp(s_got, "  [GPU] draw #200\n"));

    /* Another thread's line does not wait for the report, or land in it. */
    clear();
    report_begin();
    fprintf(stderr, "in the ");
    print_from_other_thread();
    CHECK(s_writes == 1);
    fprintf(stderr, "report");
    fputc('\n', stderr);
    report_end();
    CHECK(s_writes == 2 && !strcmp(s_got, "other\nin the report\n"));

    fflush(stderr);
    n = 0;
    if ((f = fopen(path, "rb")) != NULL) {
        n = fread(all, 1, sizeof all - 1, f);
        fclose(f);
    }
    CHECK(n > s_len && !strcmp(all + n - s_len, s_got));
    CHECK(strstr(all, "(1.0000)\n  [GPU] draw #200\nother\nin the report\n"));

    /* More than either buffer holds: nothing is lost and the order stays. */
    memset(big, 'x', sizeof big - 1);
    fprintf(stderr, "%s\n", big);
    report_begin();
    for (i = 0; i < 5000; i++)
        fprintf(stderr, "line %d\n", i);
    fprintf(stderr, "%s\n", big);
    report_end();
    f = fopen(path, "rb");
    if (f) {
        fseek(f, (long)n, SEEK_SET);
        n = fread(all, 1, sizeof all - 1, f);
        all[n] = 0;
        fclose(f);
    }
    a = all;
    CHECK(!strncmp(a, big, sizeof big - 1) && a[sizeof big - 1] == '\n');
    a += sizeof big;
    for (i = 0; i < 5000 && a; i++) {
        char want[32];
        int k = snprintf(want, sizeof want, "line %d\n", i);
        a = strncmp(a, want, (size_t)k) ? NULL : a + k;
    }
    CHECK(a && !strncmp(a, big, sizeof big - 1) && a[sizeof big] == 0);

    printf(s_fail ? "nv2a_log_writes FAILED\n" : "nv2a_log_writes OK\n");
    return s_fail;
}
