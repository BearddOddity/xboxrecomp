/* Flat shading on the software rasteriser (RECOMP_FLAT_SHADING=1): which vertex
 * gives each triangle, strip, fan, quad and polygon its colour, for both
 * settings of SET_FLAT_SHADE_OP, also where a render back end draws. That the
 * setting does not matter for quads and polygons, and that a fan's first vertex is
 * not the hub, is how the "Shade model" pictures of a console have it
 * (https://abaire.github.io/nxdk_pgraph_tests_golden_results). Run as "off", with
 * RECOMP_FLAT_SHADING=0, colours blend, as without the switch. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nv2a_backend.h"

enum { W = 64, H = 32, SURF = 0x10000, ZETA = 0x20000, POS = 0x1000, COL = 0x3000 };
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


static uint32_t colour(int vertex) { return 0xFF000000u | (uint32_t)(vertex * 20 + 15) * 0x010203u % 0x1000000u; }

static uint32_t s_seen[16];                        /* the back end's diffuse, by vertex */
static uint32_t s_count;
static void be_clear(const Nv2aSurface *s, const Nv2aRenderState *rs, uint32_t f, uint32_t c, uint32_t z)
{ (void)s; (void)rs; (void)f; (void)c; (void)z; }
static void be_draw(const Nv2aSurface *s, const Nv2aBatch *b)
{
    (void)s;
    for (s_count = 0; s_count < b->count && s_count < 16; s_count++)
        s_seen[s_count] = b->vertices[s_count].diffuse;
}
static void be_flip(void) {}
static const Nv2aBackend s_be = { be_clear, be_draw, be_flip, 0, NULL };

/* Six vertices in a zigzag (0 and 1 left, 2 and 3 16 further, ...) or around a
 * hub, drawn as `prim`; at each probe the colour has to be the vertex's. */
static void scene(const char *what, uint32_t prim, int n, const float (*at)[2], int probes,
                  const int (*probe)[2], const int *first, const int *last, int off)
{
    int i, op;

    for (i = 0; i < n; i++)
        vertex(i, at[i][0], at[i][1], 0, colour(i));
    for (op = 0; op < 2; op++) {
        const int *want = op ? first : last;
        m(0x09FC, (uint32_t)op);
        memset(s_mem + SURF, 0, W * H * 4);
        m(0x17FC, prim); m(0x1810, (uint32_t)(n - 1) << 24); m(0x17FC, 0);
        for (i = 0; i < probes; i++) {
            uint32_t v;
            memcpy(&v, s_mem + SURF + 4 * (probe[i][1] * W + probe[i][0]), 4);
            CHECK((v == colour(want[i])) != off && v, "%s, op %d, probe %d: %08X, vertex %d has %08X",
                  what, op, i, v, want[i], colour(want[i]));
        }
        nv2a_backend_register(&s_be);
        s_count = 0;
        m(0x17FC, prim); m(0x1810, (uint32_t)(n - 1) << 24); m(0x17FC, 0);
        nv2a_backend_register(NULL);
        CHECK(s_count && (s_seen[0] == s_seen[1] && s_seen[1] == s_seen[2]) != off
              && (off || s_seen[0] == colour(want[0])), "%s, op %d: a back end sees %08X %08X %08X",
              what, op, s_seen[0], s_seen[1], s_seen[2]);
    }
}

int main(int argc, char **argv)
{
    static const float zigzag[6][2] = { { 0, 32 }, { 0, 0 }, { 32, 32 }, { 32, 0 }, { 64, 32 }, { 64, 0 } };
    static const float fan[5][2] = { { 0, 32 }, { 0, 0 }, { 32, 0 }, { 64, 0 }, { 64, 32 } };
    static const float quads[8][2] = { { 0, 0 }, { 30, 0 }, { 30, 32 }, { 0, 32 },
                                       { 32, 0 }, { 64, 0 }, { 64, 32 }, { 32, 32 } };
    static const int in_strip[4][2] = { { 5, 20 }, { 25, 10 }, { 37, 20 }, { 57, 10 } };
    static const int in_fan[3][2] = { { 5, 10 }, { 30, 8 }, { 58, 20 } };
    static const int in_quads[4][2] = { { 20, 5 }, { 5, 20 }, { 55, 5 }, { 36, 25 } };
    static const int first[4] = { 0, 1, 2, 3 }, last[4] = { 2, 3, 4, 5 };
    static const int fan_first[3] = { 1, 2, 3 }, fan_last[3] = { 2, 3, 4 }, hub[3] = { 0, 0, 0 };
    static const int of_quads[4] = { 3, 3, 7, 7 }, of_qstrip[4] = { 3, 3, 5, 5 };
    static const float I[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    int off = argc > 1 && !strcmp(argv[1], "off");
    uint32_t i;

    m(0x0200, (uint32_t)W << 16); m(0x0204, (uint32_t)H << 16);
    m(0x0210, SURF); m(0x0214, ZETA);
    for (i = 0; i < 16; i++)
        mf(0x0680 + 4 * i, I[i]);                  /* composite: positions are pixels */
    m(0x1720, POS); m(0x1760, 2 | (3 << 4) | (12 << 8));
    m(0x172C, COL); m(0x176C, 0 | (4 << 4) | (4 << 8));

    m(0x0358, 0x01010101u);
    m(0x0208, 0x0028); m(0x020C, (W * 4u) << 16 | W * 4u);
    m(0x037C, 0x1D00);                             /* SET_SHADE_MODE: flat */
    scene("triangle", 5, 3, zigzag, 1, in_strip, first, last, off);
    scene("strip", 6, 6, zigzag, 4, in_strip, first, last, off);
    scene("fan", 7, 5, fan, 3, in_fan, fan_first, fan_last, off);
    scene("polygon", 10, 5, fan, 3, in_fan, hub, hub, off);
    scene("quads", 8, 8, quads, 4, in_quads, of_quads, of_quads, off);
    scene("quad strip", 9, 6, zigzag, 4, in_strip, of_qstrip, of_qstrip, off);
    m(0x037C, 0x1D01);                             /* smooth: the switch changes nothing */
    scene("smooth", 6, 6, zigzag, 4, in_strip, first, last, 1);
    if (!s_fail)
        printf("nv2a flat shading%s: ok\n", off ? " off" : "");
    return s_fail ? 1 : 0;
}
