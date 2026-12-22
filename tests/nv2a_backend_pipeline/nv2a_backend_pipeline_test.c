/* What the executor hands a render back end that asks for more than
 * "triangles in surface pixels, texture x diffuse" (nv2a_backend.h):
 *
 *   - P8 textures: the palette rides along in Nv2aTexture, and
 *     nv2a_backend_decode_texture reads it;
 *   - NV2A_BACKEND_WANT_PIPELINE: per-vertex colours, fog and the four
 *     stages' coordinates (texel-addressed ones normalised), the stage
 *     textures and the combiner registers; a back end without the flag gets
 *     none of it;
 *   - NV2A_BACKEND_CLIPS_HOMOGENEOUS: a triangle reaching behind the eye
 *     arrives whole, with the signed 1/w, instead of cut at the near plane;
 *   - NV2A_BACKEND_GPU_VERTEX_PROGRAMS: a program batch arrives
 *     untransformed (draw_vp) as an indexed triangle list over its distinct
 *     vertices, with only the inputs the program reads, an absent input at
 *     its current value, the program up to FINAL and the constants; strips
 *     follow RECOMP_STRIP_ALT_WINDING as the CPU route does; indices past
 *     64 K and back ends without the flag take the CPU route;
 *   - d3d8_mip_level: where a mip level of a swizzled or DXT texture starts;
 *   - the clip rectangle's origin, and the rectangle a clear fills;
 *   - NV2A_BACKEND_CUBE_MAPS: a cube-map stage arrives with its face stride;
 *     a back end without the flag gets the stage off, as before;
 *   - a row pitch only for a texel-addressed (linear) texture: a swizzled or
 *     DXT one bound after a linear one keeps pitch 0 and its mip levels.
 *
 * Guest memory is a buffer addressed by the offsets a title would use. */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nv2a_backend.h"
#include "d3d/d3d8_swizzle.h"

#define MEM_BYTES 0x200000u
static uint8_t s_mem[MEM_BYTES];

/* ---- what the executor expects the runtime to provide ------------------ */
ptrdiff_t xbox_GetMemoryOffset(void) { return (ptrdiff_t)s_mem; }
uint32_t g_xbox_image_lo, g_xbox_image_hi;
uint32_t g_xbox_stack_base, g_xbox_stack_size;
uint32_t xbox_ContiguousAllocatedBytes(void) { return 0; }
void xbox_FramebufferWindowSet(uint32_t va, uint32_t pitch) { (void)va; (void)pitch; }
void xbox_FramebufferWindowSetAA(uint32_t sy) { (void)sy; }
uint32_t xbox_Nv2aFenceWordVa(void) { return 0; }
/* The D3D semaphore hooks: an executor that tracks the title's GPU
 * semaphore calls them, one that does not leaves them unused. */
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
int xbox_Nv2aPgraphRaise(uint32_t addr, uint32_t data) { (void)addr; (void)data; return 0; }
int xbox_Nv2aPgraphWaitAck(uint32_t timeout_ms) { (void)timeout_ms; return 1; }
volatile uint32_t *xbox_Nv2aRegPtr(uint32_t offset) { (void)offset; return NULL; }

extern void nv2a_pb_exec_method(uint32_t subch, uint32_t method, uint32_t param);
static void m(uint32_t method, uint32_t param) { nv2a_pb_exec_method(0, method, param); }
static uint32_t f2u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static void mf(uint32_t method, float f) { m(method, f2u(f)); }
static void put32(uint32_t at, uint32_t v) { memcpy(s_mem + at, &v, 4); }
static void putf(uint32_t at, float f) { memcpy(s_mem + at, &f, 4); }

static int s_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); s_fail = 1; } } while (0)
static int near_(float a, float b) { return fabsf(a - b) < 1e-4f; }

/* ---- the recording back end -------------------------------------------- */
#define MAXV 64
static struct {
    int draws, draw_vps;
    uint32_t count;
    Nv2aVertex v[MAXV];
    int has_ex, has_comb, has_tex;
    Nv2aVertexEx ex[MAXV];
    int stage_on[4];
    Nv2aTexture stage[4], tex;
    Nv2aCombiner comb;
    uint32_t surface_format;
    uint32_t clip_x, clip_y, clip_w, clip_h;
    int clears;
    uint32_t clear_flags, clear_rect[4];
    /* draw_vp */
    uint32_t vcount, icount, mask, plen;
    float attrs[MAXV * 16];
    uint32_t idx[MAXV * 3];
    uint32_t prog0[4];
    float c97[4];
    int vp_stage_on[4];
    float tex_scale[4][2];
} R;

static void be_clear(const Nv2aSurface *s, const Nv2aRenderState *rs, uint32_t f,
                     uint32_t argb, uint32_t zs)
{
    (void)rs; (void)argb; (void)zs;
    R.clears++;
    R.clear_flags = f;
    R.clear_rect[0] = s->clear_x0; R.clear_rect[1] = s->clear_y0;
    R.clear_rect[2] = s->clear_x1; R.clear_rect[3] = s->clear_y1;
}
static void be_flip(void) {}

static void be_draw(const Nv2aSurface *s, const Nv2aBatch *b)
{
    int i;
    R.surface_format = s->format;
    R.clip_x = s->clip_x; R.clip_y = s->clip_y;
    R.clip_w = s->width;  R.clip_h = s->height;
    R.draws++;
    R.count = b->count;
    memcpy(R.v, b->vertices, (b->count < MAXV ? b->count : MAXV) * sizeof *R.v);
    R.has_ex = b->ex != NULL;
    if (b->ex)
        memcpy(R.ex, b->ex, (b->count < MAXV ? b->count : MAXV) * sizeof *R.ex);
    R.has_comb = b->comb != NULL;
    if (b->comb)
        R.comb = *b->comb;
    for (i = 0; i < 4; i++) {
        R.stage_on[i] = b->stages[i] != NULL;
        if (b->stages[i])
            R.stage[i] = *b->stages[i];
    }
    R.has_tex = b->texture != NULL;
    if (b->texture)
        R.tex = *b->texture;
}

static void be_draw_vp(const Nv2aSurface *s, const Nv2aVpBatch *b)
{
    int i;
    uint32_t floats = 0;
    (void)s;
    for (i = 0; i < 16; i++)
        floats += (b->attr_mask >> i & 1u) * 4u;
    R.draw_vps++;
    R.vcount = b->vertex_count;
    R.icount = b->index_count;
    R.mask = b->attr_mask;
    R.plen = b->program_len;
    memcpy(R.prog0, b->program[0], sizeof R.prog0);
    memcpy(R.attrs, b->attrs, (b->vertex_count < MAXV ? b->vertex_count : MAXV) * floats * sizeof(float));
    memcpy(R.idx, b->indices, (b->index_count < MAXV * 3 ? b->index_count : MAXV * 3) * sizeof(uint32_t));
    memcpy(R.c97, b->constants[97], sizeof R.c97);
    for (i = 0; i < 4; i++) {
        R.vp_stage_on[i] = b->stages[i] != NULL;
        R.tex_scale[i][0] = b->tex_scale[i][0];
        R.tex_scale[i][1] = b->tex_scale[i][1];
    }
}

static Nv2aBackend s_be = { be_clear, be_draw, be_flip, 0, be_draw_vp };

static void use(uint32_t flags)
{
    memset(&R, 0, sizeof R);
    s_be.flags = flags;
    nv2a_backend_register(&s_be);
}

/* ---- vertex programs ----------------------------------------------------- */
#define SWZ 0x1B
/* One instruction (layout in nv2a_vsh_interp.c): mac op, sources A and C as
 * (mux, temp register), the shared input and constant indices, the output. */
static void ins(uint32_t w[4], int mac, int amux, int areg, int cmux, int creg,
                int vin, int cidx, int oaddr, int final)
{
    w[0] = 0;
    w[1] = (uint32_t)mac << 21 | (uint32_t)cidx << 13 | (uint32_t)vin << 9 | SWZ;
    w[2] = (uint32_t)areg << 28 | (uint32_t)amux << 26 | SWZ << 17 | SWZ << 2
         | (uint32_t)(creg >> 2);
    w[3] = (uint32_t)(creg & 3) << 30 | (uint32_t)cmux << 28 | 0xFu << 12
         | 1u << 11 | (uint32_t)oaddr << 3 | (uint32_t)final;
}

static void load_program(uint32_t p[][4], int n)
{
    int i, k;
    m(0x1E9C, 0);
    for (i = 0; i < n; i++)
        for (k = 0; k < 4; k++)
            m(0x0B00 + 4u * (uint32_t)k, p[i][k]);
    m(0x1EA0, 0);
}

static void constant(uint32_t c, float x, float y, float z, float w)
{
    m(0x1EA4, c);
    mf(0x0B80, x); mf(0x0B84, y); mf(0x0B88, z); mf(0x0B8C, w);
}

static void draw_idx(uint32_t prim, const uint32_t *ix, int n)
{
    int i;
    m(0x17FC, prim);
    for (i = 0; i < n; i++)
        m(0x1808, ix[i]);
    m(0x17FC, 0);
}

#define POS   0x10000u     /* float3, stride 12 */
#define DIFF  0x20000u     /* D3DCOLOR */
#define TC0   0x30000u     /* float2 */
#define TC1   0x38000u     /* float2 */
#define TEX0  0x40000u
#define TEX1  0x48000u
#define PAL   0x50000u
#define SURF  0x60000u
#define BIGPOS 0x100000u   /* positions for indices near 70000: stride 4 */

int main(void)
{
    const char *alt = getenv("RECOMP_STRIP_ALT_WINDING");
    int alt_on = alt && strcmp(alt, "0") != 0;
    uint32_t i;

    m(0x0208, 0x0008);                       /* SET_SURFACE_FORMAT: A8R8G8B8 */
    m(0x0200, 640u << 16);
    m(0x0204, 480u << 16);
    m(0x020C, 2560);
    m(0x0210, SURF);

    /* ── P8: the palette reaches the back end and the decoder ──────────── */
    for (i = 0; i < 256; i++)
        put32(PAL + 4 * i, 0xFF000000u | i * 0x010203u);
    memset(s_mem + TEX0, 7, 16);             /* 4x4 P8, every texel index 7 */
    {
        Nv2aTexture t;
        uint32_t out[16], k, ok = 1;
        memset(&t, 0, sizeof t);
        t.offset = TEX0; t.width = 4; t.height = 4; t.color = 0x0B;
        t.palette = PAL; t.palette_len = 256; t.levels = 1;
        CHECK(nv2a_backend_decode_texture(&t, out));
        for (k = 0; k < 16; k++)
            ok &= out[k] == (0xFF000000u | 7u * 0x010203u);
        CHECK(ok);
    }
    use(0);
    m(0x1B00, TEX0);
    m(0x1B04, (0x0Bu << 8) | (1u << 16) | (2u << 20) | (2u << 24));   /* P8 4x4 */
    m(0x1B20, PAL | (1u << 2));              /* palette, 128 entries */
    /* A pre-transformed (screen-space) triangle with texture coordinates. */
    putf(POS + 0, 10); putf(POS + 4, 10); putf(POS + 8, 0.5f);
    putf(POS + 12, 200); putf(POS + 16, 10); putf(POS + 20, 0.5f);
    putf(POS + 24, 10); putf(POS + 28, 200); putf(POS + 32, 0.5f);
    for (i = 0; i < 3; i++) {
        put32(DIFF + 4 * i, 0x80402010u);
        putf(TC0 + 8 * i, (float)i); putf(TC0 + 8 * i + 4, 2.0f);
        putf(TC1 + 8 * i, 4.0f * (float)i); putf(TC1 + 8 * i + 4, 8.0f);
    }
    m(0x1720, POS);  m(0x1760, 2 | (3 << 4) | (12 << 8));
    m(0x172C, DIFF); m(0x176C, 0 | (4 << 4) | (4 << 8));
    m(0x1744, TC0);  m(0x1784, 2 | (2 << 4) | (8 << 8));            /* attr 9 */
    m(0x1748, TC1);  m(0x1788, 2 | (2 << 4) | (8 << 8));            /* attr 10 */
    {
        static const uint32_t tri[3] = { 0, 1, 2 };
        draw_idx(5, tri, 3);
    }
    CHECK(R.draws == 1 && R.count == 3);
    CHECK(R.surface_format == 0x0008);       /* the surface format word */
    CHECK(R.has_tex && R.tex.palette == PAL && R.tex.palette_len == 128);
    CHECK(!R.has_ex && !R.has_comb && !R.stage_on[0]);   /* not asked for */

    /* ── WANT_PIPELINE: colours, coordinates, stages, combiners ────────── */
    use(NV2A_BACKEND_WANT_PIPELINE);
    m(0x1B04, (0x06u << 8) | (1u << 16) | (3u << 20) | (3u << 24));   /* stage 0: A8R8G8B8 8x8 */
    m(0x1B40, TEX1);                                                    /* stage 1: linear 16x8 */
    m(0x1B44, (0x12u << 8) | (1u << 16));
    m(0x1B50, 64u << 16);                    /* CONTROL1: pitch 64 */
    m(0x1B5C, (16u << 16) | 8u);             /* IMAGE_RECT */
    m(0x1E70, 1u | (1u << 5));               /* stage program: 2D, 2D */
    m(0x17F8, 0x4321u);                      /* SET_SHADER_CLIP_PLANE_MODE */
    m(0x02A8, 0x11223344u);                  /* SET_FOG_COLOR */
    m(0x1E78, 0x00000021u);                  /* SET_SHADER_OTHER_STAGE_INPUT */
    {
        static const uint32_t tri[3] = { 0, 1, 2 };
        draw_idx(5, tri, 3);
    }
    CHECK(R.draws == 1 && R.count == 3);
    CHECK(R.has_ex && R.has_comb);
    if (R.has_ex) {
        CHECK(near_(R.ex[1].d0[0], 0x40 / 255.0f) && near_(R.ex[1].d0[3], 0x80 / 255.0f));
        CHECK(near_(R.ex[1].d1[0], 0.0f) && near_(R.ex[1].d1[3], 1.0f));
        CHECK(near_(R.ex[1].fog, 1.0f));                       /* fog off */
        CHECK(near_(R.ex[2].t[0][0], 2.0f) && near_(R.ex[2].t[0][1], 2.0f));   /* swizzled: as given */
        CHECK(near_(R.ex[2].t[1][0], 0.5f) && near_(R.ex[2].t[1][1], 1.0f));   /* linear: 8/16, 8/8 */
    }
    CHECK(R.stage_on[0] && R.stage_on[1] && !R.stage_on[2] && !R.stage_on[3]);
    CHECK(R.stage[0].offset == TEX0 && R.stage[0].color == 0x06 && R.stage[0].width == 8);
    CHECK(R.stage[1].offset == TEX1 && R.stage[1].pitch == 64 && R.stage[1].width == 16
       && R.stage[1].height == 8 && R.stage[1].levels == 1);
    CHECK(R.comb.stage_program == (1u | (1u << 5)));
    CHECK(R.comb.fog_color == 0x11223344u && R.comb.other_stage_input == 0x21u);
    CHECK(R.comb.clip_plane_mode == 0x4321u);
    /* A stage whose shader stage takes no texture is off, even with a texture
     * still bound to it. */
    m(0x1E70, 1u);                           /* stage 0: 2D, stage 1: none */
    use(NV2A_BACKEND_WANT_PIPELINE);
    {
        static const uint32_t tri[3] = { 0, 1, 2 };
        draw_idx(5, tri, 3);
    }
    CHECK(R.draws == 1 && R.stage_on[0] && !R.stage_on[1]);
    if (R.has_ex)
        CHECK(near_(R.ex[2].t[1][0], 8.0f));   /* not normalised by a stage that is off */

    /* ── fixed function, perspective: one vertex behind the eye ─────────── */
    {
        /* clip = (100 x + 320 z?, ...): x, y scaled by 100 and shifted to the
         * middle through w = z, so the divide lands them on the surface. */
        static const float M[16] = { 100, 0, 320, 0,   0, 100, 240, 0,
                                     0, 0, 0.5f, 0,    0, 0, 1, 0 };
        static const uint32_t tri[3] = { 0, 1, 2 };
        for (i = 0; i < 16; i++)
            mf(0x0680 + 4 * i, M[i]);
        m(0x1E94, 0);                        /* fixed function */
        m(0x1E70, 0);                        /* no texture stages */
        putf(POS + 0, -1); putf(POS + 4, -1); putf(POS + 8, 2);
        putf(POS + 12, 1); putf(POS + 16, -1); putf(POS + 20, 2);
        putf(POS + 24, 0); putf(POS + 28, 1); putf(POS + 32, -1);   /* behind: w = -1 */

        use(0);
        draw_idx(5, tri, 3);
        {
            int all_front = 1;
            for (i = 0; i < R.count && i < MAXV; i++)
                all_front &= R.v[i].rhw > 0.0f;
            CHECK(R.draws == 1 && R.count >= 3 && all_front);  /* cut at the near plane */
        }
        use(NV2A_BACKEND_CLIPS_HOMOGENEOUS);
        draw_idx(5, tri, 3);
        CHECK(R.draws == 1 && R.count == 3);
        CHECK(R.v[0].rhw > 0.0f && R.v[1].rhw > 0.0f && near_(R.v[2].rhw, -1.0f));
        CHECK(near_(R.v[0].x, 320.0f - 50.0f) && near_(R.v[0].y, 240.0f - 50.0f));
    }

    /* ── GPU vertex programs ──────────────────────────────────────────── */
    {
        /* oPos = v0 * c[96] + c[97]; oD0 = v3; oT0 = v4 (no array: its
         * current value). Each input is read through another source (A, B,
         * C), so all three count towards the inputs handed over. */
        uint32_t p[4][4];
        static const uint32_t strip[5] = { 5, 6, 7, 8, 6 };
        uint32_t want[9] = { 0, 1, 2,  1, 2, 3,  2, 3, 1 };
        const float *a;

        ins(p[0], 4, 2, 0, 3, 0, 0, 96, 0, 0);       /* MAD: A v0, B c[96], C c[96]... */
        p[0][2] |= 3u << 11;                         /* B: constant */
        ins(p[1], 3, 1, 12, 3, 0, 0, 97, 0, 0);      /* ADD oPos = R12 + c[97] */
        ins(p[2], 2, 3, 0, 0, 0, 3, 98, 3, 0);       /* MUL oD0 = c[98] (1) * v3 ... */
        p[2][2] |= 2u << 11;                         /* ... v3 through B */
        ins(p[3], 3, 1, 0, 2, 0, 4, 0, 9, 1);        /* ADD oT0 = R0 (0) + v4 through C, FINAL */
        load_program(p, 4);
        constant(96, 2.0f, 2.0f, 1.0f, 1.0f);
        constant(97, 0.0f, 0.0f, 0.0f, 0.0f);
        constant(98, 1.0f, 1.0f, 1.0f, 1.0f);
        m(0x1E94, 2);                                /* program */
        for (i = 0; i < 10; i++) {
            putf(POS + 12 * i, 10.0f + 20.0f * (float)i);
            putf(POS + 12 * i + 4, 10.0f + 10.0f * (float)(i & 1));
            putf(POS + 12 * i + 8, 0.5f);
            put32(DIFF + 4 * i, 0xFF000000u | i);
        }
        m(0x1A40, f2u(0.25f)); m(0x1A44, f2u(0.5f)); m(0x1A48, f2u(0.75f)); m(0x1A4C, f2u(1.0f));
        m(0x1770, 2);                                /* attr 4: no array */

        use(NV2A_BACKEND_GPU_VERTEX_PROGRAMS);
        draw_idx(6, strip, 5);                       /* triangle strip */
        CHECK(R.draw_vps == 1 && R.draws == 0);
        CHECK(R.mask == ((1u << 0) | (1u << 3) | (1u << 4)));
        CHECK(R.plen == 4 && memcmp(R.prog0, p[0], sizeof R.prog0) == 0);
        CHECK(R.vcount == 4 && R.icount == 9);
        if (alt_on) {                                /* odd triangle (7,6,8) */
            want[3] = 2; want[4] = 1; want[5] = 3;
        }
        CHECK(memcmp(R.idx, want, sizeof want) == 0);
        a = R.attrs;                                 /* vertex 0 is index 5: v0, v3, v4 */
        CHECK(near_(a[0], 110.0f) && near_(a[1], 20.0f) && near_(a[2], 0.5f) && near_(a[3], 1.0f));
        CHECK(near_(a[6], 5.0f / 255.0f) && near_(a[7], 1.0f));   /* v3 = D3DCOLOR 0xFF000005: b, a */
        CHECK(near_(a[8], 0.25f) && near_(a[9], 0.5f) && near_(a[10], 0.75f) && near_(a[11], 1.0f));
        CHECK(near_(R.attrs[12 * 3], 170.0f));       /* vertex 3 is index 8 */

        /* Constants as loaded. */
        constant(97, 3.0f, 4.0f, 0.0f, 0.0f);
        use(NV2A_BACKEND_GPU_VERTEX_PROGRAMS);
        draw_idx(6, strip, 5);
        CHECK(R.draw_vps == 1 && near_(R.c97[0], 3.0f) && near_(R.c97[1], 4.0f));
        CHECK(R.vcount == 4 && R.icount == 9);     /* gathered afresh for this batch */
        CHECK(near_(R.attrs[0], 110.0f) && near_(R.attrs[8], 0.25f));

        /* A back end without the flag: the CPU runs the program. */
        use(0);
        draw_idx(6, strip, 5);
        CHECK(R.draw_vps == 0 && R.draws == 1);

        /* Indices past 64 K: the CPU route. */
        for (i = 0; i < 3; i++) {
            putf(BIGPOS + 12 * (70000 + i) - 12 * 70000, 50.0f + 40.0f * (float)i);
            putf(BIGPOS + 12 * (70000 + i) - 12 * 70000 + 4, 50.0f + 30.0f * (float)(i == 2));
            putf(BIGPOS + 12 * (70000 + i) - 12 * 70000 + 8, 0.5f);
        }
        m(0x1720, BIGPOS - 12u * 70000u);
        {
            static const uint32_t big[3] = { 70000, 70001, 70002 };
            use(NV2A_BACKEND_GPU_VERTEX_PROGRAMS);
            draw_idx(5, big, 3);
            CHECK(R.draw_vps == 0 && R.draws == 1 && R.count == 3);
        }
        m(0x1720, POS);
    }

    /* ── the surface format word, as written: swizzled 8x8, Z16 ──────── */
    use(0);
    m(0x1760, 2 | (3 << 4) | (12 << 8));     /* pre-transformed positions */
    m(0x0208, 0x08u | (1u << 4) | (2u << 8) | (3u << 16) | (3u << 24));
    {
        static const uint32_t tri[3] = { 0, 1, 2 };
        draw_idx(5, tri, 3);
    }
    CHECK(R.draws == 1 && R.surface_format == 0x03030218u);

    /* ── the clip's origin, and what a clear fills ─────────────────────── */
    /* Swizzled 8x8: CLEAR_RECT when both halves were sent, cut to 8x8. */
    m(0x0200, 0u | (8u << 16));
    m(0x0204, 0u | (8u << 16));
    m(0x1D98, 2u | (20u << 16));             /* x 2 .. 20 */
    m(0x1D9C, 1u | (5u << 16));              /* y 1 .. 5 */
    m(0x1D94, 0xF0);                         /* CLEAR_SURFACE: colour */
    CHECK(R.clears == 1 && R.clear_flags == 0xF0);
    CHECK(R.clear_rect[0] == 2 && R.clear_rect[1] == 1
       && R.clear_rect[2] == 8 && R.clear_rect[3] == 6);
    m(0x0208, 0x0008);
    /* Linear: the clip, wherever it starts. */
    m(0x0200, 16u | (100u << 16));           /* x 16, width 100 */
    m(0x0204, 8u | (50u << 16));             /* y 8, height 50 */
    use(0);
    m(0x1D94, 0xF3);
    CHECK(R.clears == 1 && R.clear_rect[0] == 16 && R.clear_rect[1] == 8
       && R.clear_rect[2] == 116 && R.clear_rect[3] == 58);
    {
        static const uint32_t tri[3] = { 0, 1, 2 };
        draw_idx(5, tri, 3);
    }
    CHECK(R.draws == 1 && R.clip_x == 16 && R.clip_y == 8 && R.clip_w == 100 && R.clip_h == 50);
    m(0x0200, 640u << 16);
    m(0x0204, 480u << 16);

    /* ── cube maps: only to a back end that asks ───────────────────────── */
    m(0x1B00, TEX0);
    m(0x1B04, (1u << 2) | (0x06u << 8) | (2u << 16) | (3u << 20) | (3u << 24));  /* cube, 8x8, 2 levels */
    m(0x1E70, 3u);                           /* stage 0: CUBEMAP */
    {
        static const uint32_t tri[3] = { 0, 1, 2 };
        use(NV2A_BACKEND_WANT_PIPELINE);
        draw_idx(5, tri, 3);
        CHECK(R.draws == 1 && !R.stage_on[0]);
        use(NV2A_BACKEND_WANT_PIPELINE | NV2A_BACKEND_CUBE_MAPS);
        draw_idx(5, tri, 3);
        CHECK(R.draws == 1 && R.stage_on[0]);
        CHECK(R.stage[0].cube == 1 && R.stage[0].width == 8 && R.stage[0].levels == 2);
        CHECK(R.stage[0].face_stride == 384);     /* 256 + 64, to 128 bytes */
    }
    m(0x1B04, (0x06u << 8) | (1u << 16) | (3u << 20) | (3u << 24));   /* 2D again */
    {
        static const uint32_t tri[3] = { 0, 1, 2 };
        use(NV2A_BACKEND_WANT_PIPELINE | NV2A_BACKEND_CUBE_MAPS);
        draw_idx(5, tri, 3);
        CHECK(R.draws == 1 && R.stage_on[0] && R.stage[0].cube == 0 && R.stage[0].face_stride == 0);
    }
    m(0x1E70, 0);

    /* ── a row pitch only for a texel-addressed texture ─────────────────── */
    /* CONTROL1 keeps the pitch the last linear texture wrote; a swizzled or
     * DXT texture bound after it has no pitch and keeps its mip levels. */
    m(0x1B00, TEX0);
    m(0x1B10, 640u << 16);                   /* stage 0 CONTROL1: pitch 640 */
    m(0x1E70, 1u);                           /* stage 0: 2D */
    {
        static const uint32_t tri[3] = { 0, 1, 2 };
        static const struct { uint32_t word, color, pitch, levels; } k[3] = {
            { (0x0Fu << 8) | (3u << 16) | (4u << 20) | (4u << 24), 0x0F, 0, 3 },   /* DXT5 16x16 */
            { (0x06u << 8) | (2u << 16) | (3u << 20) | (3u << 24), 0x06, 0, 2 },   /* A8R8G8B8 8x8 */
            { (0x12u << 8) | (1u << 16), 0x12, 640, 1 },                           /* linear */
        };
        int j, flags;
        m(0x1B1C, (16u << 16) | 8u);         /* stage 0 IMAGE_RECT, for the linear one */
        for (j = 0; j < 3; j++) {
            m(0x1B04, k[j].word);
            for (flags = 0; flags < 2; flags++) {
                use(flags ? NV2A_BACKEND_WANT_PIPELINE : 0u);
                draw_idx(5, tri, 3);
                CHECK(R.draws == 1 && R.has_tex && R.tex.color == k[j].color);
                CHECK(R.tex.pitch == k[j].pitch && R.tex.levels == k[j].levels);
                if (flags) {
                    CHECK(R.stage_on[0] && R.stage[0].color == k[j].color);
                    CHECK(R.stage[0].pitch == k[j].pitch && R.stage[0].levels == k[j].levels);
                }
            }
        }
    }
    m(0x1B10, 0);
    m(0x1E70, 0);

    /* ── mip levels ───────────────────────────────────────────────────── */
    {
        uint32_t off, w, h;
        CHECK(d3d8_mip_level(0x0C, 64, 64, 2, &off, &w, &h) && off == 2048 + 512 && w == 16 && h == 16);
        CHECK(d3d8_mip_level(0x06, 8, 4, 3, &off, &w, &h) && off == 128 + 32 + 8 && w == 1 && h == 1);
        CHECK(d3d8_mip_level(0x0C, 4, 4, 2, &off, &w, &h) && off == 16 && w == 1 && h == 1);
        CHECK(d3d8_mip_level(0x0B, 16, 8, 1, &off, &w, &h) && off == 128 && w == 8 && h == 4);
        CHECK(d3d8_mip_level(0x06, 4, 16, 3, &off, &w, &h) && off == 256 + 64 + 16 && w == 1 && h == 2);
        CHECK(!d3d8_mip_level(0xFF, 8, 8, 1, &off, &w, &h));
    }

    nv2a_backend_register(NULL);
    printf(s_fail ? "FAIL\n" : "PASS\n");
    return s_fail;
}
