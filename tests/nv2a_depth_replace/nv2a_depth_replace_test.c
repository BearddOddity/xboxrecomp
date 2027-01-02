/* Depth from two dot products, the DOT_ZW stage mode (RECOMP_DEPTH_REPLACE=1).
 *
 * The sixteen ramps of the "DotZW gradient" suite of abaire's nxdk_pgraph_tests,
 * 256 by 40 pixels each, and the depths a console printed for four places of each
 * (https://abaire.github.io/nxdk_pgraph_tests_golden_results); the last digit may
 * differ by what two ways of interpolating differ. Then the depth test against the
 * new depth, and depths out of range. Run as "off", with RECOMP_DEPTH_REPLACE=0,
 * the depth is the triangle's, as without the switch. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { W = 256, H = 40, SURF = 0x10000, ZETA = 0x80000, POS = 0x1000, COL = 0x3000, TC = 0x4000, TEX = 0x5000 };
#define MEM_BYTES 0x100000u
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

/* z and w at the corners: upper left, upper right, lower right, lower left. */
typedef struct { float z[4], w[4]; uint32_t want[4]; } Ramp;
#define ALL(v) { v, v, v, v }
#define ACROSS(a, b) { a, b, b, a }
#define DOWN(a, b) { a, a, b, b }
static const Ramp k_ramps[] = {
    { ACROSS(0, 256), ALL(1), { 0x2, 0x55, 0xAA, 0xFD } },
    { ACROSS(0, 4096), ALL(1), { 0x28, 0x558, 0xAA8, 0xFD8 } },
    { ACROSS(0, 65536), ALL(1), { 0x280, 0x5580, 0xAA80, 0xFD80 } },
    { ACROSS(0, 16777216), ALL(1), { 0x28002, 0x558000, 0xAA8002, 0xFD8002 } },
    { ALL(4096), ACROSS(1, 2), { 0xFD8, 0xBFE, 0x99A, 0x80A } },
    { ALL(4096), ACROSS(1, 4), { 0xF8B, 0x7FE, 0x556, 0x407 } },
    { ALL(4096), ACROSS(1, 16), { 0xDF4, 0x2A9, 0x174, 0x102 } },
    { ALL(65536), ACROSS(2, 1), { 0x80A0, 0x99A8, 0xBFE8, 0xFD86 } },
    { ACROSS(0, 4096), ACROSS(1, 2), { 0x27, 0x401, 0x665, 0x7F5 } },
    { ACROSS(0, 65536), ACROSS(1, 4), { 0x26D, 0x2AB5, 0x38DE, 0x3FD7 } },
    { ACROSS(4096, 0), ACROSS(1, 4), { 0xF64, 0x552, 0x1C8, 0xA } },
    { ACROSS(0, 4096), ACROSS(4, 1), { 0xA, 0x1C8, 0x552, 0xF64 } },
    { { 0, 4096, 8192, 4096 }, ALL(1), { 0x128, 0xABE, 0x1541, 0x1ED8 } },
    { ALL(4096), { 1, 2.5f, 4, 2.5f }, { 0xE6F, 0x7F8, 0x558, 0x41C } },
    { DOWN(0, 4096), ALL(1), { 0x100, 0x566, 0xA99, 0xF00 } },
    { ALL(4096), DOWN(1, 4), { 0xD79, 0x7F3, 0x55B, 0x432 } },
};
static const int k_at[4][2] = { { 2, 2 }, { 85, 13 }, { 170, 26 }, { 253, 37 } };

static uint32_t pixel(int x, int y)
{
    uint32_t v;
    memcpy(&v, s_mem + SURF + 4 * (y * W + x), 4);
    return v;
}

static void stages(int on)                         /* 0: a texture, 1: DOT_PRODUCT, 2: DOT_ZW */
{
    m(0x1E70, on ? 1u | 0x11u << 5 | 0x0Au << 10 : 0u);
}

static void ramp(const Ramp *r, uint32_t color)
{
    int i;
    for (i = 0; i < 4; i++) {
        float t[3][4] = { { 0, 0, 0, 1 }, { 0, 0, 0, 1 }, { 0, 0, 0, 1 } };
        t[1][0] = r->z[i]; t[2][0] = r->w[i];
        memcpy(s_mem + TC + 48 * i, t, 48);
    }
    stages(1);
    rect(0, 0, W, H, 77, color);
    stages(0);
}

/* The depth stored at a pixel: what is drawn there at a depth passes or not. */
static uint32_t depth(int x, int y)
{
    uint32_t lo = 0, hi = 0xFFFFFF;
    m(0x0354, 0x206); m(0x035C, 0);                /* GEQUAL, no depth writes */
    m(0x0200, 1u << 16 | (uint32_t)x); m(0x0204, 1u << 16 | (uint32_t)y);
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2, none = 0;
        memcpy(s_mem + SURF + 4 * (y * W + x), &none, 4);
        rect((float)x, (float)y, (float)x + 1, (float)y + 1, (float)mid, 0xFFFFFFFFu);
        if (pixel(x, y)) hi = mid;
        else lo = mid + 1;
    }
    m(0x0200, (uint32_t)W << 16); m(0x0204, (uint32_t)H << 16);
    m(0x0354, 0x201); m(0x035C, 1);
    return lo;
}

static void clear(void) { m(0x1D94, 0xF3); }

int main(int argc, char **argv)
{
    static const float I[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    int off = argc > 1 && !strcmp(argv[1], "off");
    uint32_t i;

    m(0x0200, (uint32_t)W << 16); m(0x0204, (uint32_t)H << 16);
    m(0x0210, SURF); m(0x0214, ZETA);
    for (i = 0; i < 16; i++)
        mf(0x0680 + 4 * i, I[i]);                  /* composite: positions are pixels */
    m(0x1720, POS); m(0x1760, 2 | (3 << 4) | (12 << 8));
    m(0x172C, COL); m(0x176C, 0 | (4 << 4) | (4 << 8));
    for (i = 0; i < 3; i++) {
        m(0x1744 + 4 * i, TC + 16 * i);            /* attributes 9-11: float4 */
        m(0x1784 + 4 * i, 2 | (4 << 4) | (48 << 8));
    }
    /* Stage 0 reads red: the dot products are the coordinates' s. */
    for (i = 0; i < 16; i++) {
        static const uint32_t red = 0xFFFF0000u;
        memcpy(s_mem + TEX + 4 * i, &red, 4);
    }
    m(0x1B00, TEX); m(0x1B04, 1u | 2u << 4 | 0x12u << 8 | 1u << 16); m(0x1B08, 0x0303);
    m(0x1B0C, 1u << 30); m(0x1B10, 16u << 16); m(0x1B14, 1u << 24 | 1u << 16); m(0x1B1C, 4u << 16 | 4u);
    m(0x1E74, 0); m(0x1E78, 0);                    /* colours as 0 to 1; stage 2 works on stage 0 */
    m(0x1E60, 0); m(0x0288, 4u); m(0x028C, 0x20u << 8);        /* the vertex colour, alpha 1 */
    m(0x0358, 0x01010101u);
    m(0x0208, 0x0028); m(0x020C, (W * 4u) << 16 | W * 4u);
    m(0x1D98, (W - 1) << 16); m(0x1D9C, (H - 1) << 16);
    m(0x1D8C, 0xFFFFFF00u); m(0x1D90, 0);
    m(0x030C, 1); m(0x0354, 0x201); m(0x035C, 1);
    mf(0x0394, 0); mf(0x0398, 16777215.0f);

    if (off) {
        clear(); ramp(&k_ramps[1], 0xFFFFFFFFu);
        CHECK(depth(85, 13) == 77, "off: %06X", depth(85, 13));
    } else {
        static const Ramp far_out = { ACROSS(-4096, 4096), ALL(1), { 0, 0, 0, 0 } };
        static const Ramp no_w = { ALL(4096), ALL(0), { 0, 0, 0, 0 } };
        int k, j;
        for (k = 0; k < (int)(sizeof k_ramps / sizeof k_ramps[0]); k++) {
            clear(); ramp(&k_ramps[k], 0xFFFFFFFFu);
            for (j = 0; j < 4; j++) {
                uint32_t d = depth(k_at[j][0], k_at[j][1]), want = k_ramps[k].want[j];
                CHECK(d + 2 >= want && d <= want + 2, "ramp %d at (%d,%d): %06X, a console %06X",
                      k, k_at[j][0], k_at[j][1], d, want);
            }
        }
        clear();                                   /* against what is there */
        rect(0, 0, W, H, 2048, 0xFF0000FFu);
        ramp(&k_ramps[1], 0xFF00FF00u);
        CHECK(pixel(100, 20) == 0xFF00FF00u && pixel(140, 20) == 0xFF0000FFu,
              "depth test: %08X %08X", pixel(100, 20), pixel(140, 20));
        clear(); ramp(&far_out, 0xFFFFFFFFu);
        CHECK(!pixel(100, 20) && pixel(140, 20), "below 0: %08X %08X", pixel(100, 20), pixel(140, 20));
        clear(); ramp(&no_w, 0xFFFFFFFFu);
        CHECK(!pixel(100, 20), "over 0: %08X", pixel(100, 20));
    }
    if (!s_fail)
        printf("nv2a depth replace%s: ok\n", off ? " off" : "");
    return s_fail ? 1 : 0;
}
