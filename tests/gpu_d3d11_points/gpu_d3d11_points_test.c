/* Points and point sprites on the D3D11 back end: every scene is drawn by the
 * software rasteriser and then by the back end, on D3D's software device, and the
 * two pictures have to match.
 *
 * tests/nv2a_points checks what the rasteriser itself makes of a point. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nv2a_backend.h"
#include "gpu_d3d11.h"

#define W 64
#define H 64
#define COLOR_AT  0x10000u
#define ZETA_AT   0x20000u
#define TEX_AT    0x30000u
#define POS_AT    0x31000u
#define DIFF_AT   0x32000u
#define SIZE_AT   0x33000u
#define TC_AT     0x34000u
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

static int s_fail;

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

/* oPos, oD0, oPts and the first and last texture coordinate, from the inputs. */
static void program(void)
{
    static const int k[5] = { 0, 3, 6, 9, 12 };
    const Src none = { 0, 0 };
    uint32_t p[4];
    int i, j;

    m(0x1E9C, 0);                                  /* _PROGRAM_LOAD: slot 0 */
    for (i = 0; i < 5; i++) {
        ins(p, MAC_MOV, (Src){ MUX_INPUT, 0 }, none, none, k[i], 0, 1, k[i], i == 4);
        for (j = 0; j < 4; j++)
            m(0x0B00 + 4u * (uint32_t)j, p[j]);
    }
    m(0x1EA0, 0);                                  /* _PROGRAM_START */
}

/* 8x8 texels, each its own colour; some of them see-through. */
static void texture(void)
{
    uint32_t x, y, i;

    for (y = 0; y < 8; y++)
        for (x = 0; x < 8; x++) {
            uint32_t at = 0, c = ((x + y) & 3 ? 0xFF000000u : 0u) | (x + 1) << 20 | (y + 1) << 12 | 0x40u;
            for (i = 0; i < 3; i++)
                at |= ((x >> i) & 1u) << (2 * i) | ((y >> i) & 1u) << (2 * i + 1);
            memcpy(s_mem + TEX_AT + 4 * at, &c, 4);
        }
    m(0x1BC0, TEX_AT);
    m(0x1BC4, 0x600u | 3u << 20 | 3u << 24 | 1u << 16 | 2u << 4);
    m(0x1BC8, 3u | 3u << 8);
    m(0x1BD4, 1u << 24 | 1u << 16);                /* nearest */
    m(0x1BCC, 1u << 30);
}

/* ---- the scenes ------------------------------------------------------------ */

enum { PROGRAM = 1, SPRITE = 2, PARAMS = 4, ADD = 8, DEPTH = 16, CULL = 32, ALPHA_TEST = 64 };

/* A sprite's size is an odd number of eighths and no point is on the middle of a
 * pixel: no pixel is then exactly between two texels, where either is right. */
static const struct { uint32_t flags, size; } k_scenes[] = {
    { 0, 0 }, { 0, 8 }, { 0, 20 }, { 0, 64 }, { 0, 96 }, { PROGRAM, 40 }, { PROGRAM, 100 },
    { PROGRAM | PARAMS, 8 }, { PROGRAM | PARAMS | SPRITE, 8 }, { SPRITE, 65 }, { SPRITE, 101 },
    { SPRITE, 127 }, { PROGRAM | SPRITE, 129 }, { PROGRAM | SPRITE, 93 }, { ADD, 128 },
    { PROGRAM | ADD | SPRITE, 121 }, { DEPTH, 128 }, { PROGRAM | DEPTH, 120 }, { CULL, 80 },
    { PROGRAM | CULL | SPRITE, 81 }, { SPRITE | ALPHA_TEST, 127 }, { PARAMS, 8 }, { PARAMS | SPRITE, 8 } };
#define SCENES (sizeof k_scenes / sizeof k_scenes[0])
#define POINTS 12

static uint32_t s_shot[SCENES][W * H];

static void scene(uint32_t f, uint32_t size)
{
    static const float at[POINTS][3] = {
        { 10, 10, 9 }, { 26.5625f, 10.4375f, 8 }, { 44.25f, 11.75f, 7 }, { 58.0625f, 9.9375f, 6 },
        { 12, 30, 5 }, { 18, 34, 4 }, { 24, 38, 3 }, { 60, 40, 2 }, { 1, 61, 9 }, { 20.5625f, 55, 1 },
        { 30.3f, 50.7f, 8 }, { 63.4375f, 63.5625f, 5 } };
    uint32_t i;

    for (i = 0; i < POINTS; i++) {
        float p[4] = { at[i][0], at[i][1], at[i][2] * 1000, 1 }, pts = 1.5f * (float)i + 0.125f, t[4] = { 0.3f, 0.6f, 0, 1 };
        uint32_t c = 0xFF000000u | (20 * i + 30) << 16 | (250 - 20 * i) << 8 | (40 + 9 * i);
        memcpy(s_mem + POS_AT + 16 * i, p, 16);
        memcpy(s_mem + DIFF_AT + 4 * i, &c, 4);
        memcpy(s_mem + SIZE_AT + 4 * i, &pts, 4);
        memcpy(s_mem + TC_AT + 16 * i, t, 16);
    }
    m(0x1D8C, 0xFFFFFF00u);
    m(0x1D90, 0xFF102030u);
    m(0x1D94, 0xF3);                               /* CLEAR_SURFACE */
    m(0x1E94, f & PROGRAM ? 2 : 0);
    m(0x031C, f & SPRITE ? 1 : 0);
    m(0x0318, f & PARAMS ? 1 : 0);
    m(0x043C, size);
    mf(0x0A30, 0); mf(0x0A34, f & SPRITE ? 0 : 0.0001f); mf(0x0A38, 0);
    mf(0x0A3C, 12); mf(0x0A48, 0); mf(0x0A4C, 1.875f);
    m(0x1E70, f & SPRITE ? 1u << 15 : 0);
    m(0x0288, f & SPRITE ? 0x0Bu : 0x04u);         /* final: D = the fourth texture, or the colour */
    m(0x028C, f & SPRITE ? 0x1Bu << 8 : 0x20u << 8);
    m(0x0304, f & ADD ? 1 : 0); m(0x0344, 1); m(0x0348, 1); m(0x0350, 0x8006);
    m(0x030C, f & DEPTH ? 1 : 0); m(0x035C, f & DEPTH ? 1 : 0); m(0x0354, 0x201);
    m(0x0308, f & CULL ? 1 : 0); m(0x039C, 0x408); m(0x03A0, 0x900);
    m(0x0300, f & ALPHA_TEST ? 1 : 0); m(0x033C, 0x204); m(0x0340, 0x80);
    m(0x17FC, 1); m(0x1810, (POINTS - 1) << 24); m(0x17FC, 0);
    m(0x0130, 0);                                  /* FLIP_STALL: into guest memory */
}

static void state(void)
{
    static const float I[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    uint32_t k;

    m(0x0200, (uint32_t)W << 16); m(0x0204, (uint32_t)H << 16);
    m(0x0208, 0x0028); m(0x020C, W * 4u << 16 | W * 4u); m(0x0210, COLOR_AT); m(0x0214, ZETA_AT);
    m(0x0358, 0x01010101u);
    mf(0x0394, 0); mf(0x0398, 16777215.0f);
    for (k = 0; k < 16; k++) {
        mf(0x0480 + 4 * k, I[k]);
        mf(0x0680 + 4 * k, I[k]);
    }
    m(0x1720, POS_AT);  m(0x1760, 2 | (4 << 4) | (16 << 8));
    m(0x172C, DIFF_AT); m(0x176C, 0 | (4 << 4) | (4 << 8));
    m(0x1738, SIZE_AT); m(0x1778, 2 | (1 << 4) | (4 << 8));
    m(0x1744, TC_AT);   m(0x1784, 2 | (4 << 4) | (16 << 8));
    m(0x1750, TC_AT);   m(0x1790, 2 | (4 << 4) | (16 << 8));
    m(0x1E60, 0);
    program();
    texture();
}

/* Every scene in turn; `check`: against the pictures the first run kept. */
static void run(int check)
{
    uint32_t n, p, off = 0;

    for (n = 0; n < SCENES; n++) {
        uint32_t bad = 0, drawn = 0;
        scene(k_scenes[n].flags, k_scenes[n].size);
        for (p = 0; p < W * H; p++) {
            uint32_t v;
            memcpy(&v, s_mem + COLOR_AT + 4u * p, 4);
            v &= 0xFFFFFFu;
            if (!check) {
                s_shot[n][p] = v;
                drawn += v != 0x102030u;
            } else if (v != s_shot[n][p] && !bad++) {
                printf("FAIL scene %u: (%u,%u) is %06X, the rasteriser's %06X\n", n, p % W, p / W,
                       v, s_shot[n][p]);
            }
        }
        if (!check && !drawn) {
            printf("FAIL scene %u: nothing is drawn\n", n);
            s_fail++;
        }
        off += bad;
        s_fail += bad != 0;
    }
    if (check)
        printf("%u pictures compared, %u pixels off\n", (uint32_t)SCENES, off);
}

int main(void)
{
    _putenv("RECOMP_RASTER_THREADS=1");
    _putenv("RECOMP_GPU_BACKEND=d3d11");
    _putenv("RECOMP_STRIP_ALT_WINDING=1");         /* the back end culls only then */
    state();
    run(0);
    if (!gpu_d3d11_backend_start()) {
        printf("FAIL: the back end did not start\n");
        return 1;
    }
    run(1);
    if (!s_fail)
        printf("d3d11 points: ok\n");
    return s_fail ? 1 : 0;
}
