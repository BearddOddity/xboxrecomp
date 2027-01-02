/* W-buffers (Z_PERSPECTIVE_ENABLE of SET_CONTROL0): the depth is the clip w, in
 * perspective over the triangle, and not the window z. Every scene says what each
 * column of the picture has to show; the software rasteriser draws it first and
 * then the D3D11 back end, on D3D's software device.
 *
 * The vertices' window z is the same everywhere, or out of range, so a renderer
 * that still goes by z fails every scene. */
#if defined(_WIN32) && !defined(TEST_BACK_END)
#define TEST_BACK_END               /* tests/gpu_vulkan: these pictures on Vulkan */
#endif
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
#define ZETA_AT   0x20000u
#define POS_AT    0x40000u
#define DIFF_AT   0x42000u
#define MEM_BYTES 0x50000u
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

/* oPos and oD0 as the inputs have them. */
static void program(void)
{
    const Src none = { 0, 0 };
    uint32_t p[4], j;
    int i;

    m(0x1E9C, 0);                                  /* _PROGRAM_LOAD: slot 0 */
    for (i = 0; i < 2; i++) {
        ins(p, MAC_MOV, (Src){ MUX_INPUT, 0 }, none, none, 3 * i, 0, 1, 3 * i, i == 1);
        for (j = 0; j < 4; j++)
            m(0x0B00 + 4u * j, p[j]);
    }
    m(0x1EA0, 0);                                  /* _PROGRAM_START */
}

static int s_vp;                                   /* through a vertex program */
static float s_z;

#define RED   0xFFFF0000u
#define GREEN 0xFF00FF00u
#define GREY  0xFF202020u

/* A wall over the whole picture, w0 away at its left edge and w1 at its right. */
static void wall(float w0, float w1, uint32_t colour)
{
    static const float c[6][2] = { {0, 0}, {W, 0}, {W, H}, {0, 0}, {W, H}, {0, H} };
    uint32_t i;

    for (i = 0; i < 6; i++) {
        float w = c[i][0] != 0 ? w1 : w0;
        float by = s_vp ? 1.0f : w;                /* the matrix is divided by w, oPos is not */
        float p[4] = { c[i][0] * by, c[i][1] * by, s_z * by, w };
        memcpy(s_mem + POS_AT + 16u * i, p, 16);
        memcpy(s_mem + DIFF_AT + 4u * i, &colour, 4);
    }
    m(0x17FC, 5); m(0x1810, 5u << 24); m(0x17FC, 0);
}

/* The wall the scenes share. At the middle of column x its w is
 * 1 / (1/1000 - 7/8000 * (x + 0.5) / 16): 1695 in column 7, 1868 in 8, 2082 in 9. */
static void slanted(uint32_t colour) { wall(1000, 8000, colour); }

static void offset(float scale, float bias)
{
    mf(0x0384, scale); mf(0x0388, bias);
    m(0x0338, scale != 0 || bias != 0);
}

static uint32_t s_z16;

static void clear(uint32_t depth)
{
    m(0x1D8C, s_z16 ? depth : depth << 8);         /* ZSTENCIL_CLEAR_VALUE */
    m(0x1D90, GREY);
    m(0x1D94, 0xF3);
}

/* ---- the scenes ---------------------------------------------------------- */

/* The second wall is nearer from where the first is more than 2000 away. */
static void crossing(void)
{
    clear(0xFFFF); slanted(RED); wall(2000, 2000, GREEN);
}

static void cleared(void) { clear(3000); slanted(RED); }

/* A window z in front of the near plane and one past the far plane: not looked at. */
static void z_low(void)  { s_z = -100.0f; crossing(); }
static void z_high(void) { s_z = 3.0e7f; crossing(); }

static void clipped(void)
{
    mf(0x0394, 1500); mf(0x0398, 4500);            /* SET_CLIP_MIN, _MAX */
    clear(0xFFFF); slanted(RED);
}

static void nearer(void)  { clear(0xFFFF); slanted(RED); offset(0, -8); slanted(GREEN); }
static void further(void) { clear(0xFFFF); slanted(RED); offset(0, 8); slanted(GREEN); }

/* A triangle has one slope, that of w where it starts: w * w * 7 / 128000 at x = 1,
 * 61. Three of them move column 8 past the second wall, and six column 7. */
static void slope(void)  { clear(0xFFFF); offset(3, 0); slanted(RED); offset(0, 0); wall(2000, 2000, GREEN); }
static void slope6(void) { clear(0xFFFF); offset(6, 0); slanted(RED); offset(0, 0); wall(2000, 2000, GREEN); }

/* w is 2000.75: rounded down, before and after an offset, it is not behind 2000. */
static void whole(void)
{
    clear(0xFFFF); wall(2000, 2000, RED);
    m(0x0354, 0x203); wall(2000.75f, 2000.75f, GREEN); m(0x0354, 0x201);   /* LEQUAL */
}
static void whole_off(void)
{
    clear(0xFFFF); wall(2000, 2000, RED);
    m(0x0354, 0x203); offset(0, 0.5f); wall(2000.25f, 2000.25f, GREEN); m(0x0354, 0x201);
}

/* What is drawn without depth writes leaves none behind. */
static void unwritten(void)
{
    clear(0xFFFF);
    m(0x035C, 0); wall(500, 500, GREEN); m(0x035C, 1);
    slanted(RED); wall(2000, 2000, GREEN);
}

static const struct { const char *name; void (*draw)(void); const char *want; } k_scenes[] = {
    { "crossing",         crossing,  "RRRRRRRRRGGGGGGG" },
    { "clear value",      cleared,   "RRRRRRRRRRRR...." },
    { "z below the range", z_low,    "RRRRRRRRRGGGGGGG" },
    { "z above the range", z_high,   "RRRRRRRRRGGGGGGG" },
    { "clip",             clipped,   "......RRRRRRRR.." },
    { "offset nearer",    nearer,    "GGGGGGGGGGGGGGGG" },
    { "offset further",   further,   "RRRRRRRRRRRRRRRR" },
    { "offset by slope",  slope,     "RRRRRRRRGGGGGGGG" },
    { "offset by slopes", slope6,    "RRRRRRRGGGGGGGGG" },
    { "whole steps",      whole,     "GGGGGGGGGGGGGGGG" },
    { "whole steps, offset", whole_off, "GGGGGGGGGGGGGGGG" },
    { "no depth writes",  unwritten, "RRRRRRRRRGGGGGGG" },
};
#define SCENES (sizeof k_scenes / sizeof k_scenes[0])

static void state(void)
{
    static const float I[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    uint32_t x;

    m(0x0200, (uint32_t)W << 16); m(0x0204, (uint32_t)H << 16);
    m(0x1D98, (W - 1) << 16); m(0x1D9C, (H - 1) << 16);
    m(0x0210, COLOR_AT); m(0x0214, ZETA_AT);
    for (x = 0; x < 16; x++)
        mf(0x0680 + 4 * x, I[x]);                  /* composite: positions are pixels */
    m(0x1720, POS_AT);  m(0x1760, 2 | (4 << 4) | (16 << 8));       /* attr 0: float4 */
    m(0x172C, DIFF_AT); m(0x176C, 0 | (4 << 4) | (4 << 8));        /* attr 3: D3DCOLOR */
    m(0x1E60, 0); m(0x1E70, 0);                    /* no combiner or texture stages */
    m(0x0288, 4u); m(0x028C, 0x20u << 8);          /* final: diffuse, alpha 1 */
    m(0x0358, 0x01010101u);                        /* SET_COLOR_MASK: all */
    m(0x030C, 1); m(0x0354, 0x201); m(0x035C, 1);  /* depth test LESS, writes on */
    m(0x0290, 1u << 16);                           /* SET_CONTROL0: Z_PERSPECTIVE_ENABLE */
    program();
}

static void run(const char *who)
{
    uint32_t n, p;

    for (n = 0; n < 4 * SCENES; n++) {
        const char *want = k_scenes[n % SCENES].want;
        uint32_t bad = 0;

        s_z16 = (n / SCENES) & 1;
        s_vp = n >= 2 * SCENES;
        m(0x0208, s_z16 ? 0x0018 : 0x0028);        /* SURFACE_FORMAT */
        m(0x020C, (W * (s_z16 ? 2u : 4u)) << 16 | W * 4u);
        m(0x1E94, s_vp ? 2 : 0);                   /* TRANSFORM_EXECUTION_MODE */
        mf(0x0394, 0); mf(0x0398, s_z16 ? 65535.0f : 16777215.0f);
        offset(0, 0);
        s_z = 0;
        k_scenes[n % SCENES].draw();
        m(0x0130, 0);                              /* FLIP_STALL: into guest memory */
        for (p = 0; p < W * H; p++) {
            char c = want[p % W];
            uint32_t v, w = c == 'R' ? RED : c == 'G' ? GREEN : GREY;
            memcpy(&v, s_mem + COLOR_AT + 4u * p, 4);
            if (v != w && !bad++)
                printf("FAIL %s, %s, %s%s: (%u,%u) is %08X, want %08X\n", who, k_scenes[n % SCENES].name,
                       s_z16 ? "Z16" : "Z24S8", s_vp ? ", vertex program" : "", p % W, p / W, v, w);
        }
        s_fail += bad != 0;
    }
    printf("%s: %u pictures\n", who, n);
}

int main(void)
{
#ifdef TEST_BACK_END
    _putenv("RECOMP_RASTER_THREADS=1");
    _putenv("RECOMP_WBUFFER=1");
    _putenv("RECOMP_GPU_BACKEND=d3d11");
#else
    setenv("RECOMP_RASTER_THREADS", "1", 1);
    setenv("RECOMP_WBUFFER", "1", 1);
#endif
    state();
    run("rasteriser");
#ifdef TEST_BACK_END
    if (!gpu_d3d11_backend_start()) {
        printf("FAIL: the back end did not start\n");
        return 1;
    }
    run("d3d11");
#endif
    if (!s_fail)
        printf("d3d11 w-buffer: ok\n");
    return s_fail ? 1 : 0;
}
