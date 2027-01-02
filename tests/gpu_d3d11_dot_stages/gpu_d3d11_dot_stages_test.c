/* The dot-product and dependent texture stages on the D3D11 back end: every
 * scene is drawn by the software rasteriser and then by the back end, on D3D's
 * software device, and the two pictures have to match.
 *
 * tests/nv2a_dot_stages checks what the rasteriser itself makes of each mode.
 * Here every mode runs with each mapping, with a swizzled and a linear texture
 * at the end, through the fixed function and through a vertex program. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nv2a_backend.h"
#include "gpu_d3d11.h"

#define W 16
#define H 16
#define COLOR_AT  0x10000u
#define NORMAL_AT 0x20000u
#define FLAT_AT   0x21000u
#define LINEAR_AT 0x22000u
#define CUBE_AT   0x24000u
#define DRAWN_AT  0x30000u
#define POS_AT    0x40000u
#define DIFF_AT   0x41000u
#define TC_AT     0x42000u
#define MEM_BYTES 0x50000u
static uint8_t s_mem[MEM_BYTES];

/* How many steps a colour may be off, and how many pixels of a picture may be
 * further off than that. tests/gpu_vulkan allows more: see its as_vulkan.h. */
#ifndef STEPS
#define STEPS 2
#define FURTHER 0
#endif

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

static int s_fail;

/* ---- textures ------------------------------------------------------------ */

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
    uint32_t x, y, f, r = 1;

    for (y = 0; y < 16; y++)
        for (x = 0; x < 16; x++) {
            /* Smooth and the same past an edge: a point a hair off in one of the
             * two pictures is a colour a hair off. */
            uint32_t c = 0xFF000000u | wave(x) << 16 | wave(y) << 8 | wave(x + 4);
            memcpy(s_mem + FLAT_AT + 4 * morton(x, y), &c, 4);
            memcpy(s_mem + LINEAR_AT + 4 * (16 * y + x), &c, 4);
            for (f = 0; f < 6; f++) {
                c = 0xFF000000u | x << 20 | y << 12 | (f + 1) * 40;
                memcpy(s_mem + CUBE_AT + 4 * (256 * f + morton(x, y)), &c, 4);
            }
            r = r * 1103515245u + 12345u;          /* any bytes for the normals */
            c = r ^ r >> 13;
            memcpy(s_mem + NORMAL_AT + 4 * morton(x, y), &c, 4);
        }
}

enum { FLAT, LINEAR, CUBE, DRAWN, KINDS };

static void stage(int st, int kind)
{
    static const uint32_t at[KINDS] = { FLAT_AT, LINEAR_AT, CUBE_AT, DRAWN_AT + 4 * (16 * 4 + 4) };
    uint32_t r = 0x1B00 + 0x40 * (uint32_t)st, lin = kind == LINEAR || kind == DRAWN;

    m(r, st ? at[kind] : NORMAL_AT);
    m(r + 4, (lin ? 0x1200u : 0x600u | 4u << 20 | 4u << 24) | (1u << 16) | (2u << 4)
             | (st && kind == CUBE ? 4u : 0));
    m(r + 8, 1u | (1u << 8));                      /* wrap */
    m(r + 0x10, 64u << 16);
    m(r + 0x14, st && (kind == FLAT || kind == LINEAR) ? (2u << 24) | (2u << 16) : (1u << 24) | (1u << 16));
    m(r + 0x1C, kind == DRAWN ? (8u << 16) | 8u : (16u << 16) | 16u);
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

static void load_program(const uint32_t (*p)[4], int n)
{
    int i, k;
    m(0x1E9C, 0);                            /* _PROGRAM_LOAD: slot 0 */
    for (i = 0; i < n; i++)
        for (k = 0; k < 4; k++)
            m(0x0B00 + 4u * (uint32_t)k, p[i][k]);
    m(0x1EA0, 0);                            /* _PROGRAM_START */
}

/* oPos, oD0 and the four texture coordinates as the inputs have them. */
static void program(void)
{
    static const int in[6] = { 0, 3, 9, 10, 11, 12 }, out[6] = { 0, 3, 9, 10, 11, 12 };
    const Src none = { 0, 0 };
    uint32_t p[6][4];
    int i;

    for (i = 0; i < 6; i++)
        ins(p[i], MAC_MOV, (Src){ MUX_INPUT, 0 }, none, none, in[i], 0, 1, out[i], i == 5);
    load_program((const uint32_t (*)[4])p, 6);
}

/* Stage 1 to 3's rows: their value at the middle and how far it goes to a side. */
static const float k_row[4][4] = {
    { 0, 0, 0, 0 }, { 0.61f, 0.33f, -0.27f, 0.4f }, { -0.23f, 0.71f, 0.42f, -0.7f }, { 0.37f, -0.18f, 0.83f, 0.9f } };
static const float k_side[4][4] = {
    { 0, 0, 0, 0 }, { 0.10f, -0.05f, 0.12f, 0.2f }, { 0.07f, 0.11f, -0.09f, 0.1f }, { -0.12f, 0.06f, 0.08f, -0.3f } };

static int s_inside;                               /* products between 0 and 1 */
static int s_nothing;                              /* products that are all 0 */

static void rect(uint32_t w, uint32_t h, const uint32_t scale[4])
{
    static const float c[6][2] = { {0, 0}, {1, 0}, {1, 1}, {0, 0}, {1, 1}, {0, 1} };
    uint32_t i, st, j;

    for (i = 0; i < 6; i++) {
        float p[3] = { c[i][0] * (float)w, c[i][1] * (float)h, 0 };
        float t[4] = { c[i][0], c[i][1], 0, 1 };
        uint32_t d = 0xFF000000u | (uint32_t)(c[i][0] * 255) << 16 | (uint32_t)(c[i][1] * 255) << 8 | 0x40u;
        memcpy(s_mem + POS_AT + 12 * i, p, 12);
        memcpy(s_mem + DIFF_AT + 4 * i, &d, 4);
        memcpy(s_mem + TC_AT + 16 * i, t, 16);
        for (st = 1; st < 4; st++) {
            for (j = 0; j < 4; j++) {
                t[j] = k_row[st][j] + k_side[st][j] * (c[i][0] + c[i][1] - 1);
                if (s_inside)
                    t[j] = (t[j] < 0 ? -t[j] : t[j]) * 0.5f;
                if (s_nothing && j < 3)
                    t[j] = 0;
                if (j < 3 && scale)
                    t[j] *= (float)scale[st];
            }
            memcpy(s_mem + TC_AT + 0x100 * st + 16 * i, t, 16);
        }
    }
    m(0x17FC, 5); m(0x1810, 5u << 24); m(0x17FC, 0);
}

static void surface(uint32_t at, uint32_t w, uint32_t h)
{
    m(0x0200, w << 16); m(0x0204, h << 16);
    m(0x0208, 0x0028); m(0x020C, w * 4u); m(0x0210, at);
}

/* ---- the scenes ------------------------------------------------------------ */

enum { NONE = 0, TEX2D = 1, CUBEMAP = 3, DOT_ST = 0x09, DOT_ZW = 0x0A, RFLCT_DIFF = 0x0B, RFLCT_SPEC = 0x0C,
       STR_3D = 0x0D, STR_CUBE = 0x0E, AR = 0x0F, GB = 0x10, DOT = 0x11, RFLCT_CONST = 0x12 };

static const struct { uint8_t p[4], show; uint32_t inputs; } k_chains[] = {
    { { TEX2D, DOT, DOT_ST, NONE }, 2, 0 },          { { TEX2D, NONE, DOT, DOT_ST }, 3, 0 },
    { { TEX2D, DOT, DOT, STR_CUBE }, 3, 0 },         { { TEX2D, DOT, DOT, STR_3D }, 3, 0 },
    { { TEX2D, DOT, DOT, RFLCT_SPEC }, 3, 0 },       { { TEX2D, DOT, DOT, RFLCT_CONST }, 3, 0 },
    { { TEX2D, DOT, RFLCT_DIFF, RFLCT_SPEC }, 2, 0 }, { { TEX2D, DOT, RFLCT_DIFF, RFLCT_CONST }, 2, 0 },
    { { TEX2D, DOT, RFLCT_DIFF, RFLCT_CONST }, 3, 0 }, { { TEX2D, AR, NONE, NONE }, 1, 0 },
    { { TEX2D, GB, NONE, NONE }, 1, 0 },             { { TEX2D, TEX2D, GB, NONE }, 2, 1u << 16 },
    { { TEX2D, TEX2D, AR, GB }, 3, 2u << 20 },       { { TEX2D, TEX2D, DOT, DOT_ST }, 3, 1u << 16 | 1u << 20 },
    /* rows that are not complete */
    { { TEX2D, DOT, DOT, NONE }, 1, 0 },             { { TEX2D, TEX2D, DOT_ST, NONE }, 2, 0 },
    { { TEX2D, DOT, DOT_ST, DOT_ST }, 3, 0 },        { { TEX2D, TEX2D, DOT, STR_CUBE }, 3, 0 },
    { { TEX2D, DOT, TEX2D, STR_CUBE }, 3, 0 },       { { TEX2D, DOT, RFLCT_DIFF, STR_CUBE }, 2, 0 },
    { { TEX2D, DOT, RFLCT_DIFF, STR_CUBE }, 3, 0 },  { { TEX2D, DOT, DOT, DOT_ZW }, 3, 0 },
    { { TEX2D, DOT_ST, DOT, STR_CUBE }, 3, 0 },      { { TEX2D, GB, DOT, DOT_ST }, 3, 0 },
    { { TEX2D, DOT, DOT_ST, NONE }, 2, 2u << 16 },   { { TEX2D, TEX2D, GB, NONE }, 2, 2u << 16 },
    { { DOT_ST, NONE, NONE, NONE }, 0, 0 },          { { TEX2D, NONE, NONE, CUBEMAP }, 3, 0 } };
#define CHAINS (sizeof k_chains / sizeof k_chains[0])
#define FULL 14                                    /* the ones before show a texture */

#define NOTHING 0x10000u                           /* every row is 0, 0, 0 */
static const uint32_t k_maps[] = { 0x000, 0x321, 0x132, 0x213, 0x114, 0x541, 0x474, 0x747, 0x116, 0x111 | NOTHING };
#define MAPS (sizeof k_maps / sizeof k_maps[0])

/* Past the edge of a texture that is part of a target the back end reads the
 * target, so that kind stays inside: the products of positive numbers alone. */
static int skipped(uint32_t chain, uint32_t map, int kind)
{
    return kind == DRAWN && (map || (chain != 0 && chain != 1 && chain != 3));
}

static uint32_t s_shot[2 * CHAINS * MAPS * KINDS][W * H];

static void scene(uint32_t vp, uint32_t chain, uint32_t map, int kind)
{
    uint32_t scale[4] = { 1, 1, 1, 1 }, st;
    const uint8_t *p = k_chains[chain].p;

    m(0x0358, 0x01010101u);
    if (kind == DRAWN) {                           /* a target whose middle is the texture */
        surface(DRAWN_AT, W, H);
        m(0x1E70, 0);
        m(0x0288, 4u);                             /* final: D = the diffuse colour */
        rect(W, H, NULL);
    }
    surface(COLOR_AT, W, H);
    for (st = 0; st < 4; st++) {
        stage((int)st, st ? kind : FLAT);
        /* A colour that goes into a product is read unfiltered: the software
         * device's filter is a step or two off, and the product multiplies that. */
        if (st && p[st] == TEX2D)
            m(0x1B14 + 0x40 * st, (1u << 24) | (1u << 16));
        /* A texture addressed in texels takes the products so; a stage that
         * reads one at its own coordinates does as well. */
        if (st && (kind == LINEAR || kind == DRAWN))
            scale[st] = p[st] == TEX2D ? 16 : kind == DRAWN ? 8 : 12;
    }
    s_inside = kind == DRAWN;
    s_nothing = (k_maps[map] & NOTHING) != 0;
    m(0x1E94, vp ? 2 : 0);                         /* TRANSFORM_EXECUTION_MODE */
    m(0x1E70, p[0] | (uint32_t)p[1] << 5 | (uint32_t)p[2] << 10 | (uint32_t)p[3] << 15);
    m(0x1E78, k_chains[chain].inputs);
    m(0x1E74, k_maps[map] & 0xFFFu);
    m(0x0288, 8u + k_chains[chain].show);          /* final: D = that stage */
    rect(W, H, scale);
    m(0x1E94, 0);
}

static void state(void)
{
    static const float I[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    uint32_t k;

    for (k = 0; k < 16; k++)
        mf(0x0680 + 4 * k, I[k]);
    m(0x1720, POS_AT);  m(0x1760, 2 | (3 << 4) | (12 << 8));
    m(0x172C, DIFF_AT); m(0x176C, 0 | (4 << 4) | (4 << 8));
    for (k = 0; k < 4; k++) {
        m(0x1744 + 4 * k, TC_AT + 0x100 * k);
        m(0x1784 + 4 * k, 2 | (4 << 4) | (16 << 8));
    }
    m(0x1E60, 0);
    m(0x028C, 0x20u << 8);                         /* final alpha: 1 */
    mf(0x181C, -0.5f); mf(0x1820, 0.3f); mf(0x1824, 0.8f);   /* SET_EYE_VECTOR */
    program();
}

/* Every scene in turn; `check`: against the pictures the first run kept. */
static void run(int check)
{
    uint32_t vp, chain, map, p, n = 0, off = 0, plain = 0;
    int kind;

    for (vp = 0; vp < 2; vp++)
        for (chain = 0; chain < CHAINS; chain++)
            for (map = 0; map < MAPS; map++)
                for (kind = 0; kind < KINDS; kind++) {
                    uint32_t bad = 0, same = 0, first = 0;
                    if (skipped(chain, map, kind))
                        continue;
                    memset(s_mem + COLOR_AT, 0x77, 4u * W * H);
                    memset(s_mem + DRAWN_AT, 0, 4u * W * H);
                    scene(vp, chain, map, kind);
                    m(0x0130, 0);                  /* FLIP_STALL: into guest memory */
                    for (p = 0; p < W * H; p++) {
                        uint32_t v, c, far = 0;
                        memcpy(&v, s_mem + COLOR_AT + 4u * p, 4);
                        if (!check) {
                            s_shot[n][p] = v;
                            same += v == s_shot[n][0];
                            continue;
                        }
                        for (c = 0; c < 32; c += 8) {
                            int d = (int)((v >> c) & 0xFF) - (int)((s_shot[n][p] >> c) & 0xFF);
                            far |= d > STEPS || d < -STEPS;
                        }
                        if (far && !bad++)
                            first = p;
                    }
                    off += bad;
                    if (bad > FURTHER) {
                        uint32_t v;
                        memcpy(&v, s_mem + COLOR_AT + 4u * first, 4);
                        printf("FAIL vp %u chain %u map %03X kind %d: (%u,%u) is %08X, the "
                               "rasteriser's %08X\n", vp, chain, k_maps[map], kind, first % W,
                               first / W, v, s_shot[n][first]);
                        s_fail++;
                    }
                    if (!check && chain < FULL && map < 4 && same == W * H) {
                        printf("FAIL vp %u chain %u map %03X kind %d: all %08X\n", vp, chain,
                               k_maps[map], kind, s_shot[n][0]);
                        s_fail++;
                    }
                    plain += !check && same == W * H;
                    n++;
                }
    if (check)
        printf("%u pictures compared, %u pixels off\n", n, off);
    else
        printf("%u pictures drawn, %u of one colour\n", n, plain);
}

int main(void)
{
    _putenv("RECOMP_RASTER_THREADS=1");
    _putenv("RECOMP_GPU_BACKEND=d3d11");
    textures();
    state();
    run(0);
    if (!gpu_d3d11_backend_start()) {
        printf("FAIL: the back end did not start\n");
        return 1;
    }
    run(1);
    if (!s_fail)
        printf("d3d11 dot stages: ok\n");
    return s_fail ? 1 : 0;
}
