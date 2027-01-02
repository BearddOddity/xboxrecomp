/* State a render back end needs besides the triangles (nv2a_backend.h), seen
 * through a back end that only writes down what it is given:
 *
 *   - polygon offset: the two numbers of SET_POLYGON_OFFSET_* when the switch for
 *     what is drawn is on, 0 when it is off;
 *   - SET_TEXTURE_CONTROL0 and the bump environment registers of each stage;
 *   - what the RECOMP_ switches for logic ops, window clip, texel kill and depth
 *     replacement turn on, run as "switches" with them on, and nothing of it
 *     without;
 *   - visibility tests: which count a draw adds to, when the back end is asked
 *     for it, and what then lands in the title's report.
 *
 * The back end "sees" ten pixels per draw. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nv2a_backend.h"

#define COLOR_AT  0x10000u
#define ZETA_AT   0x20000u
#define POS_AT    0x30000u
#define TEX_AT    0x31000u
#define REPORT_AT 0x32000u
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
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); \
                                       printf("\n"); s_fail++; } } while (0)

/* ---- the back end ---------------------------------------------------------- */

static Nv2aRenderState s_rs;
static Nv2aCombiner    s_comb;
static uint32_t s_control0, s_kill, s_key, s_clear_id, s_draws;
static uint32_t s_seen[64], s_asked[64], s_nasked;  /* by count id; ids asked for, in order */

static void be_clear(const Nv2aSurface *s, const Nv2aRenderState *rs, uint32_t flags,
                     uint32_t argb, uint32_t zstencil)
{
    (void)s; (void)flags; (void)argb; (void)zstencil;
    s_clear_id |= rs->zpass_id;
}

static void be_draw(const Nv2aSurface *s, const Nv2aBatch *b)
{
    (void)s;
    s_draws++;
    s_rs = *b->state;
    if (b->comb)
        s_comb = *b->comb;
    s_control0 = b->stages[1] ? b->stages[1]->control0 : 0;
    s_kill = b->stages[1] ? b->stages[1]->texel_kill : 0;
    s_key = b->stages[1] ? b->stages[1]->color_key : 0;
    if (s_rs.zpass_id < 64)
        s_seen[s_rs.zpass_id] += 10;
}

static uint32_t result(uint32_t id)
{
    if (s_nasked < 64)
        s_asked[s_nasked++] = id;
    return id < 64 ? s_seen[id] : 0;
}

static const Nv2aBackend s_be = { be_clear, be_draw, NULL, NV2A_BACKEND_WANT_PIPELINE, NULL };

/* ---- the title --------------------------------------------------------------- */

static void draw(uint32_t prim)
{
    m(0x17FC, prim); m(0x1810, 2u << 24); m(0x17FC, 0);
}

static void counting(int on) { m(0x17CC, (uint32_t)on); }   /* SET_ZPASS_PIXEL_COUNT_ENABLE */
static void forget(void)     { m(0x17C8, 1); }              /* CLEAR_REPORT_VALUE */

static void report(uint32_t i)                              /* as D3D: "not done" first */
{
    memset(s_mem + REPORT_AT + 16 * i, 0xFF, 16);
    m(0x17D0, 1u << 24 | (REPORT_AT + 16 * i));             /* GET_REPORT */
}

static uint32_t word(uint32_t i, uint32_t w)
{
    uint32_t v;
    memcpy(&v, s_mem + REPORT_AT + 16 * i + 4 * w, 4);
    return v;
}
#define SEEN(i) word(i, 2)
#define DONE(i) (word(i, 3) == 0)

static void offsets(void)
{
    mf(0x0384, 2.5f); mf(0x0388, -3.25f);
    draw(5);
    CHECK(s_rs.poly_offset_scale == 0 && s_rs.poly_offset_bias == 0, "offset off: %g %g",
          s_rs.poly_offset_scale, s_rs.poly_offset_bias);
    m(0x0338, 1);                                           /* for filled triangles */
    draw(5);
    CHECK(s_rs.poly_offset_scale == 2.5f && s_rs.poly_offset_bias == -3.25f, "offset on: %g %g",
          s_rs.poly_offset_scale, s_rs.poly_offset_bias);
    m(0x043C, 64);                                          /* points, 8 pixels */
    draw(1);
    CHECK(s_rs.poly_offset_bias == 0, "a point follows the triangles' switch");
    m(0x0338, 0); m(0x0330, 1);                             /* for points */
    draw(1);
    CHECK(s_rs.poly_offset_bias == -3.25f, "a point's own switch: %g", s_rs.poly_offset_bias);
    draw(5);
    CHECK(s_rs.poly_offset_bias == 0, "a triangle follows the points' switch");
    m(0x0330, 0);
}

static void stages(void)
{
    uint32_t k;

    m(0x1B40, TEX_AT); m(0x1B44, 0x600u | 3u << 20 | 3u << 24 | 1u << 16 | 2u << 4);
    m(0x1B4C, 0x40012340u);
    for (k = 0; k < 6; k++)
        mf(0x1B68 + 4 * k, 1.5f + (float)k);                /* stage 1's matrix, scale, offset */
    m(0x1E70, 1u << 5);                                     /* stage 1 reads its texture */
    draw(5);
    CHECK(s_control0 == 0x40012340u, "stage 1's CONTROL0 is %08X", s_control0);
    for (k = 0; k < 6; k++)
        CHECK(s_comb.bump[1][k] == 1.5f + (float)k && s_comb.bump[0][k] == 0, "bump %u: %g, stage 0 %g",
              k, s_comb.bump[1][k], s_comb.bump[0][k]);
    m(0x1E70, 0);
}

static void visibility(void)
{
    /* No one to ask: what the rasteriser counted, at once, as it always was. */
    counting(1); draw(5); counting(0); report(0);
    CHECK(s_rs.zpass_id == 0 && DONE(0) && SEEN(0) == 0, "no result(): id %u, %u seen",
          s_rs.zpass_id, SEEN(0));

    nv2a_backend_set_zpass_result(result);
    forget();
    draw(5);
    CHECK(s_rs.zpass_id == 0, "a draw outside a test counts towards %u", s_rs.zpass_id);

    /* A test: two draws and a clear. Nobody waits until the walk ends. */
    forget(); counting(1); draw(5); m(0x1D94, 0xF3); draw(5); counting(0); report(1);
    CHECK(s_rs.zpass_id != 0, "a draw in a test has no count");
    CHECK(s_clear_id == 0, "a clear adds to a count");
    CHECK(!DONE(1) && s_nasked == 0, "the report was answered at once");
    /* A second test in the same stretch, of nothing; a third, kept counting. */
    forget(); counting(1); counting(0); report(2);
    forget(); counting(1); draw(5); report(3); draw(5); report(4); counting(0);
    CHECK(s_nasked == 0, "%u counts asked for before the walk ended", s_nasked);
    nv2a_pb_exec_walk_end();
    CHECK(DONE(1) && SEEN(1) == 20, "two draws: %u seen", SEEN(1));
    CHECK(DONE(2) && SEEN(2) == 0, "nothing drawn: %u seen", SEEN(2));
    CHECK(DONE(3) && SEEN(3) == 10 && DONE(4) && SEEN(4) == 20, "a count that goes on: %u, %u",
          SEEN(3), SEEN(4));
    CHECK(s_nasked == 3 && s_asked[0] < s_asked[1] && s_asked[1] < s_asked[2],
          "%u counts asked for, %u %u %u", s_nasked, s_asked[0], s_asked[1], s_asked[2]);
    nv2a_pb_exec_walk_end();
    CHECK(s_nasked == 3, "a count was asked for twice");

    /* A semaphore release comes after the report before it; so does a flip. */
    nv2a_pb_set_semaphore_target(REPORT_AT + 0x800);
    forget(); counting(1); draw(5); counting(0); report(5);
    m(0x1D70, 7);
    CHECK(DONE(5) && SEEN(5) == 10, "at a semaphore: done %d, %u seen", DONE(5), SEEN(5));
    forget(); counting(1); draw(5); counting(0); report(6);
    m(0x0130, 0);
    CHECK(DONE(6) && SEEN(6) == 10, "at a flip: done %d, %u seen", DONE(6), SEEN(6));

    /* A back end that goes away is asked for what it still counts. */
    forget(); counting(1); draw(5); counting(0); report(7);
    nv2a_backend_register(&s_be);
    CHECK(DONE(7) && SEEN(7) == 10, "at a new back end: done %d, %u seen", DONE(7), SEEN(7));
    forget(); counting(1); draw(5); counting(0);
    CHECK(s_rs.zpass_id == 0, "the new back end was given the old one's result()");

    /* More than is kept: nothing is lost. */
    {
        uint32_t i;
        nv2a_backend_set_zpass_result(result);
        forget(); counting(1);
        for (i = 0; i < 700; i++) {
            draw(5);
            report(8);
        }
        counting(0);
        nv2a_pb_exec_walk_end();
        CHECK(DONE(8), "the last of 700 reports is not done");
    }
}

static void switches(int on)
{
    m(0x17BC, 1); m(0x17C0, 0x1506);                        /* logic op XOR */
    m(0x02B4, 1); m(0x02C0, 9u << 16 | 2u); m(0x02E0, 7u << 16 | 3u);   /* window clip, outside */
    m(0x1B4C, 0x40000007u); m(0x0AE4, 0x00112233u);         /* stage 1: alpha kill, key mode 3 */
    m(0x1E70, 1u << 5 | 0x11u << 10 | 0x0Au << 15);         /* stage 3 replaces depth */
    draw(5);
    CHECK(s_rs.logic_op == (on ? 0x1506u : 0), "logic op %X", s_rs.logic_op);
    CHECK(s_rs.window_clip == (on ? 2u : 0), "window clip %u", s_rs.window_clip);
    CHECK(!on || (s_rs.window_clip_rects[0][0] == 2 && s_rs.window_clip_rects[0][1] == 3
                  && s_rs.window_clip_rects[0][2] == 10 && s_rs.window_clip_rects[0][3] == 8),
          "window clip %d %d %d %d", s_rs.window_clip_rects[0][0], s_rs.window_clip_rects[0][1],
          s_rs.window_clip_rects[0][2], s_rs.window_clip_rects[0][3]);
    CHECK(s_kill == (on ? 7u : 0) && (!on || s_key == 0x00112233u), "texel kill %u, key %08X", s_kill, s_key);
    CHECK(s_rs.depth_replace_stage == (on ? 3u : 0), "depth from stage %u", s_rs.depth_replace_stage);
    m(0x17BC, 0); m(0x02B4, 0); m(0x02C0, 0); m(0x02E0, 0); m(0x1B4C, 0); m(0x1E70, 0);
    draw(5);
    CHECK(!s_rs.logic_op && !s_rs.window_clip && !s_rs.depth_replace_stage, "still on: %X %u %u",
          s_rs.logic_op, s_rs.window_clip, s_rs.depth_replace_stage);
}

int main(int argc, char **argv)
{
    static const float I[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    static const float p[3][3] = { {0, 0, 5}, {16, 0, 5}, {16, 16, 5} };
    uint32_t k;

    memcpy(s_mem + POS_AT, p, sizeof p);
    m(0x0200, 16u << 16); m(0x0204, 16u << 16);
    m(0x0208, 0x0028); m(0x020C, 64u << 16 | 64u); m(0x0210, COLOR_AT); m(0x0214, ZETA_AT);
    for (k = 0; k < 16; k++)
        mf(0x0680 + 4 * k, I[k]);
    m(0x1E94, 0);
    m(0x1720, POS_AT); m(0x1760, 2 | (3 << 4) | (12 << 8));
    m(0x0288, 4u); m(0x028C, 0x20u << 8);
    nv2a_backend_register(&s_be);
    offsets();
    stages();
    switches(argc > 1 && !strcmp(argv[1], "switches"));
    visibility();
    CHECK(s_draws > 20, "only %u draws arrived", s_draws);
    if (!s_fail)
        printf("nv2a backend state: ok\n");
    return s_fail ? 1 : 0;
}
