/* The window clip on the software rasteriser (RECOMP_WINDOW_CLIP=1).
 *
 * The rectangles of the "Window clip" suite of abaire's nxdk_pgraph_tests, whose
 * pictures of a console show the far pixel to belong to them
 * (https://abaire.github.io/nxdk_pgraph_tests_golden_results); then all eight,
 * an anti-aliased surface, and a title that never set any. Run as "off", with
 * RECOMP_WINDOW_CLIP=0, only the surface clip counts. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { W = 256, H = 256, SURF = 0x10000, ZETA = 0x100000, POS = 0x1000, COL = 0x3000 };
#define MEM_BYTES 0x200000u
static uint8_t s_mem[MEM_BYTES];

/* ---- what the executor expects the runtime to provide ------------------ */
ptrdiff_t xbox_GetMemoryOffset(void) { return (ptrdiff_t)s_mem; }
uint32_t g_xbox_image_lo, g_xbox_image_hi;
uint32_t g_xbox_stack_base, g_xbox_stack_size;
uint32_t xbox_ContiguousAllocatedBytes(void) { return 0; }
/* Memory model 2 is off here. */
int xbox_mem2_phys_to_guest(uint32_t pa, uint32_t *va) { (void)pa; (void)va; return 0; }
int xbox_mem2_arena_has(uint32_t va, uint32_t bytes) { (void)va; (void)bytes; return 0; }
void xbox_FramebufferWindowSet(uint32_t va, uint32_t pitch) { (void)va; (void)pitch; }
void xbox_FramebufferWindowSetAA(uint32_t sy) { (void)sy; }
uint32_t xbox_Nv2aFenceWordVa(void) { return 0; }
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
void xbox_RegisterTitleEvent(uint32_t guest_va) { (void)guest_va; }
void xbox_SetTitleEvent(uint32_t guest_va) { (void)guest_va; }
int xbox_Nv2aPgraphRaise(uint32_t addr, uint32_t data) { (void)addr; (void)data; return 0; }
int xbox_Nv2aPgraphWaitAck(uint32_t timeout_ms) { (void)timeout_ms; return 1; }
volatile uint32_t *xbox_Nv2aRegPtr(uint32_t offset) { (void)offset; return NULL; }

/* ---- driving the executor ---------------------------------------------- */
extern void nv2a_pb_exec_method(uint32_t subch, uint32_t method, uint32_t param);
static void m(uint32_t method, uint32_t param) { nv2a_pb_exec_method(0, method, param); }
static uint32_t f2u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static void mf(uint32_t method, float f) { m(method, f2u(f)); }

static int s_fail;
#define CHECK(c, ...) do { if (!(c)) { s_fail++; printf("FAIL line %d: ", __LINE__); \
                                       printf(__VA_ARGS__); printf("\n"); } } while (0)

static void vertex(int i, float x, float y, float z, uint32_t color)
{
    float p[3];
    p[0] = x; p[1] = y; p[2] = z;
    memcpy(s_mem + POS + 12 * i, p, 12);
    memcpy(s_mem + COL + 4 * i, &color, 4);
}

/* A rectangle of one colour and depth. */
static void rect(float x0, float y0, float x1, float y1, float z, uint32_t color)
{
    vertex(0, x0, y0, z, color); vertex(1, x1, y0, z, color);
    vertex(2, x1, y1, z, color); vertex(3, x0, y1, z, color);
    m(0x17FC, 8); m(0x1810, 3u << 24); m(0x17FC, 0);
}

typedef struct { int x0, y0, x1, y1; } Box;         /* as the registers have it */

static void set(int slot, Box b)
{
    m(0x02C0 + 4 * (uint32_t)slot, (uint32_t)b.x1 << 16 | (uint32_t)b.x0);
    m(0x02E0 + 4 * (uint32_t)slot, (uint32_t)b.y1 << 16 | (uint32_t)b.y0);
}

/* Everything drawn over: what shows has to be the pixels in a box (type 0) or in
 * none of them (type 1). */
static void scene(const char *what, uint32_t type, const Box *b, int n, int across, int off)
{
    int x, y, i, bad = 0;

    memset(s_mem + SURF, 0, W * H * 4);
    m(0x02B4, type);
    rect(0, 0, (float)(W / across), H, 0, 0xFFFFFFFFu);
    for (y = 0; y < H; y++)
        for (x = 0; x < W; x++) {
            uint32_t v;
            int in = 0;
            for (i = 0; i < n; i++)
                in |= x / across >= b[i].x0 && x / across <= b[i].x1 && y >= b[i].y0 && y <= b[i].y1;
            memcpy(&v, s_mem + SURF + 4 * (y * W + x), 4);
            if ((v != 0) != (off || in != (int)type) && !bad++)
                CHECK(0, "%s, type %u: (%d,%d) is %s", what, type, x, y, v ? "drawn" : "not drawn");
        }
}

int main(int argc, char **argv)
{
    static const Box none = { 0, 0, 0, 0 };
    static const Box k[][2] = {
        { { 0, 0, 0, 0 }, { 16, 16, 24, 24 } },       { { 0, 0, 128, 128 }, { 16, 16, 24, 24 } },
        { { 96, 96, 160, 160 }, { 16, 16, 24, 24 } }, { { 1, 1, 254, 254 }, { 0, 0, 0, 0 } },
        { { 255, 255, 256, 256 }, { 0, 0, 0, 0 } },   { { 8, 16, 3848, 3856 }, { 0, 0, 0, 0 } },
        { { 60, 60, 124, 124 }, { 0, 0, 64, 64 } },
    };
    Box all[8];
    static const float I[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    int off = argc > 1 && !strcmp(argv[1], "off");
    uint32_t i, t;

    m(0x0200, (uint32_t)W << 16); m(0x0204, (uint32_t)H << 16);
    m(0x0210, SURF); m(0x0214, ZETA);
    m(0x1720, POS); m(0x1760, 2 | (3 << 4) | (12 << 8));
    m(0x172C, COL); m(0x176C, 0 | (4 << 4) | (4 << 8));

    m(0x0358, 0x01010101u);
    m(0x0208, 0x0028); m(0x020C, (W * 4u) << 16 | W * 4u);
    scene("never set", 0, NULL, 0, 1, 1);
    all[0] = k[6][0]; all[1] = k[6][1];
    set(0, all[0]); set(1, all[1]);
    for (t = 0; t < 2; t++)                        /* no matrix set yet: the title's pixels */
        scene("without a transform", t, all, 2, 1, off);
    for (i = 0; i < 16; i++)
        mf(0x0680 + 4 * i, I[i]);                  /* composite: positions are pixels */
    for (i = 0; i < sizeof k / sizeof k[0]; i++)
        for (t = 0; t < 2; t++) {
            set(0, k[i][0]); set(1, k[i][1]);
            /* the other slots hold 0: a rectangle of the first pixel alone */
            all[0] = k[i][0]; all[1] = k[i][1]; all[2] = none;
            scene("two", t, all, 3, 1, off);
        }
    for (i = 0; i < 8; i++) {
        Box b = { (int)i * 30, (int)i * 20, (int)i * 30 + 10 + (int)i, (int)i * 20 + 40 };
        all[i] = b;
        set((int)i, b);
    }
    for (t = 0; t < 2; t++)
        scene("eight", t, all, 8, 1, off);
    m(0x0200, (uint32_t)(W / 2) << 16);
    m(0x0208, 0x1028);                             /* two samples across */
    scene("anti-aliased", 0, all, 8, 2, off);
    if (!s_fail)
        printf("nv2a window clip%s: ok\n", off ? " off" : "");
    return s_fail ? 1 : 0;
}
