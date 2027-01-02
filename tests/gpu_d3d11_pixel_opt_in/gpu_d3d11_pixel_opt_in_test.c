/* What a title can do to single pixels and the executor obeys only under a switch
 * each: every scene is drawn by the software rasteriser and then by the D3D11 back
 * end, on D3D's software device, and the two have to agree. The rasteriser's own
 * tests (nv2a_window_clip, _logic_op, _texel_kill, _depth_replace) hold it
 * against pictures of a console.
 *
 *   - window clip: eight rectangles to draw in or outside of;
 *   - logic ops, on 32-bit and 16-bit surfaces;
 *   - alpha kill and colour keys: the colour, and that no depth is left behind;
 *   - depth replacement, with both depth formats. */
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

#define W 32
#define H 32
#define COLOR_AT  0x10000u
#define ZETA_AT   0x20000u
#define TEX_AT    0x30000u
#define LINEAR_AT 0x31000u
#define RED_AT    0x32000u
#define POS_AT    0x38000u
#define DIFF_AT   0x39000u
#define TC_AT     0x3A000u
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

/* ---- pictures, kept from the rasteriser ---------- */

#define MAX_SHOTS 300
static uint32_t s_shot[MAX_SHOTS][W * H], s_shots;
static int s_check;
static uint32_t s_words = W * H;                   /* of a picture: half with 16 bits a pixel */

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
    for (p = 0; p < s_words; p++) {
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
    if (!s_check && plain == s_words) {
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

/* oPos, oD0 and the first three texture coordinates as the inputs have them. */
static void program(void)
{
    static const int k[5] = { 0, 3, 9, 10, 11 };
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

/* A rectangle. The coordinates of stages 0 and 1 run from lo to hi across and
 * down; those of stage 2 are (z2, 0, 0) and stage 1's s is z1 when `dots` is on,
 * from the left value to the right one. */
static struct { int on; float z1[2], z2[2]; } s_dots;

static void rect(float x0, float y0, float x1, float y1, float z, float lo, float hi, uint32_t argb)
{
    static const float c[6][2] = { {0, 0}, {1, 0}, {1, 1}, {0, 0}, {1, 1}, {0, 1} };
    uint32_t i;

    for (i = 0; i < 6; i++) {
        int r = c[i][0] != 0;
        float p[3] = { r ? x1 : x0, c[i][1] != 0 ? y1 : y0, z };
        float t[3][4] = { { lo + (hi - lo) * c[i][0], lo + (hi - lo) * c[i][1], 0, 1 } };
        memcpy(t[1], t[0], sizeof t[1]);
        t[2][3] = 1;
        if (s_dots.on) {
            t[1][0] = s_dots.z1[r];
            t[1][1] = 0;
            t[2][0] = s_dots.z2[r];
        }
        memcpy(s_mem + POS_AT + 12 * i, p, 12);
        memcpy(s_mem + DIFF_AT + 4 * i, &argb, 4);
        memcpy(s_mem + TC_AT + 48 * i, t, 48);
    }
    m(0x17FC, 5); m(0x1810, 5u << 24); m(0x17FC, 0);
}

static void clear(uint32_t argb) { m(0x1D90, argb); m(0x1D94, 0xF3); }

static void depth(uint32_t test, uint32_t func, uint32_t write)
{
    m(0x030C, test); m(0x0354, func); m(0x035C, write);
}

/* ---- textures ------------------------------------------------------------- */

static uint32_t morton(uint32_t x, uint32_t y)
{
    uint32_t i, at = 0;
    for (i = 0; i < 4; i++)
        at |= ((x >> i) & 1u) << (2 * i) | ((y >> i) & 1u) << (2 * i + 1);
    return at;
}

/* 16x16: every byte its own, but each fourth texel is the key and, next to it,
 * one whose alpha is 0. */
#define KEY 0xFF40C020u

static void textures(void)
{
    uint32_t x, y;

    for (y = 0; y < 16; y++)
        for (x = 0; x < 16; x++) {
            uint32_t c = (x * 13 + y * 5 + 30) << 24 | (x * 16 + y) << 16 | (y * 15 + 3 * x) << 8 | (255 - x * y);
            if ((x + 2 * y) % 4 == 0) c = KEY;
            if ((x + 2 * y) % 4 == 1) c &= 0x00FFFFFFu;
            memcpy(s_mem + TEX_AT + 4 * morton(x, y), &c, 4);
            memcpy(s_mem + LINEAR_AT + 4 * (16 * y + x), &c, 4);
            c = 0xFFFF0000u;
            memcpy(s_mem + RED_AT + 4 * (16 * y + x), &c, 4);
        }
}

#define NEAREST (1u << 24 | 1u << 16)
#define LINEAR  (2u << 24 | 2u << 16)

static void stage(uint32_t st, uint32_t at, uint32_t fmt, int lin, uint32_t wrap, uint32_t filter,
                  uint32_t kill)
{
    uint32_t r = 0x1B00 + 0x40 * st;

    m(r, at);
    m(r + 4, (lin ? fmt << 8 : fmt << 8 | 4u << 20 | 4u << 24) | 1u << 16 | 2u << 4);
    m(r + 8, wrap | wrap << 8);
    m(r + 0xC, 1u << 30 | 0xFFFu << 6 | kill);
    m(r + 0x10, lin ? 64u << 16 : 0);
    m(r + 0x14, filter);
    m(r + 0x1C, 16u << 16 | 16u);
    m(0x0AE0 + 4 * st, KEY);
}

static void textured(uint32_t program, uint32_t reg)
{
    m(0x1E70, program);
    m(0x0288, reg);                                /* final: D = this register, */
    m(0x028C, reg == 4 ? 0x20u << 8 : (0x10u | reg) << 8);     /* its alpha, or 1 */
}

/* ---- the scenes ------------------------------------------------------------- */

static void window(int i, uint32_t type, uint32_t x0, uint32_t x1, uint32_t y0, uint32_t y1)
{
    m(0x02B4, type);
    m(0x02C0 + 4 * (uint32_t)i, x1 << 16 | x0);
    m(0x02E0 + 4 * (uint32_t)i, y1 << 16 | y0);
}

static void windows(void)
{
    uint32_t i, k;

    for (k = 0; k < 4; k++) {
        for (i = 0; i < 8; i++)                    /* the same as the first, or eight of them */
            window((int)i, k & 1, k & 2 ? 3 * i : 5, k & 2 ? 3 * i + 4 : 20, k & 2 ? 4 * i : 9, k & 2 ? 4 * i + 2 : 27);
        clear(0xFF000040u);
        rect(0, 0, W, H, 0, 0, 1, 0xFFFFC000u);
        picture("window clip", (int)k, 0);
    }
    for (i = 0; i < 8; i++)
        window((int)i, 0, 0, 0, 0, 0);
}

static void logic(void)
{
    uint32_t op, bpp;

    for (bpp = 4; bpp >= 2; bpp -= 2) {
        m(0x0208, bpp == 4 ? 0x0028 : 0x0023);     /* A8R8G8B8, R5G6B5; Z24S8 */
        m(0x020C, (W * 4u) << 16 | W * bpp);
        s_words = W * H * bpp / 4;
        for (op = 0x1500; op <= 0x150F; op++) {
            /* One triangle larger than the picture: nothing is drawn twice. */
            clear(0xFF0F3355u);
            stage(0, LINEAR_AT, 0x12, 1, 1, NEAREST, 0);
            textured(1, 8);
            rect(0, 0, 2 * W, 2 * H, 0, 0, 32, ~0u);
            stage(0, TEX_AT, 0x06, 0, 1, NEAREST, 0);
            m(0x0304, 1); m(0x0344, 0x302); m(0x0348, 0x303);  /* blending, which gives way */
            m(0x17BC, 1); m(0x17C0, op);
            {
                static const float c[3][2] = { {0, 0}, {2, 0}, {0, 2} };
                int i;
                for (i = 0; i < 3; i++) {
                    float p[3] = { c[i][0] * W, c[i][1] * H, 0 }, t[4] = { c[i][0] * 2, c[i][1] * 2 + 0.25f, 0, 1 };
                    memcpy(s_mem + POS_AT + 12 * i, p, 12);
                    memcpy(s_mem + TC_AT + 48 * i, t, 16);
                }
                m(0x17FC, 5); m(0x1810, 2u << 24); m(0x17FC, 0);
            }
            m(0x17BC, 0); m(0x0304, 0);
            if (op != 0x1500 && op != 0x150F)      /* CLEAR and SET are one colour */
                picture(bpp == 4 ? "logic op" : "logic op, 16 bits", (int)(op - 0x1500), 0);
        }
    }
    m(0x0208, 0x0028); m(0x020C, (W * 4u) << 16 | W * 4u);
    s_words = W * H;
    textured(0, 4);
}

static void kills(void)
{
    static const struct { uint32_t at, fmt; int lin; } map[] = {
        { TEX_AT, 0x06, 0 }, { TEX_AT, 0x07, 0 }, { LINEAR_AT, 0x12, 1 }, { LINEAR_AT, 0x1E, 1 } };
    uint32_t i, kill, wrap, st;

    for (st = 0; st < 2; st++)                     /* in the stage that is seen, and in another */
        for (i = 0; i < 4; i++)
            for (kill = 1; kill < 8; kill++) {
                float size = map[i].lin ? 16.0f : 1.0f;
                wrap = 1 + (kill + i) % 3;
                if (kill == 4 && (i & 1))
                    continue;                      /* no alpha: nothing to see */
                stage(0, map[i].at, map[i].fmt, map[i].lin, wrap, NEAREST, st ? 0 : kill);
                stage(1, map[i].at, map[i].fmt, map[i].lin, wrap, NEAREST, st ? kill : 0);
                clear(0xFF101010u);
                depth(1, 0x201, 1);
                textured(st ? 1u | 1u << 5 : 1u, 8);
                rect(0, 0, W, H, 1000, -0.25f * size, 1.25f * size, ~0u);
                textured(0, 4);                    /* behind it, where it left no depth */
                rect(0, 0, W / 2, H, 2000, 0, 1, 0xFF0080FFu);
                picture("texel kill", (int)(1000 * st + 10 * i + kill), 0);
            }
    for (kill = 3; kill < 5; kill++) {             /* a pass that draws depths alone */
        stage(0, TEX_AT, 0x06, 0, 1, NEAREST, kill);
        clear(0xFF101010u);
        depth(1, 0x201, 1);
        m(0x0358, 0);
        textured(1, 8);
        rect(0, 0, W, H, 1000, 0, 1, ~0u);
        m(0x0358, 0x01010101u);
        textured(0, 4);
        rect(0, 0, W, H, 2000, 0, 1, 0xFF0080FFu);
        picture("texel kill, depth only", (int)kill, 0);
    }
    for (kill = 1; kill < 8; kill++) {             /* filtered, the key by the nearest texel */
        stage(0, TEX_AT, 0x06, 0, 1, LINEAR, kill);
        clear(0xFF101010u);
        depth(0, 0x207, 0);
        textured(1, 8);
        rect(0, 0, W, H, 0, 0.0078125f, 1.0078125f, ~0u);
        picture("texel kill, filtered", (int)kill, 3);
    }
    textured(0, 4);
    stage(0, TEX_AT, 0x06, 0, 1, NEAREST, 0);
    stage(1, TEX_AT, 0x06, 0, 1, NEAREST, 0);
}

static void replaced(void)
{
    static const struct { float z1[2], z2[2], lo, hi, wall; } k[] = {
        { { 0, 4096 }, { 1, 1 }, 0, 65535, 2048 }, { { 4096, 4096 }, { 1, 4 }, 0, 65535, 1700 },
        { { 60000, 20 }, { 1, 1 }, 0, 65535, 30000 }, { { -4096, 4096 }, { 1, 1 }, 0, 65535, 65000 },
        { { 0, 4096 }, { 1, 1 }, 1000, 3000, 65000 }, { { -500, 100000 }, { 1, 1 }, 0, 0, 65000 },
        { { 0, 8192 }, { 2, 2 }, 0, 65535, 2048 } };
    uint32_t z16;
    int i;

    for (z16 = 0; z16 < 2; z16++) {
        m(0x0208, z16 ? 0x0018 : 0x0028);
        m(0x020C, (W * (z16 ? 2u : 4u)) << 16 | W * 4u);
        m(0x1D8C, z16 ? 0xFFFFu : 0xFFFFFF00u);
        for (i = 0; i < (int)(sizeof k / sizeof k[0]); i++) {
            mf(0x0394, k[i].lo); mf(0x0398, k[i].hi);
            clear(0xFF101010u);
            depth(1, 0x201, 1);
            stage(0, RED_AT, 0x12, 1, 3, NEAREST, 0);
            m(0x1E74, 0); m(0x1E78, 0);            /* colours as 0 to 1; stage 2 works on stage 0 */
            m(0x1E70, 1u | 0x11u << 5 | 0x0Au << 10);
            s_dots.on = 1;
            memcpy(s_dots.z1, k[i].z1, sizeof s_dots.z1);
            memcpy(s_dots.z2, k[i].z2, sizeof s_dots.z2);
            rect(0, 0, W, 24, 77, 0, 0, 0xFFFF0000u);
            s_dots.on = 0;
            m(0x1E70, 0);
            mf(0x0394, 0); mf(0x0398, z16 ? 65535.0f : 16777215.0f);
            rect(0, 8, W, H, k[i].wall, 0, 0, 0xFF00FF00u);
            picture("depth replacement", (int)(100 * z16) + i, 0);
        }
    }
    m(0x0208, 0x0028); m(0x020C, (W * 4u) << 16 | W * 4u); m(0x1D8C, 0xFFFFFF00u);
    depth(0, 0x207, 0);
}

static void run(int check)
{
    int vp;

    s_check = check;
    s_shots = 0;
    for (vp = 0; vp < 2; vp++) {
        m(0x1E94, vp ? 2 : 0);                     /* TRANSFORM_EXECUTION_MODE */
        windows();
        logic();
        kills();
        replaced();
    }
}

static void sw(const char *name)
{
#ifdef TEST_BACK_END
    _putenv_s(name, "1");
#else
    setenv(name, "1", 1);
#endif
}

int main(void)
{
    static const float I[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    uint32_t k;

    sw("RECOMP_RASTER_THREADS");
    sw("RECOMP_WINDOW_CLIP"); sw("RECOMP_LOGIC_OP"); sw("RECOMP_TEXEL_KILL"); sw("RECOMP_DEPTH_REPLACE");
#ifdef TEST_BACK_END
    _putenv_s("RECOMP_GPU_BACKEND", "d3d11");
#endif
    textures();
    m(0x0200, (uint32_t)W << 16); m(0x0204, (uint32_t)H << 16);
    m(0x1D98, (W - 1) << 16); m(0x1D9C, (H - 1) << 16);
    m(0x0208, 0x0028); m(0x020C, (W * 4u) << 16 | W * 4u); m(0x0210, COLOR_AT); m(0x0214, ZETA_AT);
    m(0x1D8C, 0xFFFFFF00u);
    mf(0x0398, 16777215.0f);
    for (k = 0; k < 16; k++)
        mf(0x0680 + 4 * k, I[k]);
    m(0x1720, POS_AT);  m(0x1760, 2 | (3 << 4) | (12 << 8));
    m(0x172C, DIFF_AT); m(0x176C, 0 | (4 << 4) | (4 << 8));
    for (k = 0; k < 3; k++) {
        m(0x1744 + 4 * k, TC_AT + 16 * k);
        m(0x1784 + 4 * k, 2 | (4 << 4) | (48 << 8));
    }
    m(0x1E60, 0); textured(0, 4);
    m(0x0358, 0x01010101u);
    depth(0, 0x207, 0);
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
        printf("d3d11 pixel opt-in parts: ok\n");
    return s_fail ? 1 : 0;
}
