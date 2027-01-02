/* The Vulkan back end against the CPU rasteriser: clears, blending, textures of
 * every kind, and targets read back, sampled and drawn over in other shapes. A
 * scene is drawn by the rasteriser and then by the back end, and the pictures
 * have to match. What the rasteriser does not do (stencil, clears of some
 * channels, mip levels) is held to the picture the scene says it is.
 *
 * Points, shadow maps and dot-product stages are the D3D11 tests' pictures; see
 * CMakeLists.txt. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nv2a_backend.h"
#include "gpu_vulkan.h"

#define W 32
#define H 32
#define COLOR_AT  0x10000u
#define ZETA_AT   0x20000u
#define OTHER_AT  0x28000u              /* a second target */
#define TEX_AT    0x30000u
#define PAL_AT    0x3F000u
#define POS_AT    0x40000u
#define TC_AT     0x41000u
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
static uint32_t s_shown;                          /* what the flip shows */
void xbox_FramebufferWindowPresent(uint32_t va, uint32_t pitch) { s_shown = va; (void)pitch; }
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

/* What a scene should look like where the rasteriser cannot say; 0 until then. */
static int      s_say;
static uint32_t s_want[W * H];

static void say(uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, uint32_t c)
{
    uint32_t x, y;
    s_say = 1;
    for (y = y0; y < y1; y++)
        for (x = x0; x < x1; x++)
            s_want[y * W + x] = c;
}

enum { LINEAR = 0x0028, LINEAR565 = 0x0023, SWIZZLED = 0x05050228, SWIZZLED565 = 0x05050223 };

static void surface(uint32_t format, uint32_t color)
{
    m(0x0208, format);
    m(0x020C, (W * 4u) << 16 | W * ((format & 15) == 3 ? 2u : 4u));
    m(0x0210, color);
    m(0x0214, ZETA_AT);
}

static void clear(uint32_t argb, uint32_t zs, uint32_t what)
{
    m(0x1D90, argb);
    m(0x1D8C, zs);
    m(0x1D94, what);
}

static void vertex(uint32_t i, float x, float y, float z, uint32_t argb, float u, float v)
{
    float p[3] = { x, y, z }, t[4] = { u, v, 0, 1 };
    memcpy(s_mem + POS_AT + 12u * i, p, 12);
    memcpy(s_mem + TC_AT + 16u * i, t, 16);
    memcpy(s_mem + DIFF_AT + 4u * i, &argb, 4);
}

static void triangles(uint32_t n)
{
    m(0x17FC, 5);                                  /* BEGIN_END: triangles */
    m(0x1810, (3 * n - 1) << 24);                  /* DRAW_ARRAYS from 0 */
    m(0x17FC, 0);
}

/* Half of a rectangle. What blends is drawn with these: the rasteriser draws
 * the pixels where the two halves of a whole one meet twice. */
static void half(float x0, float y0, float x1, float y1, uint32_t argb)
{
    vertex(0, x0, y0, 0, argb, 0, 0);
    vertex(1, x1 + 0.37f, y0, 0, argb, 1, 0);
    vertex(2, x0, y1 + 0.21f, 0, argb, 0, 1);
    triangles(1);
}

/* A rectangle of one colour and depth; its texture coordinates go from
 * uv[0], uv[1] at its top left by uv[2], uv[3] a pixel. */
static void rect(float x0, float y0, float x1, float y1, float z, uint32_t argb, const float uv[4])
{
    const float c[6][2] = { {x0, y0}, {x1, y0}, {x1, y1}, {x0, y0}, {x1, y1}, {x0, y1} };
    uint32_t i;

    for (i = 0; i < 6; i++)
        vertex(i, c[i][0], c[i][1], z, argb, uv[0] + uv[2] * (c[i][0] - x0), uv[1] + uv[3] * (c[i][1] - y0));
    triangles(2);
}

static const float k_texel[4] = { 0, 0, 1, 1 }, k_unit[4] = { 0, 0, 1.0f / W, 1.0f / H };

static void plain(void)                            /* the colour alone */
{
    m(0x1E70, 0);
    m(0x0288, 4u);
    m(0x028C, 0x14u << 8);
}

#define CLAMP (3u | (3u << 8))
#define NEAREST (1u << 24 | 1u << 16)
#define SMOOTH  (2u << 24 | 2u << 16)

/* The texture alone. size: log2 for a swizzled one; pitch 0 says it is one. */
static void textured(uint32_t at, uint32_t color, uint32_t size, uint32_t levels, uint32_t pitch,
                     uint32_t address, uint32_t filter)
{
    m(0x1E70, 1);
    m(0x0288, 8u);
    m(0x028C, 0x18u << 8);
    m(0x1B00, at);
    m(0x1B04, color << 8 | levels << 16 | (pitch ? 0 : size << 20 | size << 24) | 2u << 4);
    m(0x1B08, address);
    m(0x1B10, pitch << 16);
    m(0x1B14, filter);
    if (pitch)
        m(0x1B1C, (uint32_t)W << 16 | H);          /* a swizzled one's size is in its format */
    m(0x1B20, PAL_AT);
}

static void noise(uint32_t at, uint32_t bytes)
{
    uint32_t i, r = 1;
    for (i = 0; i < bytes; i++) {
        r = r * 1103515245u + 12345u;
        s_mem[at + i] = (uint8_t)(r >> 16);
    }
}

/* ---- the scenes ---------------------------------------------------------- */

static void blends(uint32_t k)
{
    static const uint32_t f[][3] = {
        { 0x302, 0x303, 0x8006 }, { 1, 1, 0x8006 }, { 0x306, 0, 0x8006 }, { 0, 0x300, 0x8006 },
        { 0x307, 0x301, 0x8006 }, { 0x304, 0x305, 0x8006 }, { 0x308, 1, 0x8006 }, { 1, 1, 0x800A },
        { 1, 1, 0x800B }, { 1, 1, 0x8007 }, { 1, 1, 0x8008 }, { 0x8001, 0x8002, 0x8006 },
        { 0x8003, 0x8004, 0x8006 }, { 0x8003, 0x8001, 0x8006 } };
    clear(0x80406020u, 0, 0xF0);
    m(0x0304, 1); m(0x0344, f[k][0]); m(0x0348, f[k][1]); m(0x0350, f[k][2]); m(0x034C, 0x60A03070u);
    half(2, 2, 29, 27, 0x9030C0F0u);
    half(5, 4, 30, 28, 0x40FF8010u);
    m(0x0304, 0);
}

static void masks(uint32_t k)                      /* SET_COLOR_MASK, 16 of them */
{
    clear(0x11223344u, 0, 0xF0);
    m(0x0358, (k & 1) | (k & 2) << 7 | (k & 4) << 14 | (k & 8) << 21);
    rect(4, 4, 28, 28, 0, 0xFFEEDDCCu, k_texel);
    m(0x0358, 0x01010101u);
}

static void depths(uint32_t k)                     /* the 8 functions; then writes off */
{
    clear(0xFF000000u, 0xFFFFFF00u, 0xF3);
    m(0x030C, 1); m(0x0354, 0x207); m(0x035C, 1);
    rect(0, 0, 16, W, 5000, 0xFF0000FFu, k_texel);
    m(0x0354, 0x200 + (k & 7)); m(0x035C, k < 8);
    rect(4, 4, 28, 12, 4000, 0xFF00FF00u, k_texel);
    rect(4, 12, 28, 20, 5000, 0xFFFF0000u, k_texel);
    rect(4, 20, 28, 28, 16777215, 0xFFFFFF00u, k_texel);
    m(0x0354, 0x201);
    rect(8, 0, 24, H, 4500, 0xFFFFFFFFu, k_texel);
    m(0x030C, 0); m(0x035C, 0);
}

static void clips(uint32_t k)                      /* draws and clears cut at the clip */
{
    clear(0xFF101010u, 0, 0xF0);
    m(0x0200, (k ? 9u : 20u) << 16 | 5u); m(0x0204, 13u << 16 | 7u);
    if (k)
        clear(0xFF802040u, 0, 0xF0);
    rect(-5, 9, 50, 60, 0, 0xFF20C0A0u, k_texel);
    m(0x0200, (uint32_t)W << 16); m(0x0204, (uint32_t)H << 16);
}

static void clear_channels(uint32_t k)             /* CLEAR_SURFACE of some channels */
{
    static const uint32_t ch[4] = { 0x00FF0000u, 0x0000FF00u, 0x000000FFu, 0xFF000000u };
    uint32_t i, keep = 0xFFFFFFFFu;

    for (i = 0; i < 4; i++)
        if (k & (1u << i))
            keep &= ~ch[i];
    clear(0x11223344u, 0, 0xF0);
    rect(0, 0, 8, 8, 0, 0xFF0000FFu, k_texel);
    clear(0xA0B0C0D0u, 0, k << 4);
    say(0, 0, W, H, (0x11223344u & keep) | (0xA0B0C0D0u & ~keep));
    say(0, 0, 8, 8, (0xFF0000FFu & keep) | (0xA0B0C0D0u & ~keep));
}

static void clear_rects(uint32_t k)                /* part of a swizzled surface */
{
    surface(SWIZZLED, COLOR_AT);
    m(0x1D98, (W - 1) << 16); m(0x1D9C, (H - 1) << 16);
    clear(0xFF203040u, 0, 0xF0);
    m(0x1D98, 19u << 16 | 3u); m(0x1D9C, (k ? 30u : 8u) << 16 | 5u);
    clear(0xFFC0D0E0u, 0, 0xF0);
    m(0x1D98, (W - 1) << 16); m(0x1D9C, (H - 1) << 16);
    rect(10, 6, 14, 20, 0, 0xFF00FF00u, k_texel);  /* drawn last: the flip shows it */
}

static void stencils(uint32_t k)
{
    /* Where the mark is 3 the operation under test ran on it; then a full
     * rectangle that only the expected value passes. */
    static const struct { uint32_t op, want; } o[] = {
        { 0x1E00, 3 }, { 0, 0 }, { 0x1E01, 9 }, { 0x1E02, 4 }, { 0x1E03, 2 }, { 0x150A, 0xFC },
        { 0x8507, 4 }, { 0x8508, 2 } };
    clear(0xFF000000u, 0xFFFFFF03u, 0xF3);         /* stencil 3 */
    m(0x032C, 1); m(0x0360, 0xFF); m(0x036C, 0xFF); m(0x0364, 0x207); m(0x0368, 9);
    m(0x0370, 0x1E00); m(0x0374, 0x1E00); m(0x0378, 0x1E00);
    m(k & 8 ? 0x0374 : 0x0378, o[k & 7].op);
    if (k & 8) {                                   /* the depth test fails: ZFAIL */
        m(0x030C, 1); m(0x0354, 0x200);
    }
    rect(8, 8, 24, 24, 100, 0xFF0000FFu, k_texel);
    m(0x030C, 0);
    m(0x0374, 0x1E00); m(0x0378, 0x1E00);
    m(0x0364, 0x202); m(0x0368, o[k & 7].want);    /* EQUAL */
    rect(0, 0, W, H, 100, 0xFFFFFFFFu, k_texel);
    m(0x032C, 0);
    say(0, 0, W, H, o[k & 7].want == 3 ? 0xFFFFFFFFu : 0xFF000000u);
    say(8, 8, 24, 24, 0xFFFFFFFFu);
}

static void formats(uint32_t k)                    /* every texture format the decoder has */
{
    static const struct { uint32_t color, pitch; } f[] = {
        { 0x00, 0 }, { 0x01, 0 }, { 0x02, 0 }, { 0x03, 0 }, { 0x04, 0 }, { 0x05, 0 }, { 0x06, 0 },
        { 0x07, 0 }, { 0x0B, 0 }, { 0x0C, 0 }, { 0x0E, 0 }, { 0x0F, 0 }, { 0x19, 0 }, { 0x1A, 0 },
        { 0x10, W * 2 }, { 0x11, W * 2 }, { 0x12, W * 4 }, { 0x13, W }, { 0x1C, W * 2 },
        { 0x1D, W * 2 }, { 0x1E, W * 4 }, { 0x1F, W }, { 0x12, W * 4 + 64 } };
    noise(TEX_AT, 0x3000);
    noise(PAL_AT, 1024);
    clear(0xFF102030u, 0, 0xF0);
    textured(TEX_AT, f[k].color, 5, 1, f[k].pitch, CLAMP, NEAREST);
    rect(0, 0, W, H, 0, 0xFFFFFFFFu, f[k].pitch ? k_texel : k_unit);
}

static void wraps(uint32_t k)                      /* wrap, mirror, clamp; off the texel grid */
{
    static const float at[4] = { -1.0f, -0.75f, 3.0f / W, 2.5f / H };
    noise(TEX_AT, 0x400);
    clear(0xFF102030u, 0, 0xF0);
    textured(TEX_AT, 0x06, 4, 1, 0, (1 + k) | (1 + k) << 8, NEAREST);
    rect(0.25f, 0.25f, W - 1, H - 1, 0, 0xFFFFFFFFu, at);
}

static void mips(uint32_t k)                       /* 32x32 and its levels, each of one colour */
{
    static const uint32_t c[3] = { 0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu };
    float uv[4] = { 0, 0, (float)(1u << k) / W, (float)(1u << k) / H };
    uint32_t i, at = 0, lv;
    for (lv = 0; lv < 3; lv++)
        for (i = 0; i < (uint32_t)(W * H) >> (2 * lv); i++, at += 4)
            memcpy(s_mem + TEX_AT + at, &c[lv], 4);
    clear(0xFF102030u, 0, 0xF0);
    textured(TEX_AT, 0x06, 5, 3, 0, 1u | 1u << 8, 2u << 24 | 3u << 16);
    rect(0, 0, W, H, 0, 0xFFFFFFFFu, uv);
    say(0, 0, W, H, c[k]);
}

static void small_target(uint32_t k)               /* 565, swizzled, and both */
{
    static const uint32_t f[3] = { LINEAR565, SWIZZLED, SWIZZLED565 };
    surface(f[k], COLOR_AT);
    clear(0xFF204060u, 0, 0xF0);
    rect(3, 5, 29, 17, 0, 0xFFF8FC00u, k_texel);
    rect(9, 11, 21, 30, 0, 0xFF08FCF8u, k_texel);
}

/* A picture on the second target, then sampled: 0 as it is, 1 a part of it, 2 in
 * another layout, 3 as 565 of a 565 target, 4 a swizzled one, 5 with no alpha. */
static void sampled(uint32_t k)
{
    surface(k == 3 ? LINEAR565 : k == 4 ? SWIZZLED : LINEAR, OTHER_AT);
    clear(0x40204060u, 0, 0xF0);
    rect(3, 5, 29, 17, 0, 0x80F8FC00u, k_texel);
    rect(9, 11, 21, 30, 0, 0xFF08FCF8u, k_texel);
    surface(LINEAR, COLOR_AT);
    clear(0xFF000000u, 0, 0xF0);
    textured(k == 1 ? OTHER_AT + 4 * (W * 6 + 4) : OTHER_AT,
             k == 2 || k == 4 ? 0x06 : k == 3 ? 0x11 : k == 5 ? 0x1E : 0x12, 5, 1,
             k == 2 || k == 4 ? 0 : k == 3 ? W * 2 : W * 4, CLAMP, NEAREST);
    if (k == 1)
        m(0x1B1C, 16u << 16 | 16u);
    rect(0, 0, k == 1 ? 16 : W, k == 1 ? 16 : H, 0, 0xFFFFFFFFu, k == 2 || k == 4 ? k_unit : k_texel);
}

static void itself(uint32_t k)                     /* a target that samples itself */
{
    static const float at[4] = { 0, 0, 1, 1 };
    clear(0xFF204060u, 0, 0xF0);
    rect(0, 0, 16, 16, 0, 0xFFF8FC00u, k_texel);
    textured(COLOR_AT, 0x12, 5, 1, W * 4, CLAMP, NEAREST);
    rect(16, 0, 32, 16, 0, 0xFFFFFFFFu, at);       /* apart, so the order of pixels is no matter */
    if (k)
        rect(0, 16, 32, 32, 0, 0xFFFFFFFFu, at);   /* and again what that drew */
}

static void written(uint32_t k)                    /* the title's CPU writes a target */
{
    clear(0xFF204060u, 0, 0xF0);
    rect(0, 0, 16, 16, 0, 0xFFF8FC00u, k_texel);
    m(0x0130, 0);                                  /* the flip: into guest memory */
    noise(COLOR_AT + 4 * W * 10, 4 * W * 4);
    rect(20, k ? 8 : 20, 30, 30, 0, 0xFF00FF00u, k_texel);
}

/* One block of memory drawn as one shape, then as another, which starts from what
 * the first one drew. */
static void shapes(uint32_t k)
{
    uint32_t at = 0x2A000u + 0x2000u * k;
    memset(s_mem + at, 0, 0x2000);
    surface(LINEAR, at);
    clear(0xFF204060u, 0, 0xF0);
    rect(0, 0, 16, 16, 0, 0xFFF8FC00u, k_texel);
    surface(k ? LINEAR565 : SWIZZLED, at);
    rect(2, 2, 12, 9, 0, 0xFF00FCF8u, k_texel);
    surface(LINEAR, COLOR_AT);
    textured(at, k ? 0x11 : 0x06, 5, 1, k ? W * 2 : 0, CLAMP, NEAREST);
    rect(0, 0, W, H, 0, 0xFFFFFFFFu, k ? k_texel : k_unit);
}

static void many(uint32_t k)                       /* more textures than one flush can hold */
{
    uint32_t i, j, n = k ? 300 : 40;
    clear(0xFF000000u, 0, 0xF0);
    m(0x0304, 1); m(0x0344, 1); m(0x0348, 1); m(0x0350, 0x8006);
    for (i = 0; i < n; i++) {
        uint32_t at = TEX_AT + 0x40 * i, c = 0xFF000000u | 1u << (8 * (i % 3));
        for (j = 0; j < 16; j++)
            memcpy(s_mem + at + 4 * j, &c, 4);
        textured(at, 0x06, 2, 1, 0, CLAMP, NEAREST);
        half((float)(i % 20), (float)(i % 11), (float)(i % 20 + 12), (float)(i % 11 + 20), 0xFFFFFFFFu);
    }
    m(0x0304, 0);
}

/* `off`: how far a channel may be from the rasteriser's. Graphics cards decode
 * DXT each a little differently, and a 16-bit target keeps 8 bits a channel
 * while it is on the card. */
static const struct { const char *name; void (*draw)(uint32_t); uint32_t n; int off; } k_scenes[] = {
    { "blends", blends, 14, 1 }, { "masks", masks, 16, 1 }, { "depths", depths, 16, 1 }, { "clips", clips, 2, 1 },
    { "clear channels", clear_channels, 15, 1 }, { "clear rects", clear_rects, 2, 1 },
    { "stencils", stencils, 16, 1 }, { "formats", formats, 23, 4 }, { "wraps", wraps, 3, 1 }, { "mips", mips, 3, 1 },
    { "small target", small_target, 3, 1 }, { "sampled", sampled, 6, 7 }, { "itself", itself, 2, 1 },
    { "written", written, 2, 1 }, { "shapes", shapes, 2, 7 }, { "many", many, 2, 1 },
};
#define SCENES (sizeof k_scenes / sizeof k_scenes[0])
#define PICTURES 160

static uint32_t s_shot[PICTURES][W * H];

static void state(void)
{
    static const float I[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    uint32_t x;

    m(0x0200, (uint32_t)W << 16);                  /* CLIP_HORIZONTAL */
    m(0x0204, (uint32_t)H << 16);                  /* CLIP_VERTICAL */
    for (x = 0; x < 16; x++)
        mf(0x0680 + 4 * x, I[x]);                  /* composite: positions are pixels */
    m(0x1E94, 0);                                  /* TRANSFORM_EXECUTION_MODE: fixed */
    m(0x1720, POS_AT);  m(0x1760, 2 | (3 << 4) | (12 << 8));       /* attr 0: float3 */
    m(0x172C, DIFF_AT); m(0x176C, 0 | (4 << 4) | (4 << 8));        /* attr 3: D3DCOLOR */
    m(0x1744, TC_AT);   m(0x1784, 2 | (4 << 4) | (16 << 8));       /* attr 9: float4 */
    m(0x1E60, 0);                                  /* COMBINER_CONTROL: no general stages */
    m(0x0358, 0x01010101u);
    mf(0x0394, 0); mf(0x0398, 16777215.0f);
}

/* Every scene in turn; `check`: against the pictures the first run kept. */
static void run(int check)
{
    uint32_t i, k, p, n = 0;

    for (i = 0; i < SCENES; i++)
        for (k = 0; k < k_scenes[i].n; k++, n++) {
            uint32_t bad = 0;
            memset(s_mem + COLOR_AT, 0x55, 4u * W * H);
            s_say = 0;
            surface(LINEAR, COLOR_AT);
            plain();
            k_scenes[i].draw(k);
            m(0x0130, 0);                          /* FLIP_STALL: into guest memory */
            for (p = 0; p < W * H; p++) {
                uint32_t v, c;
                memcpy(&v, s_mem + COLOR_AT + 4u * p, 4);
                if (!check) {
                    s_shot[n][p] = s_say ? s_want[p] : v;
                    continue;
                }
                for (c = 0; c < 32; c += 8) {
                    int d = (int)((v >> c) & 0xFF) - (int)((s_shot[n][p] >> c) & 0xFF);
                    if ((d > k_scenes[i].off || d < -k_scenes[i].off) && !bad++)
                        printf("FAIL %s %u: (%u,%u) is %08X, not %08X\n", k_scenes[i].name, k,
                               p % W, p / W, v, s_shot[n][p]);
                }
            }
            if (bad)
                printf("     %u pixels off\n", bad);
            s_fail += bad != 0;
        }
    printf("%u pictures %s\n", n, check ? "compared" : "drawn");
}

int main(void)
{
    _putenv("RECOMP_RASTER_THREADS=1");
    _putenv("RECOMP_GPU_BACKEND=");
    if (gpu_vulkan_backend_start() != GPU_VULKAN_NOT_ASKED) {
        printf("FAIL: the back end starts without being asked\n");
        return 1;
    }
    state();
    run(0);
    _putenv("RECOMP_GPU_BACKEND=Vulkan");
    if (gpu_vulkan_backend_start() != GPU_VULKAN_ON || gpu_vulkan_backend_start() != GPU_VULKAN_ON) {
        printf("FAIL: the back end did not start\n");
        return 1;
    }
    run(1);
    if (!s_fail)
        printf("vulkan scenes: ok\n");
    return s_fail ? 1 : 0;
}
