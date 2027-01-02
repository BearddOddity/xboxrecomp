/* One depth buffer used with colour surfaces of different heights, on the D3D11
 * back end: every scene is drawn by the software rasteriser and then by the back
 * end, on D3D's software device, and the two pictures have to match.
 *
 * D3D wants a depth buffer as high as the colour surface, so the back end keeps
 * one for each height; to the title they are the same memory. Each scene draws
 * depths with a surface of one height and tests against them with another. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nv2a_backend.h"
#include "gpu_d3d11.h"

#define W 16
#define H 16
/* Two colour surfaces of each scene's own: the back end keeps one as high as it
 * ever was, so a scene that used the last one's would have a single height. */
static uint32_t s_scene;
#define COLOR_AT  (0x10000u + 0x400u * s_scene)
#define OTHER_AT  (0x18000u + 0x400u * s_scene)
#define EMPTY_AT  0x1C000u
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

static void rect(float x0, float y0, float x1, float y1, float z, uint32_t colour)
{
    const float c[6][2] = { {x0, y0}, {x1, y0}, {x1, y1}, {x0, y0}, {x1, y1}, {x0, y1} };
    uint32_t i;

    for (i = 0; i < 6; i++) {
        float p[3] = { c[i][0], c[i][1], z };
        memcpy(s_mem + POS_AT + 12u * i, p, 12);
        memcpy(s_mem + DIFF_AT + 4u * i, &colour, 4);
    }
    m(0x17FC, 5);                                  /* BEGIN_END: triangles */
    m(0x1810, 5u << 24);                           /* DRAW_ARRAYS: 6 from 0 */
    m(0x17FC, 0);
}

static uint32_t s_z16;

/* A colour surface `h` rows high, always with the one depth buffer. */
static void surface(uint32_t color, uint32_t h)
{
    m(0x0208, s_z16 ? 0x0018 : 0x0028);            /* SURFACE_FORMAT */
    m(0x020C, (W * (s_z16 ? 2u : 4u)) << 16 | W * 4u);   /* SURFACE_PITCH: zeta, colour */
    m(0x0210, color);
    m(0x0214, ZETA_AT);
    m(0x0204, h << 16);                            /* CLIP_VERTICAL */
    m(0x1D9C, (h - 1) << 16);                      /* CLEAR_RECT_VERTICAL */
}

static void clear(uint32_t what)
{
    m(0x1D8C, s_z16 ? 0xFFFFu : 0xFFFFFF00u);      /* ZSTENCIL_CLEAR_VALUE: far */
    m(0x1D90, 0xFF202020u);                        /* COLOR_CLEAR_VALUE */
    m(0x1D94, what);
}

/* The flip reads back the biggest surface drawn since the last one: with one
 * before it, the next surface is the picture whatever its size. */
static void flip(void) { m(0x0130, 0); }

/* A wall at depth 1000 left of x = 8, and one at 3000 below row y. */
static void walls(float y)
{
    rect(0, 0, W / 2, H, 1000.0f, 0xFF0000FFu);
    rect(W / 2, y, W, H, 3000.0f, 0xFF00FF00u);
}

/* What shows between them: in front of the second wall, behind the first. */
static void between(void)
{
    rect(0, 0, W, H, 2000.0f, 0xFFFF0000u);
}

/* ---- the scenes ---------------------------------------------------------- */

static void taller(void)
{
    surface(OTHER_AT, H / 2); clear(0xF3); walls(4);
    surface(COLOR_AT, H); clear(0xF0);
    between();
}

static void lower(void)
{
    surface(OTHER_AT, H); clear(0xF3); walls(4);
    rect(W / 2, 0, W, 2, 500.0f, 0xFFFFFFFFu);     /* not in the scene before */
    flip();
    surface(COLOR_AT, H / 2); clear(0xF0);
    between();
}

/* There and back: what the lower one drew is there, and the rows below it too. */
static void back(void)
{
    surface(COLOR_AT, H); clear(0xF3); walls(4);
    surface(OTHER_AT, H / 2); clear(0xF0);
    rect(0, 0, 4, H, 2500.0f, 0xFFFFFFFFu);        /* hidden */
    rect(4, 0, W, 2, 500.0f, 0xFFFFFFFFu);         /* in front of everything */
    surface(COLOR_AT, H);
    between();
}

/* The same surface grows by three rows. */
static void grows(void)
{
    surface(COLOR_AT, H - 3); clear(0xF3); walls(6);
    surface(COLOR_AT, H);
    between();
}

/* A clear is newer than the depths of the other height. */
static void cleared(void)
{
    surface(OTHER_AT, H); clear(0xF3); walls(0);
    surface(COLOR_AT, H); clear(0xF0);
    surface(OTHER_AT, H / 2); clear(0x01); flip();
    surface(COLOR_AT, H / 2);
    rect(0, 0, W, H, 2000.0f, 0xFFFF0000u);
}

static const struct { const char *name; void (*draw)(void); } k_scenes[] = {
    { "taller", taller }, { "lower", lower }, { "there and back", back }, { "grows", grows },
    { "cleared", cleared },
};
#define SCENES (sizeof k_scenes / sizeof k_scenes[0])

static uint32_t s_shot[2 * SCENES][W * H];

static void state(void)
{
    static const float I[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    uint32_t x;

    m(0x0200, (uint32_t)W << 16);                  /* CLIP_HORIZONTAL */
    m(0x1D98, (W - 1) << 16);                      /* CLEAR_RECT_HORIZONTAL */
    for (x = 0; x < 16; x++)
        mf(0x0680 + 4 * x, I[x]);                  /* composite: positions are pixels */
    m(0x1E94, 0);                                  /* TRANSFORM_EXECUTION_MODE: fixed */
    m(0x1720, POS_AT);  m(0x1760, 2 | (3 << 4) | (12 << 8));       /* attr 0: float3 */
    m(0x172C, DIFF_AT); m(0x176C, 0 | (4 << 4) | (4 << 8));        /* attr 3: D3DCOLOR */
    m(0x1E60, 0);                                  /* COMBINER_CONTROL: no general stages */
    m(0x1E70, 0);                                  /* stage 0: none */
    m(0x0288, 4u);                                 /* final: D = diffuse */
    m(0x028C, 0x20u << 8);                         /* final alpha: 1 */
    m(0x0358, 0x01010101u);                        /* SET_COLOR_MASK: all */
    m(0x030C, 1); m(0x0354, 0x201); m(0x035C, 1);  /* depth test LESS, writes on */
}

/* Every scene in turn; `check`: against the pictures the first run kept. */
static void run(int check)
{
    uint32_t i, p, n, reds;

    for (n = 0; n < 2 * SCENES; n++) {
        uint32_t bad = 0;
        i = n % SCENES;
        s_scene = n;
        s_z16 = n >= SCENES;
        memset(s_mem, 0x80, POS_AT);
        /* The rasteriser's clear fills its whole depth buffer, the back end's the
         * rows of the surface: start with nothing left over from the last scene. */
        surface(EMPTY_AT, H);
        clear(0xF3);
        flip();
        k_scenes[i].draw();
        flip();                                    /* into guest memory */
        for (p = reds = 0; p < W * H; p++) {
            uint32_t v;
            memcpy(&v, s_mem + COLOR_AT + 4u * p, 4);
            reds += v == 0xFFFF0000u;
            if (!check)
                s_shot[n][p] = v;
            else if (v != s_shot[n][p] && !bad++)
                printf("FAIL %s, %s: (%u,%u) is %08X, the rasteriser's %08X\n", k_scenes[i].name,
                       s_z16 ? "Z16" : "Z24S8", p % W, p / W, v, s_shot[n][p]);
        }
        s_fail += bad != 0;
        /* All or nothing would not show whether the depths were there. */
        if (!check && (!reds || reds == W * H)) {
            printf("FAIL %s: the scene shows nothing\n", k_scenes[i].name);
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
        printf("d3d11 depth resize: ok\n");
    return s_fail ? 1 : 0;
}
