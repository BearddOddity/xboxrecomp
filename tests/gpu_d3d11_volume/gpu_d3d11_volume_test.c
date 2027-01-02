/* Volume textures (texture dimensionality 3): the scenes say which texel each
 * pixel has to show, from the title's own registers; the software rasteriser
 * draws them first and then the D3D11 back end, on D3D's software device. Where
 * texels are blended or packed, the back end's picture is held against the
 * rasteriser's.
 *
 * The rasteriser reads mip level 0 only, so the levels are checked on the back
 * end alone. */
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
#define TEX_AT    0x30000u                         /* 8 x 8 x 4, every texel its own */
#define LONG_AT   0x31000u                         /* 16 x 4 x 2 */
#define MIPS_AT   0x32000u                         /* 8 x 8 x 4 and its levels, a colour each */
#define DXT_AT    0x33000u
#define RED_AT    0x34000u
#define POS_AT    0x40000u
#define DIFF_AT   0x42000u
#define TC_AT     0x44000u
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

static int s_fail, s_gpu;

/* ---- textures ------------------------------------------------------------- */

/* A swizzled volume: the bits of x, y and z in turn from the lowest, each as
 * long as it has any. */
static uint32_t swizzle(uint32_t x, uint32_t y, uint32_t z, uint32_t lw, uint32_t lh, uint32_t ld)
{
    uint32_t i, at = 0, n = 0;

    for (i = 0; i < 12; i++) {
        if (i < lw) at |= ((x >> i) & 1u) << n++;
        if (i < lh) at |= ((y >> i) & 1u) << n++;
        if (i < ld) at |= ((z >> i) & 1u) << n++;
    }
    return at;
}

static uint32_t texel(int x, int y, int z)
{
    return 0xFF000000u | (uint32_t)(x * 15 + 10) << 16 | (uint32_t)(y * 30 + 10) << 8 | (uint32_t)(z * 60 + 20);
}

static const uint32_t k_level[4] = { 0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFFF00u };

static void textures(void)
{
    /* 8x8x4, 4x4x2, 2x2x1, 1x1x1 */
    static const uint32_t size[4] = { 256, 32, 4, 1 };
    uint32_t x, y, z, i, c, at = MIPS_AT;

    for (z = 0; z < 4; z++)
        for (y = 0; y < 8; y++)
            for (x = 0; x < 8; x++) {
                c = texel((int)x, (int)y, (int)z);
                memcpy(s_mem + TEX_AT + 4 * swizzle(x, y, z, 3, 3, 2), &c, 4);
            }
    for (z = 0; z < 2; z++)
        for (y = 0; y < 4; y++)
            for (x = 0; x < 16; x++) {
                c = texel((int)x, (int)y, (int)z);
                memcpy(s_mem + LONG_AT + 4 * swizzle(x, y, z, 4, 2, 1), &c, 4);
            }
    for (i = 0; i < 4; i++)
        for (x = 0; x < size[i]; x++, at += 4)
            memcpy(s_mem + at, &k_level[i], 4);
    for (i = 0; i < 16; i++) {                     /* DXT1: 16 blocks, two colours each */
        uint32_t b[2] = { (i * 0x1111u) | 0xF800u | (0x07E0u ^ (i << 6)) << 16, 0x50505050u ^ (i * 0x01040411u) };
        memcpy(s_mem + DXT_AT + 8 * i, b, 8);
    }
}

#define NEAREST (1u << 24 | 1u << 16)
#define LINEAR  (2u << 24 | 2u << 16)
enum { WRAP = 1, MIRROR, CLAMP, BORDER };
#ifndef ANY_BORDER
#define ANY_BORDER 1                /* a border takes any colour */
#endif
#define BORDER_COLOUR (ANY_BORDER ? 0xFF8020FFu : 0xFFFFFFFFu)

static uint32_t s_st;                              /* the stage the scenes use */

static void volume(uint32_t at, uint32_t fmt, uint32_t lw, uint32_t lh, uint32_t ld, uint32_t levels,
                   uint32_t au, uint32_t av, uint32_t aw, uint32_t filter)
{
    uint32_t r = 0x1B00 + 0x40 * s_st;

    m(r, at);
    /* DMA A, the border's colour, three dimensions */
    m(r + 4, 1u | 8u | 3u << 4 | fmt << 8 | levels << 16 | lw << 20 | lh << 24 | ld << 28);
    m(r + 8, au | av << 8 | aw << 16);
    m(r + 0xC, 1u << 30 | 0xFFFu << 6);
    m(r + 0x10, 0);
    m(r + 0x14, filter);
    m(r + 0x24, BORDER_COLOUR);
    m(0x1E70, 2u << (5 * s_st));                   /* 3D_PROJECTIVE */
    m(0x0288, 8u + s_st);                          /* final: D = the stage's colour */
}

/* The picture's corners at these places of the texture: u to the right from u0 to
 * u1, v down, and p from p0 to p1 to the right; all times q. */
static void draw(float u0, float u1, float v0, float v1, float p0, float p1, float q)
{
    static const float c[6][2] = { {0, 0}, {1, 0}, {1, 1}, {0, 0}, {1, 1}, {0, 1} };
    uint32_t i;

    for (i = 0; i < 6; i++) {
        float p[3] = { c[i][0] * W, c[i][1] * H, 0 };
        float t[4] = { (u0 + (u1 - u0) * c[i][0]) * q, (v0 + (v1 - v0) * c[i][1]) * q,
                       (p0 + (p1 - p0) * c[i][0]) * q, q };
        memcpy(s_mem + POS_AT + 12 * i, p, 12);
        memcpy(s_mem + TC_AT + 16 * i, t, 16);
    }
    m(0x1D90, 0xFF202020u); m(0x1D94, 0xF0);
    m(0x17FC, 5); m(0x1810, 5u << 24); m(0x17FC, 0);
    m(0x0130, 0);                                  /* FLIP_STALL: into guest memory */
}

static uint32_t pixel(int x, int y)
{
    uint32_t v;
    memcpy(&v, s_mem + COLOR_AT + 4 * (W * y + x), 4);
    return v;
}

/* Where a coordinate lands in n texels; -1: in the border. */
static int landed(float at, int n, int mode)
{
    int i = (int)(at * (float)n + 1024.0f) - 1024; /* floor */

    if (mode == WRAP)
        return i & (n - 1);
    if (mode == MIRROR) {
        i &= 2 * n - 1;
        return i < n ? i : 2 * n - 1 - i;
    }
    if (mode == BORDER)
        return i < 0 || i >= n ? -1 : i;
    return i < 0 ? 0 : i >= n ? n - 1 : i;
}

/* draw(), and every pixel against the texel it has to show. */
static void texels(const char *what, int i, int tw, int th, int td, int au, int av, int aw,
                   float u0, float u1, float v0, float v1, float p0, float p1, float q)
{
    int x, y, bad = 0;

    draw(u0, u1, v0, v1, p0, p1, q);
    for (y = 0; y < H; y++)
        for (x = 0; x < W; x++) {
            float fx = ((float)x + 0.5f) / W, fy = ((float)y + 0.5f) / H;
            int tx = landed(u0 + (u1 - u0) * fx, tw, au), ty = landed(v0 + (v1 - v0) * fy, th, av);
            int tz = landed(p0 + (p1 - p0) * fx, td, aw);
            uint32_t want = tx < 0 || ty < 0 || tz < 0 ? BORDER_COLOUR : texel(tx, ty, tz);
            if (pixel(x, y) != want && !bad++)
                printf("FAIL %s, %s %d, stage %u: (%d,%d) is %08X, want %08X\n", s_gpu ? "d3d11" : "rasteriser",
                       what, i, s_st, x, y, pixel(x, y), want);
        }
    s_fail += bad != 0;
}

/* The back end's picture against the rasteriser's, `by` apart at most. */
static void compared(const char *what, int i, int by)
{
    static uint32_t kept[32][W * H];
    uint32_t *k = kept[i], n, c;
    int bad = 0;

    for (n = 0; n < W * H; n++) {
        uint32_t v = pixel((int)(n % W), (int)(n / W));
        if (!s_gpu) {
            k[n] = v;
            bad += v != k[0];
            continue;
        }
        for (c = 0; c < 32; c += 8)
            if (abs((int)((v >> c) & 255) - (int)((k[n] >> c) & 255)) > by && !bad++)
                printf("FAIL %s %d, stage %u: (%u,%u) is %08X, the rasteriser's %08X\n", what, i, s_st,
                       n % W, n / W, v, k[n]);
    }
    if (!s_gpu && !bad)
        printf("FAIL %s %d: the rasteriser's picture is all %08X\n", what, i, k[0]);
    s_fail += s_gpu ? bad != 0 : !bad;
}

/* ---- the scenes ------------------------------------------------------------- */

static void scenes(void)
{
    int i;

    for (i = 0; i < 4; i++) {                      /* each slice, face on */
        volume(TEX_AT, 0x06, 3, 3, 2, 1, WRAP, WRAP, WRAP, NEAREST);
        texels("slice", i, 8, 8, 4, WRAP, WRAP, WRAP, 0, 1, 0, 1, (i + 0.5f) / 4, (i + 0.5f) / 4, 1);
    }
    for (i = WRAP; i <= BORDER; i++) {             /* through the slices and out at both ends */
        volume(TEX_AT, 0x06, 3, 3, 2, 1, WRAP, CLAMP, (uint32_t)i, NEAREST);
        texels("third axis", i, 8, 8, 4, WRAP, CLAMP, i, 0, 1, -0.5f, 1.5f, -1, 2, 1);
        texels("third axis, q 4,", i, 8, 8, 4, WRAP, CLAMP, i, 0, 1, -0.5f, 1.5f, -1, 2, 4);
    }
    volume(LONG_AT, 0x06, 4, 2, 1, 1, MIRROR, WRAP, CLAMP, NEAREST);
    /* A quarter of a texel along: no pixel lies between two texels, where a card
     * may take either. */
    texels("sides of three lengths", 0, 16, 4, 2, MIRROR, WRAP, CLAMP, 0.015625f, 2.015625f, 0, 2, 0, 1, 1);

    for (i = WRAP; i <= BORDER; i++) {
        volume(TEX_AT, 0x06, 3, 3, 2, 1, (uint32_t)i, WRAP, (uint32_t)i, LINEAR);
        draw(-0.5f, 1.5f, 0.1f, 1.1f, -0.25f, 1.25f, 1);
        compared("blended", 4 * (int)(s_st != 0) + i - WRAP, 3);
    }
    volume(DXT_AT, 0x0C, 3, 3, 2, 1, WRAP, WRAP, WRAP, NEAREST);
    draw(0, 1, 0, 1, 0, 1, 1);
    compared("DXT1", 8 + (int)(s_st != 0), 2);
}

/* DOT_STR_3D: the three coordinates are dot products of stages 1 to 3 with the
 * colour of stage 0, here red, so that they are each stage's s. */
static void dotted(void)
{
    static const float c[6][2] = { {0, 0}, {1, 0}, {1, 1}, {0, 0}, {1, 1}, {0, 1} };
    uint32_t i, st = s_st;
    int x, y, bad = 0;

    s_st = 3;
    volume(TEX_AT, 0x06, 3, 3, 2, 1, WRAP, WRAP, WRAP, NEAREST);
    for (i = 0; i < 16; i++)
        memcpy(s_mem + RED_AT + 4 * i, &k_level[0], 4);
    m(0x1B00, RED_AT); m(0x1B04, 1u | 2u << 4 | 0x12u << 8 | 1u << 16); m(0x1B08, 0x0303);
    m(0x1B0C, 1u << 30); m(0x1B10, 16u << 16); m(0x1B14, NEAREST); m(0x1B1C, 4u << 16 | 4u);
    m(0x1E74, 0); m(0x1E78, 0);                    /* colours as 0 to 1, all of stage 0 */
    m(0x1E70, 1u | 0x11u << 5 | 0x11u << 10 | 0x0Du << 15);
    for (i = 0; i < 6; i++) {
        float p[3] = { c[i][0] * W, c[i][1] * H, 0 };
        float t[4][4] = { { 0, 0, 0, 1 }, { c[i][0], 0, 0, 1 }, { c[i][1], 0, 0, 1 }, { c[i][0], 0, 0, 1 } };
        memcpy(s_mem + POS_AT + 12 * i, p, 12);
        memcpy(s_mem + TC_AT + 64 * i, t, 64);
    }
    for (i = 0; i < 4; i++) {
        m(0x1744 + 4 * i, TC_AT + 16 * i);
        m(0x1784 + 4 * i, 2 | (4 << 4) | (64 << 8));
    }
    m(0x1D90, 0xFF202020u); m(0x1D94, 0xF0);
    m(0x17FC, 5); m(0x1810, 5u << 24); m(0x17FC, 0);
    m(0x0130, 0);
    for (y = 0; y < H; y++)
        for (x = 0; x < W; x++)
            if (pixel(x, y) != texel(x / 2, y / 2, x / 4) && !bad++)
                printf("FAIL %s, DOT_STR_3D: (%d,%d) is %08X, want %08X\n", s_gpu ? "d3d11" : "rasteriser",
                       x, y, pixel(x, y), texel(x / 2, y / 2, x / 4));
    s_fail += bad != 0;
    for (i = 0; i < 4; i++) {
        m(0x1744 + 4 * i, TC_AT);
        m(0x1784 + 4 * i, 2 | (4 << 4) | (16 << 8));
    }
    s_st = st;
}

/* 8 texels over 16 pixels shown `times` over. */
static void levels(void)
{
    static const struct { float times; uint32_t want; } k[] = { { 2, 0 }, { 4, 1 }, { 8, 2 } };
    int i;

    for (i = 0; i < 3; i++) {
        volume(MIPS_AT, 0x06, 3, 3, 2, 4, WRAP, WRAP, WRAP, 1u << 24 | 3u << 16);
        draw(0, k[i].times, 0, k[i].times, 0.3f, 0.3f, 1);
        if (pixel(9, 9) != k_level[k[i].want]) {
            printf("FAIL level %d, stage %u: %08X, want %08X\n", i, s_st, pixel(9, 9), k_level[k[i].want]);
            s_fail++;
        }
    }
}

static void run(const char *who)
{
    for (s_st = 0; s_st < 4; s_st += 3) {
        scenes();
        if (s_gpu)
            levels();
    }
    dotted();
    printf("%s: drawn\n", who);
    s_gpu = 1;
}

static void state(void)
{
    static const float I[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    uint32_t i;

    textures();
    m(0x0200, (uint32_t)W << 16); m(0x0204, (uint32_t)H << 16);
    m(0x1D98, (W - 1) << 16); m(0x1D9C, (H - 1) << 16);
    m(0x0208, 0x0028); m(0x020C, (W * 4u) << 16 | W * 4u); m(0x0210, COLOR_AT); m(0x0214, ZETA_AT);
    for (i = 0; i < 16; i++)
        mf(0x0680 + 4 * i, I[i]);                  /* composite: positions are pixels */
    m(0x1E94, 0);
    m(0x1720, POS_AT);  m(0x1760, 2 | (3 << 4) | (12 << 8));       /* attr 0: float3 */
    m(0x172C, DIFF_AT); m(0x176C, 0 | (4 << 4) | (4 << 8));        /* attr 3: D3DCOLOR */
    for (i = 0; i < 4; i++) {
        m(0x1744 + 4 * i, TC_AT);                  /* attr 9-12: float4 */
        m(0x1784 + 4 * i, 2 | (4 << 4) | (16 << 8));
    }
    m(0x1E60, 0); m(0x028C, 0x20u << 8);           /* no combiner stages; alpha 1 */
    m(0x0358, 0x01010101u);
}

int main(void)
{
#ifdef TEST_BACK_END
    _putenv("RECOMP_RASTER_THREADS=1");
    _putenv("RECOMP_VOLUME_TEXTURES=1");
    _putenv("RECOMP_GPU_BACKEND=d3d11");
#else
    setenv("RECOMP_RASTER_THREADS", "1", 1);
    setenv("RECOMP_VOLUME_TEXTURES", "1", 1);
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
        printf("d3d11 volume textures: ok\n");
    return s_fail ? 1 : 0;
}
