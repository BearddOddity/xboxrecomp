/* Shadow maps on the D3D11 back end: every scene is drawn by the software
 * rasteriser and then by the back end, on D3D's software device, and the two
 * pictures have to match.
 *
 * A scene draws a depth buffer, most with no colour surface as a title draws a
 * light's shadow map, and then a surface whose stage 0 reads it: as a depth
 * texture through SET_SHADOW_COMPARE_FUNC, or as the 32-bit words a title
 * copies. tests/nv2a_shadow_map checks what the rasteriser itself makes of one. */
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
#define TEX_AT    0x30000u
#define POS_AT    0x40000u
#define TC_AT     0x41000u
#define DIFF_AT   0x42000u
#define COPY_AT   0x44000u
#define ZETA2_AT  0x48000u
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

/* The shadow map: cleared far, then casters at depth 1000 over the left half
 * and 3000 over the top four rows of the right one. */
enum { LINEAR = 0x0028, LINEAR16 = 0x0018, SWIZZLED = 0x04040228, SWIZZLED16 = 0x04040218 };

static void rect(float x0, float y0, float x1, float y1, float z, const float uv[4], float r,
                 float q)
{
    const float c[6][2] = { {x0, y0}, {x1, y0}, {x1, y1}, {x0, y0}, {x1, y1}, {x0, y1} };
    uint32_t i, white = 0xFFFFFFFFu;

    for (i = 0; i < 6; i++) {
        float p[3] = { c[i][0], c[i][1], z };
        float t[4] = { (uv[0] + uv[2] * c[i][0]) * q, (uv[1] + uv[3] * c[i][1]) * q, r * q, q };
        memcpy(s_mem + POS_AT + 12u * i, p, 12);
        memcpy(s_mem + TC_AT + 16u * i, t, 16);
        memcpy(s_mem + DIFF_AT + 4u * i, &white, 4);
    }
    m(0x17FC, 5);                                  /* BEGIN_END: triangles */
    m(0x1810, 5u << 24);                           /* DRAW_ARRAYS: 6 from 0 */
    m(0x17FC, 0);
}

static const float k_texel[4] = { 0, 0, 1, 1 }, k_unit[4] = { 0, 0, 1.0f / W, 1.0f / H };

static uint32_t s_color_pitch = W * 4u;

static void surface(uint32_t format, uint32_t color, uint32_t zeta)
{
    uint32_t zeta_pitch = W * (((format >> 4) & 0xF) == 1 ? 2 : 4);

    if (((format >> 8) & 0xF) == 2)
        zeta_pitch /= 2;                           /* swizzled: the format has the size */
    m(0x0208, format);
    m(0x020C, (zeta_pitch << 16) | s_color_pitch);      /* SURFACE_PITCH: zeta, colour */
    m(0x0210, color);
    m(0x0214, zeta);
}

static void casters(uint32_t format, uint32_t color)
{
    uint32_t far16 = ((format >> 4) & 0xF) == 1;

    surface(format, color, ZETA_AT);
    m(0x1D98, (W - 1) << 16); m(0x1D9C, (H - 1) << 16);   /* CLEAR_RECT */
    m(0x1D8C, far16 ? 0xFFFFu : 0xFFFFFF00u);      /* ZSTENCIL_CLEAR_VALUE */
    m(0x1D94, 0x03);                               /* CLEAR_SURFACE: Z and stencil */
    m(0x0358, 0);                                  /* SET_COLOR_MASK: none */
    m(0x030C, 1); m(0x0354, 0x201); m(0x035C, 1);  /* depth test LESS, writes on */
    m(0x1E70, 0);                                  /* stage 0: none */
    rect(0, 0, W / 2, H, 1000.0f, k_texel, 0, 1);
    rect(W / 2, 0, W, 4, 3000.0f, k_texel, 0, 1);
}

/* A surface of its own over which stage 0 reads `at`. */
static void begin_read(uint32_t target, uint32_t at, uint32_t color, uint32_t pitch,
                       uint32_t func, uint32_t mag, uint32_t address)
{
    surface(LINEAR, target, ZETA2_AT);
    m(0x0358, 0x01010101u);
    m(0x030C, 0); m(0x035C, 0);
    m(0x1E70, 1);                                  /* stage 0: 2D projective */
    m(0x1B00, at);
    m(0x1B04, (color << 8) | (1u << 16) | (pitch ? 0 : 4u << 20 | 4u << 24) | (2u << 4));
    m(0x1B08, address);
    m(0x1B10, pitch << 16);
    m(0x1B14, (mag << 24) | (1u << 16));
    m(0x1B1C, ((uint32_t)W << 16) | H);
    m(0x1E6C, func);                               /* SHADOW_COMPARE_FUNC */
}

#define CLAMP (3u | (3u << 8))

/* ---- the scenes ---------------------------------------------------------- */

static void functions(uint32_t k)                  /* 8 functions, 3 references */
{
    static const float ref[3] = { 999.0f, 1000.0f, 1001.0f };
    casters(LINEAR, 0);
    begin_read(COLOR_AT, ZETA_AT, 0x2E, W * 4, k / 3, 1, CLAMP);
    rect(0, 0, W, H, 0, k_texel, ref[k % 3], 1.0f);
}

static void filters(uint32_t k)                    /* over an edge of either direction */
{
    static const float at[3][4] = { { -0.5f, 0, 1, 1 }, { 0.25f, -0.25f, 1, 1 }, { 0, 2.5f, 0.5f, 0.25f } };
    casters(LINEAR, 0);
    begin_read(COLOR_AT, ZETA_AT, 0x2E, W * 4, 4, 2, CLAMP);
    rect(0, 0, W, H, 0, at[k / 2], k & 1 ? 3500.0f : 2000.0f, 2.0f);
}

static void addresses(uint32_t k)                  /* wrap, mirror, clamp, border */
{
    static const float at[4] = { -12, -12, 2.5f, 2.5f };
    casters(LINEAR, 0);
    begin_read(COLOR_AT, ZETA_AT, 0x2E, W * 4, 4, 1 + (k & 1), (1 + k / 2) | (1 + k / 2) << 8);
    m(0x1B04, (0x2Eu << 8) | (1u << 16) | (2u << 4) | 8u);   /* the border is a colour */
    m(0x1B24, 1500u << 8);                         /* BORDER_COLOR: a depth here */
    rect(0, 0, W, H, 0, at, 2000.0f, 1.0f);
}

static void shapes(uint32_t k)
{
    static const struct { uint32_t surface, color, pitch; } t[4] = {
        { LINEAR, 0x2E, W * 4 }, { LINEAR16, 0x30, W * 2 },
        { SWIZZLED, 0x2A, 0 }, { SWIZZLED16, 0x2C, 0 } };
    casters(t[k & 3].surface, k & 4 ? COPY_AT : 0);
    begin_read(COLOR_AT, ZETA_AT, t[k & 3].color, t[k & 3].pitch, 4, 2, CLAMP);
    rect(0, 0, W, H, 0, t[k & 3].pitch ? k_texel : k_unit, 2000.0f, 1.0f);
}

static void memory(uint32_t k)                     /* depths no pass drew */
{
    static const uint32_t color[4] = { 0x2E, 0x30, 0x2A, 0x2C };
    uint32_t i, bytes = k & 1 ? 2 : 4;

    for (i = 0; i < W * H; i++) {
        uint32_t d = (i * 37u) % 4001u, word = k & 1 ? d : (d << 8) | 0x55u;
        memcpy(s_mem + TEX_AT + bytes * i, &word, bytes);
    }
    begin_read(COLOR_AT, TEX_AT, color[k], k < 2 ? W * bytes : 0, 4, 1, CLAMP);
    rect(0, 0, W, H, 0, k < 2 ? k_texel : k_unit, 2000.0f, 1.0f);
}

static void copies(uint32_t k)
{
    casters(LINEAR, 0);
    begin_read(k ? COPY_AT : COLOR_AT, ZETA_AT, 0x12, W * 4, 0, 1, CLAMP);
    m(0x028C, 0x18u << 8);                         /* final alpha: T0's */
    rect(0, 0, W, H, 0, k_texel, 0, 1.0f);
    m(0x028C, 0x20u << 8);
    if (k) {                                       /* and the copy as a depth texture */
        begin_read(COLOR_AT, COPY_AT, 0x2E, W * 4, 4, 2, CLAMP);
        rect(0, 0, W, H, 0, k_texel, 2000.0f, 1.0f);
    }
}

static void bound(uint32_t k)                      /* read while it is the depth buffer */
{
    casters(LINEAR, 0);
    begin_read(COLOR_AT, ZETA_AT, 0x2E, W * 4, 4, 1, CLAMP);
    m(0x0214, ZETA_AT);
    m(0x030C, 1); m(0x0354, 0x201); m(0x035C, k);
    rect(0, 0, W, H, 2500.0f, k_texel, 2000.0f, 1.0f);
    if (k)                                         /* what the last one wrote */
        rect(0, 0, W, H, 2400.0f, k_texel, 2450.0f, 1.0f);
}

static void again(uint32_t k)                      /* the map drawn anew between two reads */
{
    bound(0);
    surface(LINEAR, 0, ZETA_AT);
    m(0x0358, 0); m(0x030C, 1); m(0x0354, 0x207); m(0x035C, 1);
    m(0x1E70, 0);
    rect(4, 6, 12, 12, k ? 1500.0f : 3000.0f, k_texel, 0, 1);
    begin_read(COLOR_AT, ZETA_AT, 0x2E, W * 4, 4, 1, CLAMP);
    m(0x0214, ZETA_AT);
    m(0x030C, 1); m(0x0354, 0x207);
    rect(0, 0, W, H, 2500.0f, k_texel, 2000.0f, 1.0f);
}

/* A picture drawn over the map since: its words are the depths now. The
 * rasteriser keeps its depth buffer apart from memory and still reads the map,
 * so this one is held to the picture itself. */
static void covered(uint32_t k)
{
    casters(LINEAR, 0);
    begin_read(ZETA_AT, TEX_AT, 0x12, W * 4, 0, 1, CLAMP);
    memset(s_mem + TEX_AT, 0, 4u * W * H);
    memset(s_mem + TEX_AT, 0xFF, 4u * W * (4 + k));
    m(0x028C, 0x18u << 8);
    rect(0, 0, W, H, 0, k_texel, 0, 1.0f);
    m(0x028C, 0x20u << 8);
    begin_read(COLOR_AT, ZETA_AT, 0x2E, W * 4, 4, 1, CLAMP);
    rect(0, 0, W, H, 0, k_texel, 2000.0f, 1.0f);
}

static void narrow(uint32_t k)                     /* the colour pitch left over is not the map's */
{
    s_color_pitch = W * 2u;
    casters(k ? LINEAR16 : LINEAR, 0);
    s_color_pitch = W * 4u;
    begin_read(COLOR_AT, ZETA_AT, k ? 0x30 : 0x2E, W * (k ? 2 : 4), 4, 1, CLAMP);
    rect(0, 0, W, H, 0, k_texel, 3500.0f, 1.0f);
}

/* 0: a pass clipped to the map's upper half draws into the same map. 1: a map
 * half as wide drawn at the same address since is the one to read. */
static void sizes(uint32_t k)
{
    uint32_t pitch = k ? W * 2u : W * 4u;

    casters(LINEAR, 0);
    m(0x020C, (pitch << 16) | (W * 4u));
    m(k ? 0x0200 : 0x0204, (k ? W / 2u : H / 2u) << 16);
    if (k) {
        m(0x1D98, (W / 2 - 1) << 16);
        m(0x1D94, 0x03);
    }
    rect(k ? 4 : W / 2, k ? 3 : 0, W, H, 1500.0f, k_texel, 0, 1);
    m(k ? 0x0200 : 0x0204, (uint32_t)(k ? W : H) << 16);
    begin_read(COLOR_AT, ZETA_AT, 0x2E, pitch, 4, 1, CLAMP);
    if (k)
        m(0x1B1C, ((W / 2u) << 16) | H);
    rect(0, 0, W, H, 0, k_texel, 2000.0f, 1.0f);
}

static void early(uint32_t k)                      /* the next frame's map before the flip */
{
    functions(13 + k);
    casters(LINEAR, 0);
}

static const struct { const char *name; void (*draw)(uint32_t); uint32_t n; } k_scenes[] = {
    { "functions", functions, 24 }, { "filters", filters, 6 }, { "addresses", addresses, 8 },
    { "shapes", shapes, 8 }, { "memory", memory, 4 }, { "copies", copies, 2 },
    { "bound", bound, 2 }, { "again", again, 2 }, { "covered", covered, 2 },
    { "narrow", narrow, 2 }, { "sizes", sizes, 2 }, { "early", early, 1 },
};
#define SCENES (sizeof k_scenes / sizeof k_scenes[0])

static uint32_t s_shot[64][W * H];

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
    m(0x0288, 8u);                                 /* final: D = T0 */
    m(0x028C, 0x20u << 8);                         /* final alpha: 1 */
}

/* Every scene in turn; `check`: against the pictures the first run kept. */
static void run(int check)
{
    uint32_t i, k, p, n = 0;

    for (i = 0; i < SCENES; i++)
        for (k = 0; k < k_scenes[i].n; k++, n++) {
            uint32_t bad = 0, lit = 0;
            memset(s_mem, 0x80, POS_AT);
            memset(s_mem + COPY_AT, 0x80, 4u * W * H);
            k_scenes[i].draw(k);
            s_shown = 0;
            m(0x0130, 0);                          /* FLIP_STALL: into guest memory */
            if (s_shown != COLOR_AT) {
                printf("FAIL %s %u: the flip shows %08X\n", k_scenes[i].name, k, s_shown);
                s_fail++;
            }
            for (p = 0; p < W * H; p++) {
                uint32_t v, c;
                memcpy(&v, s_mem + COLOR_AT + 4u * p, 4);
                if (!check) {
                    if (k_scenes[i].draw == covered)
                        v = p / W < 4 + k ? 0xFFFFFFFFu : 0xFF000000u;
                    s_shot[n][p] = v;
                    lit += v == s_shot[n][0];
                    continue;
                }
                for (c = 0; c < 32; c += 8) {
                    int d = (int)((v >> c) & 0xFF) - (int)((s_shot[n][p] >> c) & 0xFF);
                    if ((d > 1 || d < -1) && !bad++)
                        printf("FAIL %s %u: (%u,%u) is %08X, the rasteriser's %08X\n",
                               k_scenes[i].name, k, p % W, p / W, v, s_shot[n][p]);
                }
            }
            s_fail += bad != 0;
            /* A picture of one colour would match a stage that reads nothing. */
            if (!check && i && lit == W * H) {
                printf("FAIL %s %u: all %08X\n", k_scenes[i].name, k, s_shot[n][0]);
                s_fail++;
            }
        }
    printf("%u pictures %s\n", n, check ? "compared" : "drawn");
}

int main(void)
{
    _putenv("RECOMP_RASTER_THREADS=1");
    _putenv("RECOMP_GPU_BACKEND=d3d11");
    state();
    run(0);
    if (!gpu_d3d11_backend_start()) {
        printf("FAIL: the back end did not start\n");
        return 1;
    }
    run(1);
    if (!s_fail)
        printf("d3d11 shadow map: ok\n");
    return s_fail ? 1 : 0;
}
