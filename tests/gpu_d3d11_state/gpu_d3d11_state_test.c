/* State that changes what the D3D11 back end draws besides the shaders: every
 * scene is drawn by the software rasteriser and then by the back end, on D3D's
 * software device, and the two have to agree.
 *
 *   - polygon offset, through the fixed function and through a vertex program;
 *   - visibility tests: the number of pixels in the title's report;
 *   - a texture's border, in the title's colour or clamped;
 *   - bump environment map stages, with each format and both kinds of texture.
 *
 * The rasteriser reads mip level 0 only, so the levels a texture's bias and
 * limits pick are checked against what the registers say. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nv2a_backend.h"
#include "gpu_d3d11.h"

/* tests/gpu_vulkan draws the same pictures on the Vulkan back end, whose header
 * says what its device may do differently. */
#if defined(_WIN32) && !defined(TEST_BACK_END)
#define TEST_BACK_END
#endif
#ifndef FILTER_STEPS
#define FILTER_STEPS 0          /* colour steps a filtered picture may be off by, more */
#endif
#ifndef ANY_BORDER
#define ANY_BORDER 1            /* a border takes any colour */
#define ANISOTROPY 1
#endif

#define W 32
#define H 32
#define COLOR_AT  0x10000u
#define ZETA_AT   0x20000u
#define TEX_AT    0x30000u
#define LINEAR_AT 0x31000u
#define BUMP_AT   0x32000u
#define MIPS_AT   0x34000u
#define POS_AT    0x38000u
#define DIFF_AT   0x39000u
#define TC_AT     0x3A000u
#define REPORT_AT 0x3B000u
#define MEM_BYTES 0x40000u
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

extern void nv2a_pb_exec_method(uint32_t subch, uint32_t method, uint32_t param);
static void m(uint32_t method, uint32_t param) { nv2a_pb_exec_method(0, method, param); }
static uint32_t f2u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static void mf(uint32_t method, float f) { m(method, f2u(f)); }

extern void nv2a_pb_exec_walk_end(void);

static int s_fail;

/* ---- pictures, kept from the rasteriser ---------- */

#define MAX_SHOTS 400
static uint32_t s_shot[MAX_SHOTS][W * H], s_shots;
static int s_check;

static void flip(void) { m(0x0130, 0); }           /* FLIP_STALL: into guest memory */

static int same_colour(uint32_t a, uint32_t b, int by)
{
    uint32_t c;
    for (c = 0; c < 32; c += 8) {
        int d = (int)((a >> c) & 0xFF) - (int)((b >> c) & 0xFF);
        if (d > by || d < -by)
            return 0;
    }
    return 1;
}

static void picture(const char *what, int i, int by)
{
    uint32_t p, v, bad = 0, plain = 0, at = 0;

    flip();
    if (s_shots == MAX_SHOTS) { printf("FAIL: too many pictures\n"); exit(1); }
    for (p = 0; p < W * H; p++) {
        memcpy(&v, s_mem + COLOR_AT + 4u * p, 4);
        if (!s_check) {
            s_shot[s_shots][p] = v;
            plain += v == s_shot[s_shots][0];
        } else if (!same_colour(v, s_shot[s_shots][p], by) && !bad++) {
            at = p;
        }
    }
    if (bad) {
        memcpy(&v, s_mem + COLOR_AT + 4u * at, 4);
        printf("FAIL %s %d: %u pixels off, (%u,%u) is %08X, the rasteriser's %08X\n", what, i, bad,
               at % W, at / W, v, s_shot[s_shots][at]);
        s_fail++;
    }
    if (!s_check && plain == W * H) {
        printf("FAIL %s %d: the rasteriser's picture is all %08X\n", what, i, s_shot[s_shots][0]);
        s_fail++;
    }
    s_shots++;
}

/* ---- vertices ------------------------------------------------------------- */

enum { MUX_TEMP = 1, MUX_INPUT = 2, MUX_CONST = 3 };
#define SWZ_XYZW 0x1B
#define MAC_MOV 1
typedef struct { int mux, reg; } Src;

/* One instruction in the layout nv2a_vsh_interp.c documents. A read of an
 * input or a constant takes its index from the shared fields (vin, cidx).
 * to_o: 1 writes o[oaddr] (0 = oPos, 3 = oD0), 0 writes c[oaddr]. */
static void ins(uint32_t w[4], int mac, Src a, Src b, Src c, int vin, int cidx,
                int to_o, int oaddr, int final)
{
    w[0] = 0;
    w[1] = (uint32_t)mac << 21 | (uint32_t)cidx << 13 | (uint32_t)vin << 9 | SWZ_XYZW;
    w[2] = (uint32_t)a.reg << 28 | (uint32_t)a.mux << 26 | SWZ_XYZW << 17
         | (uint32_t)b.reg << 13 | (uint32_t)b.mux << 11 | SWZ_XYZW << 2
         | (uint32_t)(c.reg >> 2);
    w[3] = (uint32_t)(c.reg & 3) << 30 | (uint32_t)c.mux << 28
         | 0xFu << 12 | (uint32_t)to_o << 11 | (uint32_t)oaddr << 3 | (uint32_t)final;
}

/* oPos, oD0 and the first two texture coordinates as the inputs have them. */
static void program(void)
{
    static const int k[4] = { 0, 3, 9, 10 };
    const Src none = { 0, 0 };
    uint32_t p[4];
    int i, j;

    m(0x1E9C, 0);                                  /* _PROGRAM_LOAD: slot 0 */
    for (i = 0; i < 4; i++) {
        ins(p, MAC_MOV, (Src){ MUX_INPUT, 0 }, none, none, k[i], 0, 1, k[i], i == 3);
        for (j = 0; j < 4; j++)
            m(0x0B00 + 4u * (uint32_t)j, p[j]);
    }
    m(0x1EA0, 0);                                  /* _PROGRAM_START */
}

/* A rectangle with the coordinates of stages 0 and 1 running from lo to hi, its
 * depth z at the left and zs more with each pixel to the right. */
static void rect(float x0, float y0, float x1, float y1, float z, float zs, float lo, float hi,
                 uint32_t argb)
{
    static const float c[6][2] = { {0, 0}, {1, 0}, {1, 1}, {0, 0}, {1, 1}, {0, 1} };
    uint32_t i;

    for (i = 0; i < 6; i++) {
        float x = c[i][0] != 0 ? x1 : x0;
        float p[3] = { x, c[i][1] != 0 ? y1 : y0, z + zs * (x - x0) };
        float t[4] = { lo + (hi - lo) * c[i][0], lo + (hi - lo) * c[i][1], 0, 1 };
        memcpy(s_mem + POS_AT + 12 * i, p, 12);
        memcpy(s_mem + DIFF_AT + 4 * i, &argb, 4);
        memcpy(s_mem + TC_AT + 16 * i, t, 16);
    }
    m(0x17FC, 5); m(0x1810, 5u << 24); m(0x17FC, 0);
}

static void clear(uint32_t argb)
{
    m(0x1D8C, 0xFFFFFF00u); m(0x1D90, argb); m(0x1D94, 0xF3);
}

static void depth(uint32_t test, uint32_t func, uint32_t write)
{
    m(0x030C, test); m(0x0354, func); m(0x035C, write);
}

/* ---- polygon offset ------------------------------------------------------- */

static void offsets(void)
{
    /* slope of the plane, SCALE_FACTOR, BIAS, and how far in front of it the
     * second plane is */
    static const float k[][4] = {
        { 0, 0, 8, 4 }, { 0, 0, 8, 12 }, { 0, 0, -8, -4 }, { 64, 2, 0, 100 }, { 64, 2, 0, 160 },
        { 64, 1, 20, 80 }, { 64, 1, 20, 90 }, { -64, -1, 0, -60 }, { -64, -1, 0, -70 },
        { 256, 0.5f, -32, 90 }, { 256, 0.5f, -32, 100 } };
    int i, vp;

    for (vp = 0; vp < 2; vp++)
        for (i = 0; i < (int)(sizeof k / sizeof k[0]); i++) {
            m(0x1E94, vp ? 2 : 0);
            clear(0xFF000040u);
            depth(1, 0x207, 1);                    /* ALWAYS */
            mf(0x0384, k[i][1]); mf(0x0388, k[i][2]);
            m(0x0338, 1);
            rect(0, 0, 24, 24, 100000, k[i][0], 0, 1, 0xFFFF0000u);
            m(0x0338, 0);
            depth(1, 0x201, 0);                    /* LESS than what that left */
            rect(0, 8, 32, 32, 100000 + k[i][3], k[i][0], 0, 1, 0xFF00FF00u);
            picture("polygon offset", i + 100 * vp, 0);
        }
    m(0x1E94, 0);
    depth(0, 0x207, 0);
}

/* ---- visibility tests ------------------------------------------------------- */

static void counting(int on) { m(0x17CC, (uint32_t)on); }

static void begin(void) { m(0x17C8, 1); counting(1); }

static void report(uint32_t i)
{
    memset(s_mem + REPORT_AT + 16 * i, 0xFF, 16);
    m(0x17D0, 1u << 24 | (REPORT_AT + 16 * i));
}

static uint32_t seen(uint32_t i)
{
    uint32_t v[4];
    memcpy(v, s_mem + REPORT_AT + 16 * i, 16);
    if (v[3]) { printf("FAIL: report %u is not done\n", i); s_fail++; }
    return v[2];
}

static void visibility(void)
{
    static const uint32_t want[] = { 256, 128, 0, 0, 512, 64, 256, 1024, 512 };
    uint32_t i;
    int vp;

    for (vp = 0; vp < 2; vp++) {
        m(0x1E94, vp ? 2 : 0);
        clear(0xFF000000u);
        depth(1, 0x201, 1);
        rect(0, 0, 16, 32, 1000, 0, 0, 1, 0xFFFFFFFFu);      /* the wall: the left half */
        m(0x0358, 0);                                      /* as D3D titles do: no colour */
        depth(1, 0x201, 0);
        begin(); rect(16, 0, 32, 16, 2000, 0, 0, 1, ~0u); counting(0); report(0);   /* beside it */
        begin(); rect(8, 0, 24, 16, 2000, 0, 0, 1, ~0u); counting(0); report(1);    /* half behind */
        begin(); rect(0, 0, 16, 16, 2000, 0, 0, 1, ~0u); counting(0); report(2);    /* behind it */
        begin(); counting(0); report(3);                                             /* nothing */
        begin(); rect(16, 0, 32, 16, 2000, 0, 0, 1, ~0u);                            /* in two parts, */
        counting(0); rect(16, 0, 32, 32, 2000, 0, 0, 1, ~0u); counting(1);           /* one not counted */
        rect(16, 16, 32, 32, 2000, 0, 0, 1, ~0u); counting(0); report(4);
        begin(); rect(0, 0, 8, 8, 500, 0, 0, 1, ~0u); report(5);                     /* read on the way */
        rect(0, 8, 24, 16, 500, 0, 0, 1, ~0u); counting(0); report(6);
        m(0x0358, 0x01010101u);
        begin(); m(0x0200, 16u << 16);                     /* a clear of a part does not count */
        m(0x0358, 0x00000001u); clear(0xFF0000FFu); m(0x0358, 0x01010101u);
        m(0x0200, (uint32_t)W << 16);
        depth(0, 0x207, 0);
        rect(0, 0, 32, 32, 0, 0, 0, 1, 0xFFFFFFFFu); counting(0); report(7);
        m(0x028C, 0x14u << 8);                             /* final alpha: the vertices' */
        m(0x0300, 1); m(0x033C, 0x204); m(0x0340, 0x80);   /* alpha test: GREATER than 80h */
        begin(); rect(0, 0, 32, 16, 0, 0, 0, 1, 0xC0FFFFFFu);
        rect(0, 16, 32, 32, 0, 0, 0, 1, 0x40FFFFFFu); counting(0); report(8);
        m(0x0300, 0); m(0x028C, 0x20u << 8);
        nv2a_pb_exec_walk_end();
        for (i = 0; i < 9; i++) {
            uint32_t n = seen(i);
            /* The rasteriser counts a pixel on the line between two triangles for
             * both: up to one a row more. */
            if (n < want[i] || n > want[i] + (s_check ? 0 : 32)) {
                printf("FAIL visibility %u vp %d: %u pixels, want %u\n", i, vp, n, want[i]);
                s_fail++;
            }
        }
    }
    m(0x1E94, 0);
}

/* ---- textures ---------------------------------------------------------------- */

static uint32_t morton(uint32_t x, uint32_t y)
{
    uint32_t i, at = 0;
    for (i = 0; i < 4; i++)
        at |= ((x >> i) & 1u) << (2 * i) | ((y >> i) & 1u) << (2 * i + 1);
    return at;
}

static uint32_t wave(uint32_t x) { x &= 15; return (x < 8 ? x : 15 - x) * 34u; }

static void textures(void)
{
    static const uint32_t level[5] = { 0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFFF00u, 0xFFFF00FFu };
    uint32_t x, y, i, at = MIPS_AT;

    for (y = 0; y < 16; y++)
        for (x = 0; x < 16; x++) {
            uint32_t c = 0xFF000000u | wave(x) << 16 | wave(y) << 8 | wave(x + 4);
            int du = (int)(x * 9) - 64, dv = 60 - (int)(y * 8);
            uint32_t b = (uint32_t)(du & 0xFF) | (uint32_t)(dv & 0xFF) << 8 | (x * 12 + 40) << 16;
            uint16_t vu = (uint16_t)b;
            uint16_t lvu = (uint16_t)(((uint32_t)(du / 8) & 31) << 11 | (x * 3 + 8) << 5 | ((uint32_t)(dv / 8) & 31));
            memcpy(s_mem + TEX_AT + 4 * morton(x, y), &c, 4);
            memcpy(s_mem + LINEAR_AT + 4 * (16 * y + x), &c, 4);
            memcpy(s_mem + BUMP_AT + 4 * morton(x, y), &b, 4);
            memcpy(s_mem + BUMP_AT + 0x400 + 2 * morton(x, y), &vu, 2);
            memcpy(s_mem + BUMP_AT + 0x800 + 2 * morton(x, y), &lvu, 2);
            memcpy(s_mem + BUMP_AT + 0xC00 + 2 * (16 * y + x), &vu, 2);
        }
    for (i = 0; i < 5; i++)                        /* 16x16 down to 1x1, a colour each */
        for (x = 0; x < (256u >> (2 * i)); x++, at += 4)
            memcpy(s_mem + at, &level[i], 4);
}

static void stage(uint32_t st, uint32_t at, uint32_t fmt, int lin, uint32_t pitch, uint32_t wrap,
                  uint32_t filter)
{
    uint32_t r = 0x1B00 + 0x40 * st;

    m(r, at);
    m(r + 4, (lin ? fmt << 8 : fmt << 8 | 4u << 20 | 4u << 24) | 1u << 16 | 2u << 4);
    m(r + 8, wrap | wrap << 8);
    m(r + 0xC, 1u << 30 | 0xFFFu << 6);
    m(r + 0x10, pitch << 16);
    m(r + 0x14, filter);
    m(r + 0x1C, 16u << 16 | 16u);
}

#define NEAREST (1u << 24 | 1u << 16)
#define LINEAR  (2u << 24 | 2u << 16)

static void borders(void)
{
    int i;

    for (i = 0; i < 16; i++) {
        int lin = i & 1;
        stage(0, lin ? LINEAR_AT : TEX_AT, lin ? 0x12 : 0x06, lin, 64, 4, (i & 2) ? LINEAR : NEAREST);
        /* BORDER_SOURCE: the title's colour, or none */
        m(0x1B04, (lin ? 0x1200u : 0x600u | 4u << 20 | 4u << 24) | 1u << 16 | 2u << 4 | (i & 4 ? 8u : 0));
        if (i & 8)
            m(0x1B08, 4u | 3u << 8);               /* one axis clamps */
        m(0x1B24, ANY_BORDER ? 0x80FF2060u : 0xFFFFFFFFu);
        clear(0xFF101010u);
        m(0x1E70, 1); m(0x0288, 8u);
        rect(0, 0, W, H, 0, 0, lin ? -7.9f : -0.49375f, lin ? 24.1f : 1.50625f, ~0u);
        picture("border", i, (i & 2) ? 2 + FILTER_STEPS : 0);
    }
    m(0x1E70, 0); m(0x0288, 4u);
}

static void bumps(void)
{
    static const struct { uint32_t at, fmt; int lin; uint32_t pitch; } map[] = {
        { BUMP_AT, 0x08, 0, 0 }, { BUMP_AT, 0x07, 0, 0 }, { BUMP_AT + 0x400, 0x0A, 0, 0 },
        { BUMP_AT + 0x400, 0x28, 0, 0 }, { BUMP_AT + 0x800, 0x09, 0, 0 }, { BUMP_AT + 0xC00, 0x15, 1, 32 } };
    static const float mat[6] = { 0.30f, -0.12f, 0.17f, 0.26f, 1.5f, 0.1f };
    int i, lin, mode, vp;
    uint32_t k;

    for (vp = 0; vp < 2; vp++)
        for (i = 0; i < 6; i++)
            for (lin = 0; lin < 2; lin++)
                for (mode = 6; mode < 8; mode++) {
                    float size = lin ? 16.0f : 1.0f;
                    m(0x1E94, vp ? 2 : 0);
                    stage(0, map[i].at, map[i].fmt, map[i].lin, map[i].pitch, 1, NEAREST);
                    stage(1, lin ? LINEAR_AT : TEX_AT, lin ? 0x12 : 0x06, lin, 64, 1, LINEAR);
                    for (k = 0; k < 6; k++)
                        mf(0x1B68 + 4 * k, k < 4 ? mat[k] * size : mat[k]);
                    /* stage 0 in its own units, stage 1 in its own: two streams */
                    m(0x1744, TC_AT); m(0x1748, TC_AT + 0x100);
                    clear(0xFF101010u);
                    m(0x1E70, 1u | (uint32_t)mode << 5);
                    m(0x0288, 9u);
                    {
                        static const float c[6][2] = { {0, 0}, {1, 0}, {1, 1}, {0, 0}, {1, 1}, {0, 1} };
                        for (k = 0; k < 6; k++) {
                            float t[4] = { c[k][0] * size, c[k][1] * size, 0, 1 };
                            memcpy(s_mem + TC_AT + 0x100 + 16 * k, t, 16);
                        }
                    }
                    rect(0, 0, W, H, 0, 0, 0, map[i].lin ? 16.0f : 1.0f, ~0u);
                    picture("bump", 1000 * vp + 100 * i + 10 * lin + mode, 3 + FILTER_STEPS);
                }
    m(0x1E94, 0); m(0x1E70, 0); m(0x0288, 4u); m(0x1748, TC_AT);
}

/* Which level is drawn: a 16x16 texture over 32x32 pixels shown `times` over. */
static void levels(void)
{
    static const struct { float times; int bias, lo, hi; uint32_t min; uint32_t want; } k[] = {
        { 2, 0, 0, 0xFFF, 3, 0xFFFF0000u },        /* a texel a pixel: level 0 */
        { 4, 0, 0, 0xFFF, 3, 0xFF00FF00u },        /* two: level 1 */
        { 8, 0, 0, 0xFFF, 3, 0xFF0000FFu },        /* four: level 2 */
        { 2, 256, 0, 0xFFF, 3, 0xFF00FF00u },      /* a bias of a level */
        { 8, -256, 0, 0xFFF, 3, 0xFF00FF00u },     /* and of one the other way */
        { 2, 0, 512, 0xFFF, 3, 0xFF0000FFu },      /* no larger than level 2 */
        { 8, 0, 0, 256, 3, 0xFF00FF00u },          /* no smaller than level 1 */
        { 8, 0, 0, 0xFFF, 1, 0xFFFF0000u },        /* no mipmapping: level 0, */
        { 2, 512, 0, 0xFFF, 1, 0xFFFF0000u } };    /* whatever the bias */
    uint32_t v;
    int i;

    for (i = 0; i < (int)(sizeof k / sizeof k[0]); i++) {
        stage(0, MIPS_AT, 0x06, 0, 0, 1, 1u << 24 | k[i].min << 16 | ((uint32_t)k[i].bias & 0x1FFF));
        m(0x1B04, 0x600u | 4u << 20 | 4u << 24 | 5u << 16 | 2u << 4);
        m(0x1B0C, 1u << 30 | (uint32_t)k[i].lo << 18 | (uint32_t)k[i].hi << 6);
        m(0x1E70, 1); m(0x0288, 8u);
        rect(0, 0, W, H, 0, 0, 0, k[i].times, ~0u);
        flip();
        memcpy(&v, s_mem + COLOR_AT + 4u * (W * 9 + 9), 4);
        if (v != k[i].want) {
            printf("FAIL level %d: %08X, want %08X\n", i, v, k[i].want);
            s_fail++;
        }
    }
    /* A floor seen at a slant: eight times as many texels down as across. With an
     * anisotropy of 8 it keeps the sharp level, without it takes a blurred one. */
    for (i = 0; i < 2; i++) {
        static const float c[6][2] = { {0, 0}, {1, 0}, {1, 1}, {0, 0}, {1, 1}, {0, 1} };
        uint32_t j;
        stage(0, MIPS_AT, 0x06, 0, 0, 1, 2u << 24 | 4u << 16);
        m(0x1B04, 0x600u | 4u << 20 | 4u << 24 | 5u << 16 | 2u << 4);
        m(0x1B0C, 1u << 30 | 0xFFFu << 6 | (i ? 3u << 4 : 0));
        m(0x1744, TC_AT + 0x200);
        for (j = 0; j < 6; j++) {
            float t[4] = { c[j][0] * 2, c[j][1] * 16, 0, 1 };
            memcpy(s_mem + TC_AT + 0x200 + 16 * j, t, 16);
        }
        rect(0, 0, W, H, 0, 0, 0, 1, ~0u);
        m(0x1744, TC_AT);
        flip();
        memcpy(&v, s_mem + COLOR_AT + 4u * (W * 9 + 9), 4);
        if ((v == 0xFFFF0000u) != (i && ANISOTROPY)) {
            printf("FAIL anisotropy %s: %08X\n", i ? "8" : "off", v);
            s_fail++;
        }
    }
    m(0x1E70, 0); m(0x0288, 4u);
}

static void run(int check)
{
    s_check = check;
    s_shots = 0;
    offsets();
    visibility();
    borders();
    bumps();
    if (check)
        levels();
}

int main(void)
{
    static const float I[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    uint32_t k;

#ifdef TEST_BACK_END
    _putenv("RECOMP_RASTER_THREADS=1");
    _putenv("RECOMP_BUMP_ENV=1");
    _putenv("RECOMP_GPU_BACKEND=d3d11");
#else
    setenv("RECOMP_RASTER_THREADS", "1", 1);
    setenv("RECOMP_BUMP_ENV", "1", 1);
#endif
    textures();
    m(0x0200, (uint32_t)W << 16); m(0x0204, (uint32_t)H << 16);
    m(0x0208, 0x0028); m(0x020C, (W * 4u) << 16 | W * 4u); m(0x0210, COLOR_AT); m(0x0214, ZETA_AT);
    for (k = 0; k < 16; k++)
        mf(0x0680 + 4 * k, I[k]);
    m(0x1E94, 0);
    m(0x1720, POS_AT);  m(0x1760, 2 | (3 << 4) | (12 << 8));
    m(0x172C, DIFF_AT); m(0x176C, 0 | (4 << 4) | (4 << 8));
    for (k = 0; k < 2; k++) {
        m(0x1744 + 4 * k, TC_AT);
        m(0x1784 + 4 * k, 2 | (4 << 4) | (16 << 8));
    }
    m(0x1E60, 0); m(0x1E70, 0); m(0x0288, 4u); m(0x028C, 0x20u << 8);
    m(0x0358, 0x01010101u);
    program();
    run(0);
    printf("%u pictures by the rasteriser\n", s_shots);
#ifdef TEST_BACK_END
    if (!gpu_d3d11_backend_start()) {
        printf("FAIL: the back end did not start\n");
        return 1;
    }
    run(1);
    printf("%u pictures compared\n", s_shots);
#endif
    if (!s_fail)
        printf("d3d11 state: ok\n");
    return s_fail ? 1 : 0;
}
