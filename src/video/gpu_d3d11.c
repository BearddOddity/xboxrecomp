/*
 * gpu_d3d11.c -- the NV2A pushbuffer executor's Direct3D 11 back end.
 *
 * RECOMP_GPU_BACKEND=d3d11 (opt-in, Windows). The executor (nv2a_pb_exec.c)
 * still decodes everything a title asks of the GPU; with this registered it
 * hands the decoded work here (nv2a_backend.h) and the host GPU draws it,
 * instead of the CPU rasteriser drawing into guest memory.
 *
 *   - Asks for the whole pixel pipeline (NV2A_BACKEND_WANT_PIPELINE), clips
 *     in homogeneous space itself (CLIPS_HOMOGENEOUS), runs vertex programs
 *     on the GPU (GPU_VERTEX_PROGRAMS) and samples cube maps (CUBE_MAPS).
 *     The shaders are written by gpu_hlsl.c: the register combiners as one
 *     interpreter shader, each vertex program as its own vertex shader.
 *     Drawing is cut at the clip rectangle, as the CPU rasteriser cuts it.
 *   - Colour surfaces are render targets keyed by guest address and shape;
 *     a title that reuses one block of memory for targets of several sizes
 *     keeps them all. A new one starts from guest memory unless its first
 *     use is a clear of all of it; one the title's CPU wrote is uploaded
 *     again (its guest bytes are compared once a frame). At each flip the
 *     surface the executor hands the window (the largest drawn since the
 *     last flip) is read back into guest memory, so the framebuffer window,
 *     frame dumps and anything else that reads the frame work unchanged.
 *     Other targets stay on the GPU: a texture inside one, in its layout,
 *     samples the target itself (a part of a linear target through a
 *     coordinate scale and offset); a texture that reads one in another
 *     layout reads it back first.
 *   - Depth surfaces are D24S8 by zeta address and size; the depths go along
 *     when a title uses one with a lower or higher surface. Window z is stored
 *     as z / (2^24 - 1) for Z24S8 and Z16 alike, which keeps the order and
 *     the steps of both. Clears fill the rectangle the CPU rasteriser fills.
 *     A pass with no colour surface draws depth alone (a shadow map), and a
 *     depth texture at a depth surface's address compares with that surface.
 *     One read as a linear 32-bit colour gives its words; the stencil reads 0.
 *   - Textures: DXT uploaded as BC1-3, 32-bit formats copied, the rest
 *     decoded with nv2a_backend_decode_texture; each mip level the title
 *     stored (a level that cannot be decoded ends the chain), cached by
 *     address and format and refreshed when their guest bytes change
 *     (checked once a frame). Cube faces the title drew as targets are
 *     copied in on the GPU.
 *   - Culling follows the title only with RECOMP_STRIP_ALT_WINDING on: the
 *     executor hands strips over with alternate triangles reversed only then,
 *     and the CPU rasteriser never culls.
 *   - Visibility tests are occlusion queries, read when the executor asks.
 *   - Every 5 s it logs what it drew, why targets were read back or
 *     uploaded, the textures re-made most, and where the time went.
 *
 * Everything runs on the executor's thread, as the interface promises; only
 * gpu_d3d11_backend_start() may run elsewhere, before any drawing. If the
 * device cannot be made, the back end is not registered and the CPU
 * rasteriser draws as before; if it is lost later, the back end unregisters
 * itself at the next flip.
 */
#if defined(_WIN32)
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <d3dcompiler.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpu_d3d11.h"
#include "gpu_hlsl.h"
#include "gpu_ring.h"
#include "kernel/nv2a_backend.h"
#include "d3d/d3d8_swizzle.h"

/* The device asked for first. A test builds this file with the software one. */
#ifndef GPU_D3D11_DRIVER
#define GPU_D3D11_DRIVER D3D_DRIVER_TYPE_HARDWARE
#endif

extern ptrdiff_t xbox_GetMemoryOffset(void);

static uint8_t *guest(uint32_t va)
{
    return (uint8_t *)((uintptr_t)va + (uintptr_t)xbox_GetMemoryOffset());
}

#define LOG(...) do { fprintf(stderr, "  [GPU-D3D11] " __VA_ARGS__); fflush(stderr); } while (0)
/* The 5 s counts, printed at a flip on the executor thread: through the
 * executor's report writer, so the title's frame does not wait on stderr. */
extern void nv2a_pb_exec_log(const char *fmt, ...);
#define STAT_LOG(...) nv2a_pb_exec_log("  [GPU-D3D11] " __VA_ARGS__)

static ID3D11Device          *s_dev;
static ID3D11DeviceContext   *s_ctx;
static ID3D11VertexShader    *s_vs_screen, *s_vs_quad;
static ID3D11GeometryShader  *s_gs_cull;
static ID3D11PixelShader     *s_ps_comb[2][3], *s_ps_fill, *s_ps_depth;
static ID3D11InputLayout     *s_layout_screen;
static ID3D11Buffer          *s_cb_draw, *s_cb_comb, *s_cb_vpc;
/* Vertex and index data, appended draw after draw (gpu_ring.h). */
typedef struct {
    ID3D11Buffer *b;
    uint32_t      size, pos;
    UINT          bind;
} Ring;
#define RING_MIN (4u << 20)
static Ring s_vbr = { NULL, 0, 0, D3D11_BIND_VERTEX_BUFFER };
static Ring s_ibr = { NULL, 0, 0, D3D11_BIND_INDEX_BUFFER };
static ID3D11RasterizerState *s_raster;
static ID3D11BlendState      *s_blend_off;
static ID3D11DepthStencilState *s_depth_off;
static int      s_cull_ok;          /* RECOMP_STRIP_ALT_WINDING: strips wind as on hardware */
static uint32_t s_frame = 1;        /* flips seen; 0 means "never" below */
static int      s_lost;             /* the device was removed */

/* Counters for the report every 300 flips. */
static struct {
    uint64_t draws, vp_draws, tris, tex_made, tex_redone;
    uint64_t rb[4], up[2];              /* read-backs and uploads by why (RB_*, UP_*) */
    uint64_t rt_reads, rt_copies, cube_copies;
    uint64_t compiles, skipped, ticks;
    uint64_t ring_wraps, cb_written, cb_same;
    uint64_t occ, t_occ;                /* visibility tests answered, and the wait */
    uint64_t t_decode, t_readback, t_upload, t_hash;   /* QueryPerformanceCounter ticks */
} s_stat;

/* ---- small helpers ------------------------------------------------------ */

static uint64_t hash_bytes(const uint8_t *p, size_t n)
{
    uint64_t h = 0xcbf29ce484222325ull;
    size_t i = 0;

    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        memcpy(&w, p + i, 8);
        h = (h ^ w) * 0x100000001b3ull;
        h ^= h >> 29;
    }
    for (; i < n; i++)
        h = (h ^ p[i]) * 0x100000001b3ull;
    return h ? h : 1;
}

static void argb_to_rgba(uint32_t c, float o[4])
{
    o[0] = (float)((c >> 16) & 0xFF) / 255.0f;
    o[1] = (float)((c >> 8) & 0xFF) / 255.0f;
    o[2] = (float)(c & 0xFF) / 255.0f;
    o[3] = (float)(c >> 24) / 255.0f;
}

/* Copy a draw's vertex or index data into its ring; *at gets the offset.
 * WRITE_NO_OVERWRITE while it fits after the last draw's data, WRITE_DISCARD
 * when it goes back to the start; a ring too small for one draw is replaced
 * by one twice as big. */
static int ring_fill(Ring *r, const void *data, UINT bytes, UINT align, UINT *at)
{
    D3D11_MAPPED_SUBRESOURCE m;
    uint32_t off;
    int wrap;

    if (!bytes)
        return 0;
    if (!r->b || bytes > r->size) {
        D3D11_BUFFER_DESC d;
        uint32_t n = r->size ? r->size : RING_MIN;
        while (n < bytes)
            n *= 2;
        if (r->b)
            ID3D11Buffer_Release(r->b);
        r->b = NULL;
        r->size = 0;
        memset(&d, 0, sizeof d);
        d.ByteWidth = n;
        d.Usage = D3D11_USAGE_DYNAMIC;
        d.BindFlags = r->bind;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(ID3D11Device_CreateBuffer(s_dev, &d, NULL, &r->b))) {
            r->b = NULL;
            return 0;
        }
        r->size = n;
        r->pos = n;                         /* so the first map discards */
    }
    off = gpu_ring_place(&r->pos, r->size, bytes, align, &wrap);
    if (off == GPU_RING_FULL)
        return 0;
    if (wrap)
        s_stat.ring_wraps++;
    if (FAILED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)r->b, 0,
                                       wrap ? D3D11_MAP_WRITE_DISCARD
                                            : D3D11_MAP_WRITE_NO_OVERWRITE, 0, &m)))
        return 0;
    memcpy((uint8_t *)m.pData + off, data, bytes);
    ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)r->b, 0);
    *at = off;
    return 1;
}

static ID3D11Buffer *cbuffer_make(UINT bytes)
{
    D3D11_BUFFER_DESC d;
    ID3D11Buffer *b = NULL;

    memset(&d, 0, sizeof d);
    d.ByteWidth = bytes;
    d.Usage = D3D11_USAGE_DYNAMIC;
    d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(ID3D11Device_CreateBuffer(s_dev, &d, NULL, &b)))
        return NULL;
    return b;
}

/* What each constant buffer last held. Most draws in a row set the same
 * constants, and a WRITE_DISCARD map per draw costs the driver a fresh copy
 * of the buffer each time, so a buffer is written only when its bytes
 * change. Every write goes through here, so the copies stay true. */
#define CB_SHADOWS 4
static struct {
    ID3D11Buffer *b;
    UINT          bytes;
    uint8_t       data[192 * 16];
} s_cb_shadow[CB_SHADOWS];

static void cbuffer_set(ID3D11Buffer *b, const void *data, UINT bytes)
{
    D3D11_MAPPED_SUBRESOURCE m;
    int i, slot = -1;

    if (!b)
        return;
    for (i = 0; i < CB_SHADOWS; i++) {
        if (s_cb_shadow[i].b == b) {
            slot = i;
            break;
        }
        if (!s_cb_shadow[i].b && slot < 0)
            slot = i;
    }
    if (slot >= 0 && s_cb_shadow[slot].b == b && s_cb_shadow[slot].bytes == bytes
            && !memcmp(s_cb_shadow[slot].data, data, bytes)) {
        s_stat.cb_same++;
        return;
    }
    if (FAILED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)b, 0,
                                       D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        if (slot >= 0 && s_cb_shadow[slot].b == b)
            s_cb_shadow[slot].b = NULL;     /* contents unknown now */
        return;
    }
    memcpy(m.pData, data, bytes);
    ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)b, 0);
    s_stat.cb_written++;
    if (slot >= 0 && bytes <= sizeof s_cb_shadow[slot].data) {
        s_cb_shadow[slot].b = b;
        s_cb_shadow[slot].bytes = bytes;
        memcpy(s_cb_shadow[slot].data, data, bytes);
    } else if (slot >= 0 && s_cb_shadow[slot].b == b) {
        s_cb_shadow[slot].b = NULL;
    }
}

static ID3DBlob *compile_with(const char *src, const char *name, const char *entry,
                              const char *target, UINT flags, const D3D_SHADER_MACRO *defs)
{
    ID3DBlob *code = NULL, *err = NULL;
    HRESULT hr = D3DCompile(src, strlen(src), name, defs, NULL, entry, target,
                            flags, 0, &code, &err);
    if (FAILED(hr)) {
        LOG("%s (%s) did not compile: %s\n", entry, name,
            err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "no message");
        if (err)
            ID3D10Blob_Release(err);
        if (code)
            ID3D10Blob_Release(code);
        return NULL;
    }
    if (err)
        ID3D10Blob_Release(err);
    s_stat.compiles++;
    return code;
}

static ID3DBlob *compile(const char *src, const char *name, const char *entry,
                         const char *target, UINT flags)
{
    return compile_with(src, name, entry, target, flags, NULL);
}

enum { PS_Z, PS_W, PS_REPLACE };            /* where the depth is from */

/* The pixel shader for a batch. All but [0][PS_Z] belong to the executor's opt-in
 * parts and are made when a title first needs one, which takes seconds: a title
 * that needs none starts as fast and draws with the same shader as without them. */
static ID3D11PixelShader *ps_comb(int opt_in, int kind)
{
    static const char *const entry[3] = { "ps_comb", "ps_comb_w", "ps_comb_z" };
    static const D3D_SHADER_MACRO on[] = { { "GPU_OPT_IN", "1" }, { NULL, NULL } };
    static char tried[2][3];
    ID3D11PixelShader **ps = &s_ps_comb[opt_in][kind];

    if (!*ps && !tried[opt_in][kind]) {
        ID3DBlob *code = compile_with(gpu_hlsl_pipeline(), "pipeline", entry[kind], "ps_5_0",
                                      D3DCOMPILE_OPTIMIZATION_LEVEL3, opt_in ? on : NULL);
        tried[opt_in][kind] = 1;
        if (code) {
            if (FAILED(ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(code),
                                                      ID3D10Blob_GetBufferSize(code), NULL, ps)))
                *ps = NULL;
            ID3D10Blob_Release(code);
        }
    }
    return *ps ? *ps : s_ps_comb[0][PS_Z];
}

/* ---- colour surfaces ------------------------------------------------------ */

/* Why a target was read back or uploaded (counted for the 5 s line). */
enum { RB_SHOW, RB_OVERLAP, RB_SAMPLE, RB_EVICT, RB_KINDS };
enum { UP_NEW, UP_CPU, UP_KINDS };

typedef struct {
    uint32_t va, w, h, pitch, bpp, swz;     /* swz: swizzled (w, h powers of two) */
    uint32_t bytes;                          /* the guest bytes it covers */
    ID3D11Texture2D          *tex, *staging, *copy;
    ID3D11RenderTargetView   *rtv;
    ID3D11ShaderResourceView *srv, *copy_srv;
    int      fresh;          /* nothing in it yet: its first use decides what */
    int      dirty;          /* drawn on since its guest bytes were made */
    uint64_t guest_hash;     /* the guest bytes when they last matched it; 0 none */
    uint64_t wseq;           /* order of its last draw or clear; 0 never */
    uint64_t copy_seq;       /* wseq the copy was taken at */
    uint32_t checked;        /* frame the guest bytes were last compared */
    uint32_t used;
} Surf;

/* Every shape a title draws at one address is a surface of its own: a title
 * that reuses one block of memory for targets of several sizes each frame
 * then keeps them all on the GPU instead of reading one back and uploading
 * the next at every switch. */
#define MAX_SURF 96
static Surf  s_surf[MAX_SURF];
static uint64_t s_wseq;
static uint64_t s_rb_seq;    /* read-backs so far */
/* The surface the flip shows, chosen as the executor chooses the one it
 * hands the window (note_drawn): the largest clip drawn since the last
 * flip, the later one on a tie. */
static Surf    *s_show;
static uint32_t s_show_area;
static int      s_show_stale = 1;

static uint64_t ticks_now(void)
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (uint64_t)t.QuadPart;
}

static void surf_free(Surf *s)
{
    if (s->srv) ID3D11ShaderResourceView_Release(s->srv);
    if (s->rtv) ID3D11RenderTargetView_Release(s->rtv);
    if (s->copy_srv) ID3D11ShaderResourceView_Release(s->copy_srv);
    if (s->copy) ID3D11Texture2D_Release(s->copy);
    if (s->staging) ID3D11Texture2D_Release(s->staging);
    if (s->tex) ID3D11Texture2D_Release(s->tex);
    if (s_show == s)
        s_show = NULL;
    memset(s, 0, sizeof *s);
}

static uint32_t from565(uint16_t p)
{
    uint32_t r = (p >> 11) & 0x1F, g = (p >> 5) & 0x3F, b = p & 0x1F;
    return 0xFF000000u | (((r << 3) | (r >> 2)) << 16) | (((g << 2) | (g >> 4)) << 8)
         | ((b << 3) | (b >> 2));
}

static uint16_t to565(uint32_t c)
{
    return (uint16_t)(((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x001F));
}

/* Walk a surface's pixels in row order with their guest byte offsets: a
 * swizzled one steps its Morton offsets ((x - mask) & mask is the next x). */
#define SURF_FOR_EACH(s, x, y, off, body) do {                                    \
        uint32_t mx_ = 0, my_ = 0, xs_, ys_ = 0;                                    \
        if ((s)->swz)                                                                \
            xbox_swizzle_masks((s)->w, (s)->h, &mx_, &my_);                          \
        for ((y) = 0; (y) < (s)->h; (y)++) {                                         \
            xs_ = 0;                                                                 \
            for ((x) = 0; (x) < (s)->w; (x)++) {                                     \
                size_t off = (s)->swz ? (size_t)(xs_ | ys_) * (s)->bpp               \
                                      : (size_t)(y) * (s)->pitch + (size_t)(x) * (s)->bpp; \
                body                                                                 \
                xs_ = (xs_ - mx_) & mx_;                                             \
            }                                                                        \
            ys_ = (ys_ - my_) & my_;                                                 \
        }                                                                            \
    } while (0)

/* Guest bytes into the render target. */
static void surf_upload(Surf *s, int why)
{
    uint32_t *rows = (uint32_t *)malloc((size_t)s->w * s->h * 4);
    const uint8_t *g = guest(s->va);
    uint64_t t0 = ticks_now();
    uint32_t x, y;

    if (!rows)
        return;
    if (!s->swz && s->bpp == 4) {
        for (y = 0; y < s->h; y++)
            memcpy(rows + (size_t)y * s->w, g + (size_t)y * s->pitch, (size_t)s->w * 4);
    } else {
        SURF_FOR_EACH(s, x, y, off, {
            uint32_t c;
            if (s->bpp == 4) {
                memcpy(&c, g + off, 4);
            } else {
                uint16_t v;
                memcpy(&v, g + off, 2);
                c = from565(v);
            }
            rows[(size_t)y * s->w + x] = c;
        });
    }
    ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s->tex, 0, NULL,
                                          rows, s->w * 4, 0);
    free(rows);
    s_stat.up[why]++;
    s_stat.t_upload += ticks_now() - t0;
}

/* The render target into guest memory, as the CPU rasteriser leaves it. */
static void surf_readback(Surf *s, int why)
{
    D3D11_MAPPED_SUBRESOURCE m;
    uint8_t *g = guest(s->va);
    uint64_t t0;
    uint32_t x, y;

    if (!s->dirty)
        return;
    t0 = ticks_now();
    if (!s->staging) {
        D3D11_TEXTURE2D_DESC d;
        ID3D11Texture2D_GetDesc(s->tex, &d);
        d.Usage = D3D11_USAGE_STAGING;
        d.BindFlags = 0;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        d.MiscFlags = 0;
        if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &d, NULL, &s->staging)))
            return;
    }
    ID3D11DeviceContext_CopyResource(s_ctx, (ID3D11Resource *)s->staging,
                                     (ID3D11Resource *)s->tex);
    if (FAILED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)s->staging, 0,
                                       D3D11_MAP_READ, 0, &m)))
        return;
    if (!s->swz && s->bpp == 4) {
        for (y = 0; y < s->h; y++)
            memcpy(g + (size_t)y * s->pitch, (const uint8_t *)m.pData + (size_t)y * m.RowPitch,
                   (size_t)s->w * 4);
    } else {
        SURF_FOR_EACH(s, x, y, off, {
            const uint32_t *row = (const uint32_t *)((const uint8_t *)m.pData
                                                     + (size_t)y * m.RowPitch);
            if (s->bpp == 4) {
                memcpy(g + off, &row[x], 4);
            } else {
                uint16_t v = to565(row[x]);
                memcpy(g + off, &v, 2);
            }
        });
    }
    ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)s->staging, 0);
    s->guest_hash = hash_bytes(g, s->bytes);
    s->checked = s_frame;
    s->dirty = 0;
    s_rb_seq++;
    s_stat.rb[why]++;
    s_stat.t_readback += ticks_now() - t0;
}

static int spans_meet(uint32_t a, uint32_t an, uint32_t b, uint32_t bn)
{
    return a < b + bn && b < a + an;
}

/* Before a surface starts from guest memory: other shapes drawn over the
 * same bytes put them there first. */
static void surf_sync_overlaps(Surf *s)
{
    int i;
    for (i = 0; i < MAX_SURF; i++) {
        Surf *o = &s_surf[i];
        if (o != s && o->tex && o->dirty && spans_meet(o->va, o->bytes, s->va, s->bytes))
            surf_readback(o, RB_OVERLAP);
    }
}

static Surf *surf_new(uint32_t va, uint32_t w, uint32_t h, uint32_t pitch, uint32_t bpp,
                      uint32_t swz)
{
    D3D11_TEXTURE2D_DESC d;
    Surf *s = NULL;
    int i;

    for (i = 0; i < MAX_SURF; i++) {
        Surf *c = &s_surf[i];
        if (!c->tex) { s = c; break; }
        if (!s || c->used < s->used)
            s = c;
    }
    if (s->tex) {
        surf_readback(s, RB_EVICT);
        surf_free(s);
    }
    memset(&d, 0, sizeof d);
    d.Width = w;
    d.Height = h;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &d, NULL, &s->tex))) {
        s->tex = NULL;
        return NULL;
    }
    if (FAILED(ID3D11Device_CreateRenderTargetView(s_dev, (ID3D11Resource *)s->tex, NULL, &s->rtv))
        || FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)s->tex, NULL, &s->srv))) {
        surf_free(s);
        return NULL;
    }
    s->va = va;
    s->w = w;
    s->h = h;
    s->pitch = pitch;
    s->bpp = bpp;
    s->swz = swz;
    s->bytes = swz ? w * h * bpp : pitch * h;
    s->fresh = 1;
    s->used = s_frame;
    return s;
}

/* The target for the surface the executor is drawing into. A linear one is
 * as wide as its pitch and as tall as the lowest clip drawn into it, so a
 * title narrowing its clip to a window keeps the same target; a swizzled
 * one is its full size. NULL: the batch is skipped. */
static Surf *surf_get(const Nv2aSurface *ns)
{
    uint32_t bpp = ns->bytes_per_pixel, swz = ((ns->format >> 8) & 0xF) == 2;
    uint32_t w, h;
    int i;

    if ((bpp != 2 && bpp != 4) || !ns->color_va)
        return NULL;
    if (swz) {
        w = 1u << ((ns->format >> 16) & 0xF);
        h = 1u << ((ns->format >> 24) & 0xF);
    } else {
        if (!ns->pitch || ns->pitch % bpp)
            return NULL;
        w = ns->pitch / bpp;
        h = ns->clip_y + ns->height;
        if (ns->clip_x + ns->width > w)
            return NULL;
    }
    if (!w || !h || w > 8192 || h > 8192)
        return NULL;
    for (i = 0; i < MAX_SURF; i++) {
        Surf *s = &s_surf[i];
        if (!s->tex || s->va != ns->color_va || s->bpp != bpp || s->swz != swz)
            continue;
        if (swz ? (s->w != w || s->h != h) : s->pitch != ns->pitch)
            continue;
        if (!swz && s->h < h) {
            /* Taller than before: start again from guest memory. */
            surf_readback(s, RB_OVERLAP);
            surf_free(s);
            break;
        }
        s->used = s_frame;
        return s;
    }
    return surf_new(ns->color_va, w, h, ns->pitch, bpp, swz);
}

/* The title's CPU wrote a surface that matched its guest bytes: start from
 * them. Compared once a frame. */
static void surf_refresh(Surf *s)
{
    uint64_t h, t0;

    if (s->fresh || s->dirty || s->checked == s_frame)
        return;
    s->checked = s_frame;
    t0 = ticks_now();
    h = hash_bytes(guest(s->va), s->bytes);
    s_stat.t_hash += ticks_now() - t0;
    if (h != s->guest_hash) {
        surf_upload(s, UP_CPU);
        s->guest_hash = h;
    }
}

/* Before a draw or clear: a new surface starts from guest memory, unless
 * the clear covers it all. */
static void surf_begin(Surf *s, int whole)
{
    if (!s->fresh) {
        surf_refresh(s);
        return;
    }
    s->fresh = 0;
    s->checked = s_frame;
    s->guest_hash = 0;
    if (whole)
        return;
    surf_sync_overlaps(s);
    surf_upload(s, UP_NEW);
    s->guest_hash = hash_bytes(guest(s->va), s->bytes);
}

static void surf_wrote(Surf *s)
{
    s->dirty = 1;
    s->wseq = ++s_wseq;
    s->used = s_frame;
}

/* The executor's note_drawn, for the surface the flip will show. */
static void note_show(Surf *s, const Nv2aSurface *ns)
{
    uint32_t area = ns->width * ns->height;
    if (!s_show_stale && s_show && area < s_show_area)
        return;
    s_show_stale = 0;
    s_show = s;
    s_show_area = area;
}

/* Of the surfaces drawn over [lo, hi), the one drawn last: what the bytes
 * hold now. */
static Surf *surf_over(uint32_t lo, uint32_t hi)
{
    Surf *best = NULL;
    int i;
    for (i = 0; i < MAX_SURF; i++) {
        Surf *s = &s_surf[i];
        if (s->tex && s->wseq && spans_meet(s->va, s->bytes, lo, hi - lo)
            && (!best || s->wseq > best->wseq))
            best = s;
    }
    return best;
}

/* Every surface drawn over [lo, hi) and not yet in guest memory, into it in
 * the order they were drawn. */
static void surf_readback_over(uint32_t lo, uint32_t hi)
{
    for (;;) {
        Surf *first = NULL;
        int i;
        for (i = 0; i < MAX_SURF; i++) {
            Surf *s = &s_surf[i];
            if (s->tex && s->dirty && spans_meet(s->va, s->bytes, lo, hi - lo)
                && (!first || s->wseq < first->wseq))
                first = s;
        }
        if (!first)
            return;
        surf_readback(first, RB_SAMPLE);
        if (first->dirty)
            return;                 /* could not read it: leave memory as it is */
    }
}

/* Whether texture t reads surface s as it is: the same texel size and
 * layout, all of t inside s. uvx: t's coordinates (0..1 over t) scaled and
 * offset into s. */
static int surf_reads(const Surf *s, const Nv2aTexture *t, float uvx[4])
{
    uint32_t off, x0, y0;

    if (d3d8_nv_texel_bytes(t->color) != s->bpp)
        return 0;
    switch (t->color) {
    case 0x09: case 0x0A: case 0x15: case 0x17: case 0x18: case 0x28:
        return 0;                           /* two signed bytes: not what an R5G6B5 target holds */
    default:
        break;
    }
    if (!t->pitch) {
        if (!s->swz || t->offset != s->va || t->width != s->w || t->height != s->h)
            return 0;
        uvx[0] = uvx[1] = 1.0f;
        uvx[2] = uvx[3] = 0.0f;
        return 1;
    }
    if (s->swz || t->pitch != s->pitch || t->offset < s->va)
        return 0;
    off = t->offset - s->va;
    if (off % s->bpp)
        return 0;
    y0 = off / s->pitch;
    x0 = (off % s->pitch) / s->bpp;
    if (x0 + t->width > s->w || y0 + t->height > s->h)
        return 0;
    uvx[0] = (float)t->width / (float)s->w;
    uvx[1] = (float)t->height / (float)s->h;
    uvx[2] = (float)x0 / (float)s->w;
    uvx[3] = (float)y0 / (float)s->h;
    return 1;
}

/* A surface sampled by a draw into itself: a copy taken before the draw. */
static ID3D11ShaderResourceView *surf_copy_srv(Surf *s)
{
    if (!s->copy) {
        D3D11_TEXTURE2D_DESC d;
        ID3D11Texture2D_GetDesc(s->tex, &d);
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &d, NULL, &s->copy)))
            return s->copy = NULL, NULL;
        if (FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)s->copy,
                                                         NULL, &s->copy_srv))) {
            ID3D11Texture2D_Release(s->copy);
            s->copy = NULL;
            return NULL;
        }
        s->copy_seq = 0;
    }
    if (s->copy_seq != s->wseq) {
        ID3D11DeviceContext_CopyResource(s_ctx, (ID3D11Resource *)s->copy,
                                         (ID3D11Resource *)s->tex);
        s->copy_seq = s->wseq;
        s_stat.rt_copies++;
    }
    return s->copy_srv;
}

/* ---- depth surfaces -------------------------------------------------------- */

typedef struct {
    uint32_t va, w, h, bits, used;          /* bits: 24 (Z24S8) or 16 */
    ID3D11Texture2D *tex, *copy;
    ID3D11DepthStencilView *dsv;
    ID3D11ShaderResourceView *srv, *copy_srv;
    uint64_t wseq, copy_seq;                /* as Surf's */
} Zeta;

#define MAX_ZETA 24
static Zeta s_zeta[MAX_ZETA];

static void zeta_free(Zeta *z)
{
    if (z->copy_srv) ID3D11ShaderResourceView_Release(z->copy_srv);
    if (z->copy) ID3D11Texture2D_Release(z->copy);
    if (z->srv) ID3D11ShaderResourceView_Release(z->srv);
    if (z->dsv) ID3D11DepthStencilView_Release(z->dsv);
    if (z->tex) ID3D11Texture2D_Release(z->tex);
    memset(z, 0, sizeof *z);
}

/* A view of a depth texture's depths for a shader. */
static ID3D11ShaderResourceView *zeta_view(ID3D11Texture2D *tex)
{
    D3D11_SHADER_RESOURCE_VIEW_DESC d;
    ID3D11ShaderResourceView *v = NULL;

    memset(&d, 0, sizeof d);
    d.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    d.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    d.Texture2D.MipLevels = 1;
    return FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)tex, &d, &v))
         ? NULL : v;
}

static uint32_t zeta_bits(const Nv2aSurface *ns)
{
    return ((ns->format >> 4) & 0xF) == 1 ? 16u : 24u;
}

static void quad_depth(Zeta *z, const Zeta *from, uint32_t rows);

/* D3D wants a depth buffer as high as the colour surface it is used with, so
 * one address has a surface here for each height. They are the same memory to
 * the title: the depths last written go along to the one about to be used.
 *
 * ponytail: to a lower surface the stencil does not go along. D3D copies a depth
 * buffer whole or not at all, and a shader cannot write stencil before 11.3. */
static void zeta_follow(Zeta *z)
{
    Zeta *last = z;
    int i;

    for (i = 0; i < MAX_ZETA; i++) {
        Zeta *o = &s_zeta[i];
        if (o->tex && o->va == z->va && o->w == z->w && o->bits == z->bits
            && o->wseq > last->wseq)
            last = o;
    }
    if (last == z)
        return;
    if (last->h <= z->h)
        ID3D11DeviceContext_CopySubresourceRegion(s_ctx, (ID3D11Resource *)z->tex, 0, 0, 0, 0,
                                                  (ID3D11Resource *)last->tex, 0, NULL);
    else
        quad_depth(z, last, z->h);
    z->wseq = last->wseq;
}

static Zeta *zeta_get(uint32_t va, uint32_t w, uint32_t h, uint32_t bits)
{
    Zeta *z, *victim = NULL;
    D3D11_TEXTURE2D_DESC d;
    D3D11_DEPTH_STENCIL_VIEW_DESC dd;
    int i;

    for (i = 0; i < MAX_ZETA; i++) {
        z = &s_zeta[i];
        if (z->tex && z->va == va && z->w == w && z->h == h) {
            z->used = s_frame;
            z->bits = bits;
            zeta_follow(z);
            return z;
        }
    }
    for (i = 0; i < MAX_ZETA; i++) {
        z = &s_zeta[i];
        if (!z->tex) { victim = z; break; }
        if (!victim || z->used < victim->used)
            victim = z;
    }
    z = victim;
    zeta_free(z);
    memset(&d, 0, sizeof d);
    d.Width = w;
    d.Height = h;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R24G8_TYPELESS;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    memset(&dd, 0, sizeof dd);
    dd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    dd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &d, NULL, &z->tex))
        || FAILED(ID3D11Device_CreateDepthStencilView(s_dev, (ID3D11Resource *)z->tex, &dd, &z->dsv))
        || !(z->srv = zeta_view(z->tex)))
        return zeta_free(z), NULL;
    /* A depth buffer nothing has cleared yet is all "far". */
    ID3D11DeviceContext_ClearDepthStencilView(s_ctx, z->dsv,
                                              D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
    z->va = va;
    z->w = w;
    z->h = h;
    z->bits = bits;
    z->used = s_frame;
    zeta_follow(z);
    return z;
}

/* The depth surface of a pass with no colour surface: as wide as its own pitch
 * says, and as high as the clip needs or as it was already drawn. */
static Zeta *zeta_alone(const Nv2aSurface *ns, uint32_t va)
{
    uint32_t bits = zeta_bits(ns), w = ns->zeta_pitch / (bits == 16 ? 2 : 4);
    uint32_t h = ns->clip_y + ns->height;
    int i;

    if (((ns->format >> 8) & 0xF) == 2) {
        w = 1u << ((ns->format >> 16) & 0xF);
        h = 1u << ((ns->format >> 24) & 0xF);
    }
    if (!va || !w || !h || w > 8192 || h > 8192)
        return NULL;
    for (i = 0; i < MAX_ZETA; i++)
        if (s_zeta[i].tex && s_zeta[i].va == va && s_zeta[i].w == w && s_zeta[i].h > h)
            h = s_zeta[i].h;
    return zeta_get(va, w, h, bits);
}

static uint32_t tex_depth_bits(uint32_t color)
{
    switch (color) {
    case 0x2A: case 0x2E: return 24;        /* D24S8, LIN_D24S8 */
    case 0x2C: case 0x30: return 16;        /* D16, LIN_D16 */
    default:              return 0;
    }
}

/* The depth surface a texture reads: the one drawn last at its address, if
 * nothing was drawn over it since. For a colour texture only a linear 32-bit one
 * of the surface's pitch, and only while the title still draws there: the
 * memory may hold pictures later. `s`: the colour surface over the texture. */
static Zeta *zeta_read(const Nv2aTexture *t, const Surf *s)
{
    Zeta *z = NULL;
    int i;

    for (i = 0; i < MAX_ZETA; i++)
        if (s_zeta[i].tex && s_zeta[i].va == t->offset && s_zeta[i].wseq
            && (!z || s_zeta[i].wseq > z->wseq))
            z = &s_zeta[i];
    if (!z || (s && s->wseq > z->wseq))
        return NULL;
    if (tex_depth_bits(t->color)) {
        z->used = s_frame;
        return z;
    }
    return (t->color == 0x12 || t->color == 0x1E) && z->bits == 24
        && t->pitch == z->w * 4 && s_frame - z->used <= 2 ? z : NULL;
}

/* Its depths for a shader; a copy when the draw has it bound. */
static ID3D11ShaderResourceView *zeta_srv(Zeta *z, int bound)
{
    if (!bound)
        return z->srv;
    if (!z->copy) {
        D3D11_TEXTURE2D_DESC d;
        ID3D11Texture2D_GetDesc(z->tex, &d);
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &d, NULL, &z->copy)))
            return z->copy = NULL, NULL;
        if (!(z->copy_srv = zeta_view(z->copy))) {
            ID3D11Texture2D_Release(z->copy);
            return z->copy = NULL, NULL;
        }
        z->copy_seq = 0;
    }
    if (z->copy_seq != z->wseq) {
        ID3D11DeviceContext_CopyResource(s_ctx, (ID3D11Resource *)z->copy,
                                         (ID3D11Resource *)z->tex);
        z->copy_seq = z->wseq;
        s_stat.rt_copies++;
    }
    return z->copy_srv;
}

/* ---- textures ---------------------------------------------------------------- */

typedef struct {
    uint32_t offset, w, h, pitch, color, levels, palette, palette_len;
    uint32_t kind, stride, depth;       /* TEX_*; a cube's bytes per face, a volume's slices */
    uint32_t built_levels;
    DXGI_FORMAT fmt;
    uint64_t hash;
    uint64_t face_seq[6];               /* cube: wseq of the target copied into each face */
    uint64_t rb_seq;                    /* s_rb_seq when last compared */
    uint32_t checked, used;
    int      bad;                       /* format the decoder does not know */
    ID3D11Texture2D *tex;
    ID3D11ShaderResourceView *srv;
} Tex;

enum { TEX_2D, TEX_CUBE, TEX_VOLUME };

#define TEX_SLOTS 8192u
static Tex *s_tex;

/* The textures re-made most in the current report window, for the 5 s line:
 * what changes every frame is the next thing to keep on the GPU. */
typedef struct { uint32_t offset, w, h, pitch, color, levels, n, rt; } Remade;
static Remade s_remade[16];

static void note_remade(const Nv2aTexture *t, uint32_t levels, int rt)
{
    Remade *e = NULL;
    int i;
    for (i = 0; i < 16; i++)
        if (s_remade[i].n && s_remade[i].offset == t->offset && s_remade[i].w == t->width
            && s_remade[i].h == t->height && s_remade[i].color == t->color) {
            e = &s_remade[i];
            break;
        }
    if (!e) {
        e = &s_remade[0];
        for (i = 1; i < 16; i++)
            if (s_remade[i].n < e->n)
                e = &s_remade[i];
        e->offset = t->offset;
        e->w = t->width;
        e->h = t->height;
        e->pitch = t->pitch;
        e->color = t->color;
        e->levels = levels;
        e->n = 0;
        e->rt = 0;
    }
    e->n++;
    e->rt |= rt;
}

static void tex_free(Tex *t)
{
    if (t->srv) ID3D11ShaderResourceView_Release(t->srv);
    if (t->tex) ID3D11Texture2D_Release(t->tex);
    memset(t, 0, sizeof *t);
}

/* Guest bytes of one face (all its levels), or of the texture. */
static size_t tex_face_bytes(const Nv2aTexture *t, uint32_t levels)
{
    uint32_t off, lw, lh;
    if (t->pitch)
        return (size_t)t->pitch * t->height;
    if (d3d8_mip_level(t->color, t->width, t->height, levels, &off, &lw, &lh))
        return off;
    return (size_t)t->width * t->height * 4;
}

/* A volume's level: where it starts after level 0 and its size. Each level is
 * half the one before it in all three directions. 0: an unknown format. */
static int volume_level(const Nv2aTexture *t, uint32_t level, uint32_t *off,
                        uint32_t *lw, uint32_t *lh, uint32_t *ld)
{
    uint32_t i, one, w = t->width, h = t->height, d = t->depth;

    *off = 0;
    for (i = 0; i < level; i++) {
        if (!d3d8_mip_level(t->color, w, h, 1, &one, lw, lh))
            return 0;
        *off += one * d;                    /* one: the bytes of a slice */
        w = w > 1 ? w / 2 : 1;
        h = h > 1 ? h / 2 : 1;
        d = d > 1 ? d / 2 : 1;
    }
    *lw = w;
    *lh = h;
    *ld = d;
    return 1;
}

static size_t tex_bytes(const Nv2aTexture *t, uint32_t levels, int kind)
{
    uint32_t off, w, h, d;

    if (kind == TEX_VOLUME)
        return volume_level(t, levels, &off, &w, &h, &d) ? off
             : (size_t)t->width * t->height * t->depth * 4;
    return kind == TEX_CUBE ? (size_t)t->face_stride * 5 + tex_face_bytes(t, levels)
                            : tex_face_bytes(t, levels);
}

static uint64_t tex_hash(const Nv2aTexture *t, uint32_t levels, int kind)
{
    uint64_t h = hash_bytes(guest(t->offset), tex_bytes(t, levels, kind));
    if (t->palette && t->palette_len)
        h ^= hash_bytes(guest(t->palette), (size_t)t->palette_len * 4) * 31;
    return h ? h : 1;
}

/* Formats with no alpha read alpha 1 (the executor's decoder). */
static int alpha_one(uint32_t color)
{
    switch (color) {
    case 0x03: case 0x05: case 0x07: case 0x11: case 0x1C: case 0x1E:
    case 0x08: case 0x14:                   /* X8L8V8U8 */
        return 1;
    default:
        return 0;
    }
}

/* One level into 0xAARRGGBB rows: 32-bit formats, depths too, straight from
 * memory, the rest through the executor's decoder (every format it samples). */
static int tex_decode_level(const Nv2aTexture *lv, uint32_t *out)
{
    const uint8_t *g = guest(lv->offset);
    uint32_t x, y, a1 = alpha_one(lv->color) ? 0xFF000000u : 0u;

    if (tex_depth_bits(lv->color) == 16) {      /* the depth in the low 16 bits */
        uint32_t mx = 0, my = 0;
        if (!lv->pitch)
            xbox_swizzle_masks(lv->width, lv->height, &mx, &my);
        for (y = 0; y < lv->height; y++)
            for (x = 0; x < lv->width; x++) {
                uint16_t d;
                memcpy(&d, g + (lv->pitch ? (size_t)y * lv->pitch + (size_t)x * 2
                                : (size_t)(swizzle_deposit(x, mx) | swizzle_deposit(y, my)) * 2), 2);
                out[(size_t)y * lv->width + x] = d;
            }
        return 1;
    }
    if ((lv->color == 0x06 || lv->color == 0x07 || lv->color == 0x2A) && !lv->pitch) {
        uint32_t mx, my, xs, ys = 0;
        xbox_swizzle_masks(lv->width, lv->height, &mx, &my);
        for (y = 0; y < lv->height; y++) {
            xs = 0;
            for (x = 0; x < lv->width; x++) {
                uint32_t c;
                memcpy(&c, g + (size_t)(xs | ys) * 4, 4);
                out[(size_t)y * lv->width + x] = c | a1;
                xs = (xs - mx) & mx;
            }
            ys = (ys - my) & my;
        }
        return 1;
    }
    if ((lv->color == 0x12 || lv->color == 0x1E || lv->color == 0x2E) && lv->pitch) {
        for (y = 0; y < lv->height; y++)
            for (x = 0; x < lv->width; x++) {
                uint32_t c;
                memcpy(&c, g + (size_t)y * lv->pitch + (size_t)x * 4, 4);
                out[(size_t)y * lv->width + x] = c | a1;
            }
        return 1;
    }
    return nv2a_backend_decode_texture(lv, out);
}

/* DXT stays compressed: BC1-3 are the same blocks. Level 0 must be a whole
 * number of blocks. */
static DXGI_FORMAT tex_bc_format(const Nv2aTexture *t)
{
    if (t->pitch || (t->width & 3) || (t->height & 3))
        return DXGI_FORMAT_UNKNOWN;
    switch (t->color) {
    case 0x0C: return DXGI_FORMAT_BC1_UNORM;
    case 0x0E: return DXGI_FORMAT_BC2_UNORM;
    case 0x0F: return DXGI_FORMAT_BC3_UNORM;
    default:   return DXGI_FORMAT_UNKNOWN;
    }
}

/* Decode (or, for DXT, point at) every level of every face. A level below
 * the first that cannot be decoded ends the chain there. */
static int tex_build(Tex *e, const Nv2aTexture *t, uint32_t levels, int cube)
{
    D3D11_SUBRESOURCE_DATA init[6 * 16];
    D3D11_TEXTURE2D_DESC d;
    D3D11_SHADER_RESOURCE_VIEW_DESC vd;
    DXGI_FORMAT bc = tex_bc_format(t);
    uint32_t faces = cube ? 6u : 1u, f, i, off, lw, lh, have = levels;
    uint32_t bb = bc != DXGI_FORMAT_UNKNOWN ? d3d8_format_dxt_block_bytes(t->color) : 0;
    uint32_t *pix = NULL, *p;
    size_t total = 0;
    uint64_t t0 = ticks_now();
    int ok = 0;

    if (levels > 16)
        levels = have = 16;
    if (!bb) {
        for (i = 0; i < levels; i++) {
            if (!d3d8_mip_level(t->color, t->width, t->height, i, &off, &lw, &lh)) {
                lw = t->width;
                lh = t->height;
            }
            total += (size_t)lw * lh;
        }
        if (!(pix = (uint32_t *)malloc(total * faces * 4)))
            return 0;
    }
    p = pix;
    for (f = 0; f < faces; f++) {
        for (i = 0; i < have; i++) {
            Nv2aTexture lv = *t;
            off = 0;
            lw = t->width;
            lh = t->height;
            if (i && !d3d8_mip_level(t->color, t->width, t->height, i, &off, &lw, &lh))
                break;
            lv.offset = t->offset + f * t->face_stride + off;
            lv.width = lw;
            lv.height = lh;
            lv.levels = 1;
            if (bb) {
                init[f * levels + i].pSysMem = guest(lv.offset);
                init[f * levels + i].SysMemPitch = ((lw + 3) / 4) * bb;
            } else {
                if (!tex_decode_level(&lv, p))
                    break;
                init[f * levels + i].pSysMem = p;
                init[f * levels + i].SysMemPitch = lw * 4;
                p += (size_t)lw * lh;
            }
            init[f * levels + i].SysMemSlicePitch = 0;
        }
        if (!i)
            goto out;                   /* level 0 of a face would not decode */
        if (i < have)
            have = i;                   /* every face keeps the same levels */
    }
    /* A face that stopped early left the others' later levels unused; the
     * subresources are packed per face by the count asked for, so repack. */
    if (have < levels)
        for (f = 1; f < faces; f++)
            for (i = 0; i < have; i++)
                init[f * have + i] = init[f * levels + i];
    memset(&d, 0, sizeof d);
    d.Width = t->width;
    d.Height = t->height;
    d.MipLevels = have;
    d.ArraySize = faces;
    d.Format = bb ? bc : DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    d.MiscFlags = cube ? D3D11_RESOURCE_MISC_TEXTURECUBE : 0;
    if (e->tex && e->built_levels == have && e->fmt == d.Format) {
        /* Same shape: new contents in place. */
        for (f = 0; f < faces; f++)
            for (i = 0; i < have; i++)
                ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)e->tex,
                                                      f * have + i, NULL,
                                                      init[f * have + i].pSysMem,
                                                      init[f * have + i].SysMemPitch, 0);
        ok = 1;
        goto out;
    }
    if (e->srv) ID3D11ShaderResourceView_Release(e->srv);
    if (e->tex) ID3D11Texture2D_Release(e->tex);
    e->srv = NULL;
    e->tex = NULL;
    memset(&vd, 0, sizeof vd);
    vd.Format = d.Format;
    if (cube) {
        vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
        vd.TextureCube.MipLevels = have;
    } else {
        vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        vd.Texture2D.MipLevels = have;
    }
    if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &d, init, &e->tex))
        || FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)e->tex, &vd, &e->srv))) {
        if (e->tex) ID3D11Texture2D_Release(e->tex);
        e->tex = NULL;
        e->srv = NULL;
        goto out;
    }
    e->built_levels = have;
    e->fmt = d.Format;
    ok = 1;
out:
    free(pix);
    if (ok)
        memset(e->face_seq, 0, sizeof e->face_seq);
    s_stat.t_decode += ticks_now() - t0;
    return ok;
}

/* A volume texture, every level decoded by the executor. e->tex holds an
 * ID3D11Texture3D: it is only ever released or used as a resource. */
static int tex_build_volume(Tex *e, const Nv2aTexture *t, uint32_t levels)
{
    D3D11_SUBRESOURCE_DATA init[16];
    D3D11_TEXTURE3D_DESC d;
    D3D11_SHADER_RESOURCE_VIEW_DESC vd;
    uint32_t i, off, lw, lh, ld, *pix, *p;
    size_t total = 0;
    uint64_t t0 = ticks_now();
    int ok = 0;

    if (levels > 16)
        levels = 16;
    for (i = 0; i < levels; i++) {
        if (!volume_level(t, i, &off, &lw, &lh, &ld))
            return 0;
        total += (size_t)lw * lh * ld;
    }
    if (!(pix = p = (uint32_t *)malloc(total * 4)))
        return 0;
    for (i = 0; i < levels; i++) {
        Nv2aTexture lv = *t;
        volume_level(t, i, &off, &lv.width, &lv.height, &lv.depth);
        lv.offset = t->offset + off;
        lv.levels = 1;
        if (!nv2a_backend_decode_texture(&lv, p))
            break;
        init[i].pSysMem = p;
        init[i].SysMemPitch = lv.width * 4;
        init[i].SysMemSlicePitch = lv.width * lv.height * 4;
        p += (size_t)lv.width * lv.height * lv.depth;
    }
    levels = i;
    if (!levels)
        goto out;
    if (e->tex && e->built_levels == levels) {
        for (i = 0; i < levels; i++)
            ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)e->tex, i, NULL,
                                                  init[i].pSysMem, init[i].SysMemPitch,
                                                  init[i].SysMemSlicePitch);
        ok = 1;
        goto out;
    }
    if (e->srv) ID3D11ShaderResourceView_Release(e->srv);
    if (e->tex) ID3D11Texture2D_Release(e->tex);
    e->srv = NULL;
    e->tex = NULL;
    memset(&d, 0, sizeof d);
    d.Width = t->width;
    d.Height = t->height;
    d.Depth = t->depth;
    d.MipLevels = levels;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    memset(&vd, 0, sizeof vd);
    vd.Format = d.Format;
    vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE3D;
    vd.Texture3D.MipLevels = levels;
    if (FAILED(ID3D11Device_CreateTexture3D(s_dev, &d, init, (ID3D11Texture3D **)&e->tex))
        || FAILED(ID3D11Device_CreateShaderResourceView(s_dev, (ID3D11Resource *)e->tex, &vd, &e->srv))) {
        if (e->tex) ID3D11Texture2D_Release(e->tex);
        e->tex = NULL;
        e->srv = NULL;
        goto out;
    }
    e->built_levels = levels;
    e->fmt = d.Format;
    ok = 1;
out:
    free(pix);
    s_stat.t_decode += ticks_now() - t0;
    return ok;
}

/* A cube map's faces that the title drew as targets: their pixels are on
 * the GPU, newer than guest memory. */
static void cube_faces_from_targets(Tex *e, const Nv2aTexture *t, const Surf *target)
{
    uint32_t f;
    int i;
    if (e->fmt != DXGI_FORMAT_B8G8R8A8_UNORM)
        return;
    for (f = 0; f < 6; f++) {
        uint32_t va = t->offset + f * t->face_stride;
        for (i = 0; i < MAX_SURF; i++) {
            Surf *s = &s_surf[i];
            if (!s->tex || s->va != va || !s->swz || s->w != t->width || s->h != t->height
                || s->wseq <= e->face_seq[f] || s == target)
                continue;
            ID3D11DeviceContext_CopySubresourceRegion(s_ctx, (ID3D11Resource *)e->tex,
                                                      f * e->built_levels, 0, 0, 0,
                                                      (ID3D11Resource *)s->tex, 0, NULL);
            e->face_seq[f] = s->wseq;
            s->used = s_frame;
            s_stat.cube_copies++;
            break;
        }
    }
}

/* The shader resource for a stage, or NULL (the stage then reads as a failed
 * fetch, as on the CPU path). *on gets the stage's flags (1 texture, 2 alpha
 * reads 1, 4 cube map, 8 volume), uvx where its coordinates land in what is bound. */
/* Whether cache entry e holds texture t as the stage reads it. */
static int tex_is(const Tex *e, const Nv2aTexture *t, uint32_t levels, int kind)
{
    return e->offset == t->offset && e->w == t->width && e->h == t->height
        && e->pitch == t->pitch && e->color == t->color && e->levels == levels
        && e->palette == t->palette && e->palette_len == t->palette_len
        && e->kind == (uint32_t)kind && e->stride == (kind == TEX_CUBE ? t->face_stride : 0u)
        && e->depth == (kind == TEX_VOLUME ? t->depth : 0u);
}

static ID3D11ShaderResourceView *tex_srv(const Nv2aTexture *t, uint32_t mode, Surf *target,
                                         uint32_t *on, float uvx[4])
{
    uint32_t levels, slot;
    uint64_t key;
    Tex *e;
    Surf *s;
    int over = 0, kind = !t ? TEX_2D : t->cube && mode == 3 ? TEX_CUBE
                       : t->depth && mode == 2 ? TEX_VOLUME : TEX_2D;

    *on = 0;
    uvx[0] = uvx[1] = 1.0f;
    uvx[2] = uvx[3] = 0.0f;
    if (!t || !t->offset || !t->width || !t->height || t->width > 8192 || t->height > 8192)
        return NULL;
    if (kind == TEX_CUBE && (!t->face_stride || t->width != t->height))
        return NULL;
    if (kind == TEX_VOLUME && (t->pitch || t->width > 2048 || t->height > 2048 || t->depth > 2048))
        return NULL;
    levels = t->pitch ? 1 : (t->levels ? t->levels : 1);
    {
        uint32_t most = 1, big = t->width > t->height ? t->width : t->height;
        if (kind == TEX_VOLUME && t->depth > big)
            big = t->depth;
        while (big >> most)
            most++;
        if (levels > most)
            levels = most;          /* a level smaller than 1x1 cannot be made */
    }
    if (kind != TEX_CUBE
        && (s = surf_over(t->offset, t->offset + (uint32_t)tex_bytes(t, levels, kind))) != NULL) {
        if (kind == TEX_2D && surf_reads(s, t, uvx) && (s->bpp == 4 || !tex_depth_bits(t->color))) {
            *on = 1u | (alpha_one(t->color) ? 2u : 0u);
            surf_refresh(s);
            s->used = s_frame;
            s_stat.rt_reads++;
            if (s == target)
                return surf_copy_srv(s);
            return s->srv;
        }
        /* Read in another shape: from guest memory, compared again whenever
         * a target was read back since. Every target drawn over the bytes
         * puts them there, oldest first (mip levels drawn one by one). */
        surf_readback_over(t->offset, t->offset + (uint32_t)tex_bytes(t, levels, kind));
        uvx[0] = uvx[1] = 1.0f;
        uvx[2] = uvx[3] = 0.0f;
        over = 1;
    }
    key = (uint64_t)t->offset * 0x9E3779B97F4A7C15ull
        ^ ((uint64_t)t->color << 48) ^ ((uint64_t)t->width << 32)
        ^ ((uint64_t)t->height << 16) ^ t->pitch ^ ((uint64_t)levels << 60)
        ^ ((uint64_t)t->palette * 0xC2B2AE3D27D4EB4Full) ^ ((uint64_t)kind << 58);
    /* Two ways per set: two textures a frame uses that land on one set both
     * stay; a third takes the one used longer ago. */
    slot = (uint32_t)(key ^ (key >> 29) ^ (key >> 47)) & (TEX_SLOTS - 2);
    e = &s_tex[slot];
    if (!tex_is(e, t, levels, kind)) {
        Tex *o = &s_tex[slot + 1];
        if (tex_is(o, t, levels, kind) || (!o->tex && !o->bad)
            || ((e->tex || e->bad) && (int32_t)(e->used - o->used) > 0))
            e = o;
    }
    if (!tex_is(e, t, levels, kind)) {
        tex_free(e);
        e->offset = t->offset;
        e->w = t->width;
        e->h = t->height;
        e->pitch = t->pitch;
        e->color = t->color;
        e->levels = levels;
        e->palette = t->palette;
        e->palette_len = t->palette_len;
        e->kind = (uint32_t)kind;
        e->stride = kind == TEX_CUBE ? t->face_stride : 0u;
        e->depth = kind == TEX_VOLUME ? t->depth : 0u;
    }
    e->used = s_frame;
    if (e->bad)
        return NULL;
    if (e->checked != s_frame || (over && e->rb_seq != s_rb_seq)) {
        uint64_t h, t0 = ticks_now();
        e->checked = s_frame;
        e->rb_seq = s_rb_seq;
        h = tex_hash(t, levels, kind);
        s_stat.t_hash += ticks_now() - t0;
        if (h != e->hash || !e->srv) {
            if (e->srv) {
                s_stat.tex_redone++;
                note_remade(t, levels, over);
            } else {
                s_stat.tex_made++;
            }
            if (!(kind == TEX_VOLUME ? tex_build_volume(e, t, levels)
                                     : tex_build(e, t, levels, kind == TEX_CUBE))) {
                e->bad = !e->srv;
                if (!e->srv)
                    return NULL;
            } else {
                e->hash = h;
            }
        }
    }
    if (kind == TEX_CUBE)
        cube_faces_from_targets(e, t, target);
    *on = 1u | (kind == TEX_CUBE ? 4u : kind == TEX_VOLUME ? 8u : 0u);
    return e->srv;
}

/* What stage texture t binds: a depth surface, or tex_srv()'s. zt is the
 * shader's GpuCombCB.zt for the stage. `bound`: the draw's own depth surface. */
static ID3D11ShaderResourceView *stage_srv(const Nv2aTexture *t, uint32_t mode, Surf *target,
                                           const Zeta *bound, uint32_t *on, float uvx[4],
                                           uint32_t zt[4])
{
    uint32_t bits = tex_depth_bits(t->color), what = 0;
    ID3D11ShaderResourceView *v = NULL;
    Zeta *z = NULL;

    memset(zt, 0, 4 * sizeof *zt);
    *on = 0;
    uvx[0] = uvx[1] = 1.0f;
    uvx[2] = uvx[3] = 0.0f;
    if (mode == 2 && t->depth)
        bits = 0;                           /* a volume texture holds no depths */
    else if (mode == 1 || mode == 2)
        z = zeta_read(t, surf_over(t->offset, t->offset + 4));
    else if (bits)
        return NULL;                        /* only a projective stage compares */
    if (z) {
        *on = 1u | (alpha_one(t->color) ? 2u : 0u);
        what = bits ? GPU_DEPTH_COMPARE : GPU_DEPTH_WORD;
        v = zeta_srv(z, z == bound);
    } else {
        v = tex_srv(t, mode, target, on, uvx);
        what = bits ? GPU_DEPTH_COMPARE | GPU_DEPTH_PACKED : 0;
    }
    if (!v || !what)
        return v;
    zt[0] = t->width;
    zt[1] = t->height;
    zt[2] = what | (t->shadow_func & 7) | (bits == 16 ? GPU_DEPTH_16 : 0)
          | (((t->filter >> 24) & 0xF) == 1 ? GPU_DEPTH_NEAREST : 0)
          | (bits && t->border_on ? GPU_DEPTH_BORDER : 0)
          | (t->addr_u & 0xF) << 12 | (t->addr_v & 0xF) << 16;
    zt[3] = bits == 24 ? t->border >> 8 : t->border & 0xFFFF;
    return v;
}

/* Textures not used for a while give their memory back. */
static void tex_sweep(void)
{
    uint32_t i;
    for (i = 0; i < TEX_SLOTS; i++)
        if ((s_tex[i].tex || s_tex[i].bad) && s_frame - s_tex[i].used > 1800)
            tex_free(&s_tex[i]);
}

/* ---- samplers and states ------------------------------------------------------ */

typedef struct { uint32_t k[4]; ID3D11SamplerState *s; } SampSlot;
static SampSlot s_samp[256];

static D3D11_TEXTURE_ADDRESS_MODE addr_mode(uint32_t a)
{
    switch (a) {
    case 2:  return D3D11_TEXTURE_ADDRESS_MIRROR;
    case 3:  return D3D11_TEXTURE_ADDRESS_CLAMP;
    case 4:  return D3D11_TEXTURE_ADDRESS_BORDER;
    case 5:  return D3D11_TEXTURE_ADDRESS_CLAMP;
    default: return D3D11_TEXTURE_ADDRESS_WRAP;
    }
}

/* SET_TEXTURE_FILTER: MIN in bits 16-23 (1 nearest, 2 linear, 3-6 the
 * mipmapped forms, 7 convolution), MAG in bits 24-27 (1 nearest, 2 linear,
 * 4 convolution), the mip level's bias in bits 0-12 (signed, 1/256 of a
 * level). SET_TEXTURE_CONTROL0 limits the level and sets the anisotropy. A
 * BORDER axis shows the title's colour, or clamps when it gave none, as on
 * the CPU rasteriser. */
static ID3D11SamplerState *sampler(const Nv2aTexture *t)
{
    uint32_t min = (t->filter >> 16) & 0xFF, mag = (t->filter >> 24) & 0xF;
    uint32_t au = t->addr_u == 4 && !t->border_on ? 3 : t->addr_u & 7;
    uint32_t av = t->addr_v == 4 && !t->border_on ? 3 : t->addr_v & 7;
    uint32_t aw = !t->depth ? 1 : t->addr_w == 4 && !t->border_on ? 3 : t->addr_w & 7;
    uint32_t c0 = (t->control0 >> 30) & 1 ? t->control0 & 0x3FFFFFF0u : 0x0003FFC0u;
    uint32_t k[4], h;
    SampSlot *e;
    D3D11_SAMPLER_DESC d;
    int min_lin, mag_lin, mip_lin, mips, bias;

    mips = min >= 3 && min <= 6;
    k[0] = (min & 7) | ((mag & 7) << 3) | (au << 6) | (av << 9) | (aw << 12);
    k[1] = mips ? t->filter & 0x1FFF : 0;
    k[2] = mips ? c0 : 0x0003FFC0u | (c0 & 0x30);
    k[3] = au == 4 || av == 4 || aw == 4 ? t->border : 0;
    h = k[0] * 31u + k[1] * 131u + k[2] * 1031u + k[3] * 7u;
    e = &s_samp[(h ^ (h >> 8) ^ (h >> 19)) & 255];
    if (e->s && !memcmp(e->k, k, sizeof k))
        return e->s;
    if (e->s)
        ID3D11SamplerState_Release(e->s);
    e->s = NULL;
    memcpy(e->k, k, sizeof k);
    min_lin = min == 2 || min == 4 || min == 6 || min == 7;
    mag_lin = mag == 2 || mag == 4;
    mip_lin = min == 5 || min == 6;
    bias = (int)((k[1] & 0x1FFF) ^ 0x1000) - 0x1000;
    memset(&d, 0, sizeof d);
    d.Filter = (D3D11_FILTER)((min_lin << 4) | (mag_lin << 2) | mip_lin);
    d.MaxAnisotropy = 1;
    if (min_lin && ((c0 >> 4) & 3)) {
        d.Filter = D3D11_FILTER_ANISOTROPIC;
        d.MaxAnisotropy = 1u << ((c0 >> 4) & 3);
    }
    d.AddressU = addr_mode(au);
    d.AddressV = addr_mode(av);
    d.AddressW = addr_mode(aw);
    d.ComparisonFunc = D3D11_COMPARISON_NEVER;
    if (k[3])
        argb_to_rgba(k[3], d.BorderColor);
    d.MipLODBias = (float)bias / 256.0f;
    d.MinLOD = mips ? (float)((c0 >> 18) & 0xFFF) / 256.0f : 0.0f;
    d.MaxLOD = mips ? (float)((c0 >> 6) & 0xFFF) / 256.0f : 0.0f;
    if (d.MaxLOD < d.MinLOD)
        d.MaxLOD = d.MinLOD;
    if (FAILED(ID3D11Device_CreateSamplerState(s_dev, &d, &e->s)))
        e->s = NULL;
    return e->s;
}

static D3D11_BLEND blend_factor(uint32_t f, int alpha)
{
    switch (f) {
    case 0:      return D3D11_BLEND_ZERO;
    case 1:      return D3D11_BLEND_ONE;
    case 0x300:  return alpha ? D3D11_BLEND_SRC_ALPHA : D3D11_BLEND_SRC_COLOR;
    case 0x301:  return alpha ? D3D11_BLEND_INV_SRC_ALPHA : D3D11_BLEND_INV_SRC_COLOR;
    case 0x302:  return D3D11_BLEND_SRC_ALPHA;
    case 0x303:  return D3D11_BLEND_INV_SRC_ALPHA;
    case 0x304:  return D3D11_BLEND_DEST_ALPHA;
    case 0x305:  return D3D11_BLEND_INV_DEST_ALPHA;
    case 0x306:  return alpha ? D3D11_BLEND_DEST_ALPHA : D3D11_BLEND_DEST_COLOR;
    case 0x307:  return alpha ? D3D11_BLEND_INV_DEST_ALPHA : D3D11_BLEND_INV_DEST_COLOR;
    case 0x308:  return alpha ? D3D11_BLEND_ONE : D3D11_BLEND_SRC_ALPHA_SAT;
    case 0x8001: case 0x8003: return D3D11_BLEND_BLEND_FACTOR;
    case 0x8002: case 0x8004: return D3D11_BLEND_INV_BLEND_FACTOR;
    default:     return D3D11_BLEND_ONE;
    }
}

static D3D11_BLEND_OP blend_op(uint32_t e)
{
    switch (e) {
    case 0x800A: return D3D11_BLEND_OP_SUBTRACT;
    case 0x800B: return D3D11_BLEND_OP_REV_SUBTRACT;
    case 0x8007: return D3D11_BLEND_OP_MIN;
    case 0x8008: return D3D11_BLEND_OP_MAX;
    default:     return D3D11_BLEND_OP_ADD;
    }
}

static UINT8 write_mask(uint32_t m)
{
    return (UINT8)(((m & 0x00010000u) ? D3D11_COLOR_WRITE_ENABLE_RED : 0)
                 | ((m & 0x00000100u) ? D3D11_COLOR_WRITE_ENABLE_GREEN : 0)
                 | ((m & 0x00000001u) ? D3D11_COLOR_WRITE_ENABLE_BLUE : 0)
                 | ((m & 0x01000000u) ? D3D11_COLOR_WRITE_ENABLE_ALPHA : 0));
}

typedef struct { uint32_t k[5]; ID3D11BlendState *s; } BlendSlot;
static BlendSlot s_blend[128];

static ID3D11BlendState *blend_state(const Nv2aRenderState *r)
{
    int on = r->blend_enable && !r->logic_op;      /* which takes blending's place */
    uint32_t k[5] = { on ? 1u : 0u, on ? r->blend_src : 0, on ? r->blend_dst : 0,
                      on ? r->blend_eq : 0, r->color_mask };
    uint32_t h = (k[0] * 31u + k[1] * 131u + k[2] * 1031u + k[3] * 7u + k[4] * 13u);
    BlendSlot *e = &s_blend[(h ^ (h >> 9)) & 127];
    D3D11_BLEND_DESC d;

    if (e->s && !memcmp(e->k, k, sizeof k))
        return e->s;
    if (e->s)
        ID3D11BlendState_Release(e->s);
    e->s = NULL;
    memcpy(e->k, k, sizeof k);
    memset(&d, 0, sizeof d);
    d.RenderTarget[0].BlendEnable = k[0] ? TRUE : FALSE;
    d.RenderTarget[0].SrcBlend = blend_factor(k[1], 0);
    d.RenderTarget[0].DestBlend = blend_factor(k[2], 0);
    d.RenderTarget[0].BlendOp = blend_op(k[3]);
    d.RenderTarget[0].SrcBlendAlpha = blend_factor(k[1], 1);
    d.RenderTarget[0].DestBlendAlpha = blend_factor(k[2], 1);
    d.RenderTarget[0].BlendOpAlpha = blend_op(k[3]);
    d.RenderTarget[0].RenderTargetWriteMask = write_mask(k[4]);
    if (FAILED(ID3D11Device_CreateBlendState(s_dev, &d, &e->s)))
        e->s = NULL;
    return e->s;
}

static D3D11_COMPARISON_FUNC compare(uint32_t f)
{
    return (f >= 0x200 && f <= 0x207) ? (D3D11_COMPARISON_FUNC)(f - 0x200 + 1)
                                      : D3D11_COMPARISON_ALWAYS;
}

static D3D11_STENCIL_OP stencil_op(uint32_t op)
{
    switch (op) {
    case 0:      return D3D11_STENCIL_OP_ZERO;
    case 0x1E01: return D3D11_STENCIL_OP_REPLACE;
    case 0x1E02: return D3D11_STENCIL_OP_INCR_SAT;
    case 0x1E03: return D3D11_STENCIL_OP_DECR_SAT;
    case 0x150A: return D3D11_STENCIL_OP_INVERT;
    case 0x8507: return D3D11_STENCIL_OP_INCR;
    case 0x8508: return D3D11_STENCIL_OP_DECR;
    default:     return D3D11_STENCIL_OP_KEEP;
    }
}

typedef struct { uint32_t k[10]; ID3D11DepthStencilState *s; } DepthSlot;
static DepthSlot s_depth[128];

/* The CPU rasteriser writes depth whenever depth writes are on, test or no
 * test; the same here (a test that always passes). */
static ID3D11DepthStencilState *depth_state(const Nv2aRenderState *r)
{
    uint32_t k[10] = { r->depth_test_enable ? 1u : 0u, r->depth_test_enable ? r->depth_func : 0,
                       r->depth_write ? 1u : 0u, r->stencil_enable ? 1u : 0u, 0, 0, 0, 0, 0, 0 };
    uint32_t h = 0;
    DepthSlot *e;
    D3D11_DEPTH_STENCIL_DESC d;
    int i;

    if (k[3]) {
        k[4] = r->stencil_func; k[5] = r->stencil_func_mask & 0xFF;
        k[6] = r->stencil_write_mask & 0xFF; k[7] = r->stencil_fail;
        k[8] = r->stencil_zfail; k[9] = r->stencil_zpass;
    }
    for (i = 0; i < 10; i++)
        h = h * 33u + k[i];
    e = &s_depth[(h ^ (h >> 11)) & 127];
    if (e->s && !memcmp(e->k, k, sizeof k))
        return e->s;
    if (e->s)
        ID3D11DepthStencilState_Release(e->s);
    e->s = NULL;
    memcpy(e->k, k, sizeof k);
    memset(&d, 0, sizeof d);
    d.DepthEnable = (k[0] || k[2]) ? TRUE : FALSE;
    d.DepthFunc = k[0] ? compare(k[1]) : D3D11_COMPARISON_ALWAYS;
    d.DepthWriteMask = k[2] ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
    d.StencilEnable = k[3] ? TRUE : FALSE;
    d.StencilReadMask = (UINT8)(k[3] ? k[5] : 0xFF);
    d.StencilWriteMask = (UINT8)(k[3] ? k[6] : 0xFF);
    d.FrontFace.StencilFailOp = stencil_op(k[7]);
    d.FrontFace.StencilDepthFailOp = stencil_op(k[8]);
    d.FrontFace.StencilPassOp = stencil_op(k[9]);
    d.FrontFace.StencilFunc = k[3] ? compare(k[4]) : D3D11_COMPARISON_ALWAYS;
    d.BackFace = d.FrontFace;
    if (FAILED(ID3D11Device_CreateDepthStencilState(s_dev, &d, &e->s)))
        e->s = NULL;
    return e->s;
}

/* The rasteriser with polygon offset's slope part: D3D takes the steeper of the
 * two slopes too. A bias in the state would be rounded to whole depth steps, so
 * that part is the vertex shader's. */
typedef struct { float slope; ID3D11RasterizerState *s; } RasterSlot;
static RasterSlot s_offset[16];

static ID3D11RasterizerState *raster_state(float slope)
{
    static uint32_t next;
    D3D11_RASTERIZER_DESC d;
    RasterSlot *e;
    int i;

    if (slope == 0.0f || slope != slope || isinf(slope))
        return s_raster;
    for (i = 0; i < 16; i++)
        if (s_offset[i].s && s_offset[i].slope == slope)
            return s_offset[i].s;
    e = &s_offset[next++ & 15];
    if (e->s)
        ID3D11RasterizerState_Release(e->s);
    ID3D11RasterizerState_GetDesc(s_raster, &d);
    d.SlopeScaledDepthBias = slope;
    e->slope = slope;
    if (FAILED(ID3D11Device_CreateRasterizerState(s_dev, &d, &e->s)))
        e->s = NULL;
    return e->s ? e->s : s_raster;
}

/* ---- visibility tests --------------------------------------------------------- */

/* Each count the executor asks for (Nv2aRenderState.zpass_id) is one occlusion
 * query, or several when something that does not count is drawn in between.
 * Kept in the order they were begun, which is the order they are asked for. */
typedef struct { uint32_t id; ID3D11Query *q; } Occ;
static Occ         *s_occ;
static uint32_t     s_occ_n, s_occ_cap;
static ID3D11Query *s_occ_free[64];
static uint32_t     s_occ_nfree;
static uint32_t     s_occ_on;       /* the count of the query that is open; 0 none */
static uint32_t     s_occ_lost;     /* a count some of whose draws could not be counted */

/* Count what is drawn from here on towards id (0: nothing). */
static void occ_count(uint32_t id)
{
    ID3D11Query *q = NULL;

    if (id == s_occ_on)
        return;
    if (s_occ_on)
        ID3D11DeviceContext_End(s_ctx, (ID3D11Asynchronous *)s_occ[s_occ_n - 1].q);
    s_occ_on = 0;
    if (!id)
        return;
    if (s_occ_n == s_occ_cap) {
        uint32_t cap = s_occ_cap ? s_occ_cap * 2 : 64;
        Occ *p = (Occ *)realloc(s_occ, cap * sizeof *p);
        if (!p) {
            s_occ_lost = id;
            return;
        }
        s_occ = p;
        s_occ_cap = cap;
    }
    if (s_occ_nfree) {
        q = s_occ_free[--s_occ_nfree];
    } else {
        D3D11_QUERY_DESC d = { D3D11_QUERY_OCCLUSION, 0 };
        if (FAILED(ID3D11Device_CreateQuery(s_dev, &d, &q))) {
            s_occ_lost = id;
            return;
        }
    }
    ID3D11DeviceContext_Begin(s_ctx, (ID3D11Asynchronous *)q);
    s_occ[s_occ_n].id = id;
    s_occ[s_occ_n++].q = q;
    s_occ_on = id;
}

/* The pixels counted towards id. One that cannot be read (the device is gone)
 * says "seen": a title leaves out what it believes hidden. */
static uint32_t occ_result(uint32_t id)
{
    uint64_t sum = id == s_occ_lost ? 1 : 0, t0 = ticks_now();
    uint32_t i, keep = 0;

    if (s_occ_on == id)
        occ_count(0);
    for (i = 0; i < s_occ_n; i++) {
        UINT64 n = 0;
        HRESULT hr;

        if (s_occ[i].id != id) {
            s_occ[keep++] = s_occ[i];
            continue;
        }
        while ((hr = ID3D11DeviceContext_GetData(s_ctx, (ID3D11Asynchronous *)s_occ[i].q,
                                                 &n, sizeof n, 0)) == S_FALSE)
            SwitchToThread();
        sum += FAILED(hr) ? 1 : n;
        if (s_occ_nfree < 64)
            s_occ_free[s_occ_nfree++] = s_occ[i].q;
        else
            ID3D11Query_Release(s_occ[i].q);
    }
    s_occ_n = keep;
    s_stat.occ++;
    s_stat.t_occ += ticks_now() - t0;
    return sum > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)sum;
}

/* ---- the per-draw constants ------------------------------------------------------ */

/* How tex_srv binds the texture of a stage in a dot-product, dependent or bump
 * mode (the executor's rc_dot_stage and BUMPENVMAP): as mode 3, the cube map, or as mode 1. Another
 * mode is itself. */
static uint32_t stage_reads(uint32_t mode)
{
    switch (mode) {
    case 0x0B: case 0x0C: case 0x0E: case 0x12: return 3;
    case 0x06: case 0x07:
    case 0x09: case 0x0D: case 0x0F: case 0x10: return 1;
    default: return mode;
    }
}

/* What the shader's dstage needs of stage i. */
static uint32_t stage_dot_bits(const Nv2aCombiner *rc, int i, const Nv2aTexture *t)
{
    uint32_t mode = (rc->stage_program >> (i * 5)) & 31, from;

    if (!i || (mode != 0x11 && mode != 0x0A && stage_reads(mode) == mode))
        return 0;
    from = i == 1 ? 0 : (rc->other_stage_input >> (8 + i * 4)) & 15;
    return GPU_STAGE_DOT | GPU_STAGE_INPUT(from) | (t && t->pitch ? GPU_STAGE_TEXELS : 0)
         | GPU_STAGE_MAPPING((rc->dot_mapping >> (i * 4 - 4)) & 7);
}

/* What the executor hands over only under a switch of its own: window clip, logic
 * ops, depth replacement, alpha kill and colour keys. `on` and `zt` are the
 * stages' as bound: a stage that reads depths has no texels to cut by. */
static void opt_fill(GpuCombCB *c, const Nv2aRenderState *r, const Nv2aTexture *const st[4],
                     const uint32_t on[4], const uint32_t zt[4][4], uint32_t zeta16)
{
    /* GL_CLEAR 0x1500 to GL_SET 0x150F as GPU_LOGIC wants them. */
    static const uint8_t logic[16] = { 0x0, 0x8, 0x4, 0xC, 0x2, 0xA, 0x6, 0xE,
                                       0x1, 0x9, 0x5, 0xD, 0x3, 0xB, 0x7, 0xF };
    int i, j;

    c->opt[0] = r->window_clip;
    c->opt[1] = r->logic_op ? GPU_LOGIC(logic[r->logic_op & 15]) : 0;
    c->opt[2] = r->depth_replace_stage;
    c->zlim[0] = 0.0f;
    c->zlim[1] = zeta16 ? 65535.0f : 16777215.0f;
    if (r->depth_max > r->depth_min) {
        c->zlim[0] = r->depth_min;
        c->zlim[1] = r->depth_max;
    }
    if (r->window_clip)
        for (i = 0; i < 8; i++)
            for (j = 0; j < 4; j++)
                c->wclip[i][j] = r->window_clip_rects[i][j];
    for (i = 0; i < 4; i++) {
        if (!st[i] || !st[i]->texel_kill || !(on[i] & 1) || zt[i][2])
            continue;
        c->cut[i][0] = (st[i]->texel_kill & 7) | GPU_CUT_ADDR(st[i]->addr_u, st[i]->addr_v)
                     | (alpha_one(st[i]->color) ? GPU_CUT_NO_ALPHA : 0);
        if (st[i]->depth)
            c->cut[i][0] &= ~3u;            /* a volume has no key, as on the CPU route */
        c->cut[i][1] = st[i]->color_key;
        c->cut[i][2] = st[i]->width;
        c->cut[i][3] = st[i]->height;
    }
}

static void comb_fill(GpuCombCB *c, const Nv2aCombiner *rc, const uint32_t on[4],
                      const float uvx[4][4])
{
    int i;
    memset(c, 0, sizeof *c);
    for (i = 0; i < 8; i++) {
        c->cw[i][0] = rc->color_icw[i];
        c->cw[i][1] = rc->color_ocw[i];
        c->cw[i][2] = rc->alpha_icw[i];
        c->cw[i][3] = rc->alpha_ocw[i];
        argb_to_rgba(rc->factor0[i], c->k0[i]);
        argb_to_rgba(rc->factor1[i], c->k1[i]);
    }
    argb_to_rgba(rc->final_c0, c->k0[8]);
    argb_to_rgba(rc->final_c1, c->k1[8]);
    c->misc[0] = rc->control;
    c->misc[1] = rc->final0;
    c->misc[2] = rc->final1;
    c->misc[3] = rc->stage_program;
    /* SET_FOG_COLOR keeps red in bits 0-7. */
    c->fogc[0] = (float)(rc->fog_color & 0xFF) / 255.0f;
    c->fogc[1] = (float)((rc->fog_color >> 8) & 0xFF) / 255.0f;
    c->fogc[2] = (float)((rc->fog_color >> 16) & 0xFF) / 255.0f;
    c->fogc[3] = (float)(rc->fog_color >> 24) / 255.0f;
    for (i = 0; i < 4; i++) {
        c->texon[i] = on[i] | GPU_STAGE_CLIP(rc->clip_plane_mode, i);
        memcpy(c->uvx[i], uvx[i], sizeof c->uvx[i]);
    }
}

/* A batch with no combiner registers (a back end always asks for them, so
 * only if the executor could not give them): texture 0 times the diffuse. */
static void comb_default(Nv2aCombiner *rc, int textured)
{
    memset(rc, 0, sizeof *rc);
    rc->control = 1;
    rc->stage_program = textured ? 1u : 0u;
    rc->color_icw[0] = textured ? 0x04080000u : 0x04200000u;
    rc->alpha_icw[0] = textured ? 0x14180000u : 0x14200000u;
    rc->color_ocw[0] = 0x00000C00u;
    rc->alpha_ocw[0] = 0x00000C00u;
}

static int cull_mode(const Nv2aRenderState *r, uint32_t out[4])
{
    out[0] = out[1] = out[2] = out[3] = 0;
    if (!s_cull_ok || !r->cull_enable)
        return 0;
    out[0] = r->cull_face == 0x0404 ? 1u : r->cull_face == 0x0405 ? 2u
           : r->cull_face == 0x0408 ? 3u : 0u;
    out[1] = r->front_face == 0x0901;
    return out[0] != 0;
}

/* 1: the batch goes through gs_cull. */
static int draw_cb(uint32_t w, uint32_t h, const D3D11_RECT *clip, const Nv2aRenderState *r,
                   const Nv2aVpBatch *vp)
{
    GpuDrawCB c;
    int i, culls;

    memset(&c, 0, sizeof c);
    c.scr[0] = (float)w;
    c.scr[1] = (float)h;
    c.scr[2] = 1.0f / 16777215.0f;
    c.zclip[0] = r->depth_min;
    c.zclip[1] = r->depth_max;
    c.zclip[2] = 1e-6f;
    c.zclip[3] = r->depth_max > r->depth_min ? 1.0f : 0.0f;
    c.fogp[3] = r->poly_offset_bias;
    if (r->depth_replace_stage)             /* ps_comb_z: z neither counts nor clips */
        c.scr[2] = c.zclip[3] = 0.0f;
    else if (r->w_buffer) {
        c.zclip[3] += 2.0f;
        c.scr[3] = r->poly_offset_scale;
        c.area[0] = (float)clip->left;
        c.area[1] = (float)clip->top;
        c.area[2] = (float)clip->right;
        c.area[3] = (float)clip->bottom;
    }
    if (vp) {
        c.aa[0] = vp->aa_sx;
        c.aa[1] = vp->aa_sy;
        c.aa[2] = vp->specular_on ? 1.0f : 0.0f;
        c.aa[3] = vp->fog_enable ? 1.0f : 0.0f;
        c.fogp[0] = (float)vp->fog_mode;
        c.fogp[1] = vp->fog_p0;
        c.fogp[2] = vp->fog_p1;
        for (i = 0; i < 4; i++) {
            c.ts[i][0] = vp->tex_scale[i][0];
            c.ts[i][1] = vp->tex_scale[i][1];
        }
    } else {
        c.aa[0] = c.aa[1] = 1.0f;
        for (i = 0; i < 4; i++)
            c.ts[i][0] = c.ts[i][1] = 1.0f;
    }
    culls = cull_mode(r, c.cull);
    c.atest[0] = r->alpha_test_enable ? 1u : 0u;
    c.atest[1] = r->alpha_func;
    c.atest[2] = r->alpha_ref & 0xFF;
    cbuffer_set(s_cb_draw, &c, sizeof c);
    return culls || (r->w_buffer && !r->depth_replace_stage);
}

/* Bind the target, its depth buffer, states, stages and constants shared by
 * both kinds of batch. Returns 0 to skip the batch. */
static int bind_common(const Nv2aSurface *ns, const Nv2aRenderState *r,
                         const Nv2aTexture *const st[4], const Nv2aCombiner *rc,
                         const Nv2aVpBatch *vp)
{
    ID3D11ShaderResourceView *srv[12] = { NULL };
    ID3D11SamplerState *smp[4] = { NULL, NULL, NULL, NULL };
    ID3D11Buffer *cbs[3];
    Zeta *z = NULL;
    D3D11_VIEWPORT vp11;
    D3D11_RECT sc;
    GpuCombCB cc;
    float bf[4], uvx[4][4];
    uint32_t on[4], zt[4][4], w, h;
    int i, opt_in;
    Surf *s = NULL;

    if (ns->color_va) {
        if (!(s = surf_get(ns)))
            return 0;
        surf_begin(s, 0);
        w = s->w;
        h = s->h;
        if (r->zeta_va)
            z = zeta_get(r->zeta_va, w, h, zeta_bits(ns));
    } else {
        if (!(z = zeta_alone(ns, r->zeta_va)))
            return 0;
        w = z->w;
        h = z->h;
    }
    if (!r->depth_test_enable && !r->stencil_enable)
        z = NULL;                           /* not touched: a stage may read it */
    /* Held while the other stages are looked up: one of them could push an
     * earlier stage's texture out of the cache. */
    for (i = 0; i < 4; i++) {
        uint32_t as = (rc->stage_program >> (i * 5)) & 31;
        uint32_t mode = as == 0x0D && st[i] && st[i]->depth ? 2 : stage_reads(as);
        ID3D11ShaderResourceView *v = st[i] ? stage_srv(st[i], mode, s, z, &on[i], uvx[i], zt[i])
                                            : NULL;
        if (!st[i]) {
            memset(zt[i], 0, sizeof zt[i]);
            on[i] = 0;
            uvx[i][0] = uvx[i][1] = 1.0f;
            uvx[i][2] = uvx[i][3] = 0.0f;
        }
        if (!v)
            on[i] = 0;
        if (v) {
            ID3D11ShaderResourceView_AddRef(v);
            srv[(on[i] & 4) ? 4 + i : (on[i] & 8) ? 8 + i : i] = v;
            smp[i] = sampler(st[i]);
        }
    }
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, s ? 1 : 0, s ? &s->rtv : NULL, z ? z->dsv : NULL);
    vp11.TopLeftX = 0;
    vp11.TopLeftY = 0;
    vp11.Width = (float)w;
    vp11.Height = (float)h;
    vp11.MinDepth = 0.0f;
    vp11.MaxDepth = 1.0f;
    ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp11);
    /* The CPU rasteriser draws nothing outside the clip. */
    sc.left = (LONG)ns->clip_x;
    sc.top = (LONG)ns->clip_y;
    sc.right = (LONG)(ns->clip_x + ns->width < w ? ns->clip_x + ns->width : w);
    sc.bottom = (LONG)(ns->clip_y + ns->height < h ? ns->clip_y + ns->height : h);
    ID3D11DeviceContext_RSSetScissorRects(s_ctx, 1, &sc);
    ID3D11DeviceContext_RSSetState(s_ctx, raster_state(r->w_buffer ? 0.0f : r->poly_offset_scale));
    argb_to_rgba(r->blend_color, bf);
    if (r->blend_enable && (r->blend_src == 0x8003 || r->blend_src == 0x8004
                            || r->blend_dst == 0x8003 || r->blend_dst == 0x8004))
        bf[0] = bf[1] = bf[2] = bf[3];        /* CONSTANT_ALPHA */
    ID3D11DeviceContext_OMSetBlendState(s_ctx, blend_state(r), bf, 0xFFFFFFFFu);
    ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, depth_state(r), r->stencil_ref & 0xFF);
    comb_fill(&cc, rc, on, (const float (*)[4])uvx);
    for (i = 1; i < 4; i++)
        cc.texon[i] |= stage_dot_bits(rc, i, st[i]);
    memcpy(&cc.qz[1], rc->eye, sizeof rc->eye);
    for (i = 0; i < 4; i++) {
        memcpy(cc.bump[i], rc->bump[i], sizeof cc.bump[i]);
        memcpy(cc.bumpl[i], &rc->bump[i][4], 2 * sizeof(float));
    }
    memcpy(cc.zt, zt, sizeof cc.zt);
    opt_fill(&cc, r, st, on, (const uint32_t (*)[4])zt, zeta_bits(ns) == 16);
    if (r->logic_op && s) {
        ID3D11ShaderResourceView *before = surf_copy_srv(s);
        ID3D11DeviceContext_PSSetShaderResources(s_ctx, 12, 1, &before);
    }
    cbuffer_set(s_cb_comb, &cc, sizeof cc);
    ID3D11DeviceContext_GSSetShader(s_ctx, draw_cb(w, h, &sc, r, vp) ? s_gs_cull : NULL, NULL, 0);
    cbs[0] = s_cb_draw;
    cbs[1] = s_cb_comb;
    cbs[2] = s_cb_vpc;
    ID3D11DeviceContext_VSSetConstantBuffers(s_ctx, 0, 3, cbs);
    ID3D11DeviceContext_GSSetConstantBuffers(s_ctx, 0, 1, cbs);
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 0, 2, cbs);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 12, srv);
    for (i = 0; i < 12; i++)
        if (srv[i])
            ID3D11ShaderResourceView_Release(srv[i]);
    ID3D11DeviceContext_PSSetSamplers(s_ctx, 0, 4, smp);
    opt_in = cc.opt[0] || cc.opt[1];
    for (i = 0; i < 4; i++)
        opt_in |= cc.cut[i][0] || (on[i] & 8);
    ID3D11DeviceContext_PSSetShader(s_ctx, ps_comb(opt_in, r->depth_replace_stage ? PS_REPLACE
                                                   : z && r->w_buffer ? PS_W : PS_Z), NULL, 0);
    if (z && ((r->depth_test_enable && r->depth_write) || r->stencil_enable))
        z->wseq = ++s_wseq;
    if (s) {
        surf_wrote(s);
        note_show(s, ns);
    }
    return 1;
}

/* ---- draw: batches the executor transformed ------------------------------------- */

typedef struct {
    float pos[4], d0[4], d1[4], t[4][4], fog[4];
} ScreenVertex;

static ScreenVertex *s_sv;
static uint32_t      s_sv_cap;

static void be_draw(const Nv2aSurface *ns, const Nv2aBatch *b)
{
    const Nv2aTexture *st[4];
    Nv2aCombiner rc_default;
    const Nv2aCombiner *rc = b->comb;
    UINT stride = sizeof(ScreenVertex), offset = 0;
    LARGE_INTEGER t0, t1;
    uint32_t i, k;

    if (s_lost || !b->count)
        return;
    QueryPerformanceCounter(&t0);
    if (b->count > s_sv_cap) {
        ScreenVertex *p = (ScreenVertex *)realloc(s_sv, (size_t)b->count * sizeof *p);
        if (!p)
            return;
        s_sv = p;
        s_sv_cap = b->count;
    }
    for (i = 0; i < 4; i++)
        st[i] = b->ex ? b->stages[i] : (i == 0 ? b->texture : NULL);
    if (!rc) {
        comb_default(&rc_default, st[0] != NULL);
        rc = &rc_default;
    }
    for (i = 0; i < b->count; i++) {
        const Nv2aVertex *v = &b->vertices[i];
        ScreenVertex *o = &s_sv[i];
        o->pos[0] = v->x; o->pos[1] = v->y; o->pos[2] = v->z; o->pos[3] = v->rhw;
        if (b->ex) {
            const Nv2aVertexEx *x = &b->ex[i];
            memcpy(o->d0, x->d0, sizeof o->d0);
            memcpy(o->d1, x->d1, sizeof o->d1);
            memcpy(o->t, x->t, sizeof o->t);
            o->fog[0] = x->fog;
        } else {
            argb_to_rgba(v->diffuse, o->d0);
            o->d1[0] = o->d1[1] = o->d1[2] = 0.0f;
            o->d1[3] = 1.0f;
            memset(o->t, 0, sizeof o->t);
            if (b->texture) {
                o->t[0][0] = v->u / (float)b->texture->width;
                o->t[0][1] = v->v / (float)b->texture->height;
            }
            for (k = 0; k < 4; k++)
                o->t[k][3] = 1.0f;
            o->fog[0] = 1.0f;
        }
        o->fog[1] = o->fog[2] = o->fog[3] = 0.0f;
    }
    if (!bind_common(ns, b->state, st, rc, NULL)
        || !ring_fill(&s_vbr, s_sv, b->count * (UINT)sizeof(ScreenVertex), 16, &offset)) {
        s_stat.skipped++;
        return;
    }
    ID3D11DeviceContext_IASetInputLayout(s_ctx, s_layout_screen);
    ID3D11DeviceContext_IASetPrimitiveTopology(s_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetVertexBuffers(s_ctx, 0, 1, &s_vbr.b, &stride, &offset);
    ID3D11DeviceContext_VSSetShader(s_ctx, s_vs_screen, NULL, 0);
    occ_count(b->state->zpass_id);
    ID3D11DeviceContext_Draw(s_ctx, b->count, 0);
    s_stat.draws++;
    s_stat.tris += b->count / 3;
    QueryPerformanceCounter(&t1);
    s_stat.ticks += (uint64_t)(t1.QuadPart - t0.QuadPart);
}

/* ---- draw_vp: vertex programs on the GPU ------------------------------------------ */

typedef struct {
    uint64_t hash;
    uint32_t len, mask, used;
    uint32_t (*words)[4];
    ID3D11VertexShader *vs;
    ID3D11InputLayout *layout;
    int bad;
} VpShader;

#define VP_SLOTS 512u
static VpShader s_vps[VP_SLOTS];
static VpShader *s_vp_last;
static uint32_t  s_vp_last_gen, s_vp_last_mask;
static uint32_t  s_vpc_gen;
static int       s_vpc_valid;

static void vp_free(VpShader *v)
{
    if (v->layout) ID3D11InputLayout_Release(v->layout);
    if (v->vs) ID3D11VertexShader_Release(v->vs);
    free(v->words);
    memset(v, 0, sizeof *v);
}

static VpShader *vp_shader(const Nv2aVpBatch *b)
{
    static GpuVpIns ins[GPU_VP_SLOTS];
    D3D11_INPUT_ELEMENT_DESC el[16];
    uint64_t h;
    VpShader *v;
    ID3DBlob *code;
    char *src;
    uint32_t n, a, ne = 0;

    if (s_vp_last && s_vp_last_gen == b->program_gen && s_vp_last_mask == b->attr_mask)
        return s_vp_last->bad ? NULL : s_vp_last;
    if (!b->program_len || b->program_len > GPU_VP_SLOTS)
        return NULL;
    h = hash_bytes((const uint8_t *)b->program, (size_t)b->program_len * 16)
        ^ ((uint64_t)b->attr_mask * 0x9E3779B97F4A7C15ull);
    v = &s_vps[(uint32_t)(h ^ (h >> 32)) & (VP_SLOTS - 1)];
    if (!(v->hash == h && v->len == b->program_len && v->mask == b->attr_mask && v->words
          && !memcmp(v->words, b->program, (size_t)b->program_len * 16))) {
        vp_free(v);
        v->hash = h;
        v->len = b->program_len;
        v->mask = b->attr_mask;
        v->words = (uint32_t (*)[4])malloc((size_t)b->program_len * 16);
        if (v->words)
            memcpy(v->words, b->program, (size_t)b->program_len * 16);
        n = gpu_vp_decode(b->program, b->program_len, ins);
        src = n ? gpu_hlsl_vp(ins, n, b->attr_mask) : NULL;
        code = src ? compile(src, "vertex program", "vs_vp", "vs_5_0",
                             D3DCOMPILE_OPTIMIZATION_LEVEL1) : NULL;
        free(src);
        if (code) {
            for (a = 0; a < 16; a++)
                if (b->attr_mask & (1u << a)) {
                    el[ne].SemanticName = "ATTR";
                    el[ne].SemanticIndex = a;
                    el[ne].Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
                    el[ne].InputSlot = 0;
                    el[ne].AlignedByteOffset = D3D11_APPEND_ALIGNED_ELEMENT;
                    el[ne].InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;
                    el[ne].InstanceDataStepRate = 0;
                    ne++;
                }
            if (FAILED(ID3D11Device_CreateVertexShader(s_dev, ID3D10Blob_GetBufferPointer(code),
                                                       ID3D10Blob_GetBufferSize(code), NULL, &v->vs))
                || (ne && FAILED(ID3D11Device_CreateInputLayout(s_dev, el, ne,
                                     ID3D10Blob_GetBufferPointer(code),
                                     ID3D10Blob_GetBufferSize(code), &v->layout)))) {
                if (v->vs) ID3D11VertexShader_Release(v->vs);
                v->vs = NULL;
                v->layout = NULL;
            }
            ID3D10Blob_Release(code);
        }
        v->bad = !v->vs;
        if (v->bad) {
            static int told;
            if (told++ < 8)
                LOG("a vertex program (%u slots) could not be made into a shader; its "
                    "batches are not drawn\n", b->program_len);
        }
    }
    v->used = s_frame;
    s_vp_last = v;
    s_vp_last_gen = b->program_gen;
    s_vp_last_mask = b->attr_mask;
    return v->bad ? NULL : v;
}

static void be_draw_vp(const Nv2aSurface *ns, const Nv2aVpBatch *b)
{
    Nv2aCombiner rc_default;
    const Nv2aCombiner *rc = b->comb;
    UINT stride = 0, offset = 0, ib_at = 0;
    LARGE_INTEGER t0, t1;
    VpShader *v;
    uint32_t a;

    if (s_lost || !b->index_count || !b->vertex_count)
        return;
    QueryPerformanceCounter(&t0);
    for (a = 0; a < 16; a++)
        if (b->attr_mask & (1u << a))
            stride += 16;
    v = vp_shader(b);
    if (!b->comb) {
        comb_default(&rc_default, b->stages[0] != NULL);
        rc = &rc_default;
    }
    if (!v || !bind_common(ns, b->state, b->stages, rc, b)) {
        s_stat.skipped++;
        return;
    }
    if (!s_vpc_valid || b->constants_gen != s_vpc_gen) {
        cbuffer_set(s_cb_vpc, b->constants, 192 * 16);
        s_vpc_gen = b->constants_gen;
        s_vpc_valid = 1;
    }
    if (stride && !ring_fill(&s_vbr, b->attrs, b->vertex_count * stride, 16, &offset)) {
        s_stat.skipped++;
        return;
    }
    if (!ring_fill(&s_ibr, b->indices, b->index_count * 4u, 4, &ib_at)) {
        s_stat.skipped++;
        return;
    }
    ID3D11DeviceContext_IASetInputLayout(s_ctx, v->layout);
    ID3D11DeviceContext_IASetPrimitiveTopology(s_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    if (stride)
        ID3D11DeviceContext_IASetVertexBuffers(s_ctx, 0, 1, &s_vbr.b, &stride, &offset);
    ID3D11DeviceContext_IASetIndexBuffer(s_ctx, s_ibr.b, DXGI_FORMAT_R32_UINT, ib_at);
    ID3D11DeviceContext_VSSetShader(s_ctx, v->vs, NULL, 0);
    occ_count(b->state->zpass_id);
    ID3D11DeviceContext_DrawIndexed(s_ctx, b->index_count, 0, 0);
    s_stat.draws++;
    s_stat.vp_draws++;
    s_stat.tris += b->index_count / 3;
    QueryPerformanceCounter(&t1);
    s_stat.ticks += (uint64_t)(t1.QuadPart - t0.QuadPart);
}

/* ---- clear --------------------------------------------------------------------- */

/* Depth-stencil states for a clear of part of a depth buffer: write depth,
 * stencil or both, whatever is there. */
static ID3D11DepthStencilState *s_depth_clear[4];

static ID3D11DepthStencilState *depth_clear_state(uint32_t what)
{
    D3D11_DEPTH_STENCIL_DESC d;
    if (s_depth_clear[what & 3])
        return s_depth_clear[what & 3];
    memset(&d, 0, sizeof d);
    d.DepthEnable = (what & 1) ? TRUE : FALSE;
    d.DepthWriteMask = (what & 1) ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
    d.DepthFunc = D3D11_COMPARISON_ALWAYS;
    d.StencilEnable = (what & 2) ? TRUE : FALSE;
    d.StencilReadMask = 0xFF;
    d.StencilWriteMask = 0xFF;
    d.FrontFace.StencilFailOp = D3D11_STENCIL_OP_REPLACE;
    d.FrontFace.StencilDepthFailOp = D3D11_STENCIL_OP_REPLACE;
    d.FrontFace.StencilPassOp = D3D11_STENCIL_OP_REPLACE;
    d.FrontFace.StencilFunc = D3D11_COMPARISON_ALWAYS;
    d.BackFace = d.FrontFace;
    if (FAILED(ID3D11Device_CreateDepthStencilState(s_dev, &d, &s_depth_clear[what & 3])))
        s_depth_clear[what & 3] = NULL;
    return s_depth_clear[what & 3];
}

/* A clear the views' own clears cannot do: a triangle over the clear's
 * rectangle (viewport and scissor), colour through cbits, depth and stencil
 * through what (1 depth, 2 stencil) at z and stencil value sv. */
static void quad_clear(Surf *s, Zeta *z, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1,
                       uint32_t cbits, const float c[4], uint32_t what, float zv, uint32_t sv)
{
    GpuCombCB cc;
    D3D11_VIEWPORT vp;
    D3D11_RECT sc;
    D3D11_BLEND_DESC bd;
    ID3D11BlendState *bs = NULL;

    memset(&bd, 0, sizeof bd);
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_ZERO;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = (UINT8)(cbits & 0xF);
    if (FAILED(ID3D11Device_CreateBlendState(s_dev, &bd, &bs)))
        return;
    occ_count(0);                           /* a clear is not what a test asks about */
    memset(&cc, 0, sizeof cc);
    memcpy(cc.fill, c, sizeof cc.fill);
    cc.qz[0] = zv;
    cbuffer_set(s_cb_comb, &cc, sizeof cc);
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, s ? 1 : 0, s ? &s->rtv : NULL,
                                           (what && z) ? z->dsv : NULL);
    vp.TopLeftX = (float)x0;
    vp.TopLeftY = (float)y0;
    vp.Width = (float)(x1 - x0);
    vp.Height = (float)(y1 - y0);
    vp.MinDepth = 0;
    vp.MaxDepth = 1;
    ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
    sc.left = (LONG)x0;
    sc.top = (LONG)y0;
    sc.right = (LONG)x1;
    sc.bottom = (LONG)y1;
    ID3D11DeviceContext_RSSetScissorRects(s_ctx, 1, &sc);
    ID3D11DeviceContext_RSSetState(s_ctx, s_raster);
    ID3D11DeviceContext_OMSetBlendState(s_ctx, bs, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, what ? depth_clear_state(what) : s_depth_off,
                                               sv & 0xFF);
    ID3D11DeviceContext_IASetInputLayout(s_ctx, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(s_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(s_ctx, s_vs_quad, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(s_ctx, 1, 1, &s_cb_comb);
    ID3D11DeviceContext_GSSetShader(s_ctx, NULL, NULL, 0);
    ID3D11DeviceContext_PSSetShader(s_ctx, s_ps_fill, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 1, 1, &s_cb_comb);
    ID3D11DeviceContext_Draw(s_ctx, 3, 0);
    ID3D11BlendState_Release(bs);
}

/* The top `rows` rows of z from those of `from`, which is as wide. */
static void quad_depth(Zeta *z, const Zeta *from, uint32_t rows)
{
    ID3D11ShaderResourceView *none = NULL;
    D3D11_VIEWPORT vp;
    D3D11_RECT sc;

    occ_count(0);                           /* not the title's pixels */
    /* `from` may still be bound for drawing: bind z first, then read it. */
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 0, NULL, z->dsv);
    memset(&vp, 0, sizeof vp);
    vp.Width = (float)z->w;
    vp.Height = (float)rows;
    vp.MaxDepth = 1;
    ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
    sc.left = sc.top = 0;
    sc.right = (LONG)z->w;
    sc.bottom = (LONG)rows;
    ID3D11DeviceContext_RSSetScissorRects(s_ctx, 1, &sc);
    ID3D11DeviceContext_RSSetState(s_ctx, s_raster);
    ID3D11DeviceContext_OMSetDepthStencilState(s_ctx, depth_clear_state(1), 0);
    ID3D11DeviceContext_IASetInputLayout(s_ctx, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(s_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(s_ctx, s_vs_quad, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(s_ctx, 1, 1, &s_cb_comb);
    ID3D11DeviceContext_GSSetShader(s_ctx, NULL, NULL, 0);
    ID3D11DeviceContext_PSSetShader(s_ctx, s_ps_depth, NULL, 0);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &from->srv);
    ID3D11DeviceContext_Draw(s_ctx, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(s_ctx, 0, 1, &none);
}

/* CLEAR_SURFACE: Z 0x1, stencil 0x2, colour R 0x10 G 0x20 B 0x40 A 0x80, over
 * the rectangle the CPU rasteriser clears. */
static void be_clear(const Nv2aSurface *ns, const Nv2aRenderState *rs,
                     uint32_t flags, uint32_t argb, uint32_t zstencil)
{
    Surf *s = NULL;
    Zeta *z = NULL;
    float c[4], zv = 0.0f;
    uint32_t cbits = (flags >> 4) & 0xF, what = 0;
    uint32_t x0 = ns->clear_x0, y0 = ns->clear_y0, x1 = ns->clear_x1, y1 = ns->clear_y1, w, h;
    int whole;

    if (s_lost || (ns->color_va && !(s = surf_get(ns))))
        return;
    if (rs && rs->zeta_va && (!s || (flags & 3)))
        z = s ? zeta_get(rs->zeta_va, s->w, s->h, zeta_bits(ns)) : zeta_alone(ns, rs->zeta_va);
    if (!s) {
        if (!z)
            return;
        cbits = 0;
    }
    w = s ? s->w : z->w;
    h = s ? s->h : z->h;
    if (x1 > w) x1 = w;
    if (y1 > h) y1 = h;
    if (x0 >= x1 || y0 >= y1)
        return;
    whole = x0 == 0 && y0 == 0 && x1 == w && y1 == h;
    argb_to_rgba(argb, c);
    if ((flags & 3) && z) {
        int z16 = zeta_bits(ns) == 16;
        zv = (float)(z16 ? (zstencil & 0xFFFF) : (zstencil >> 8)) / 16777215.0f;
        what = ((flags & 1) ? 1u : 0u) | ((flags & 2) && !z16 ? 2u : 0u);
    }
    if (cbits) {
        surf_begin(s, whole && cbits == 0xF);
        if (whole && cbits == 0xF)
            ID3D11DeviceContext_ClearRenderTargetView(s_ctx, s->rtv, c);
        surf_wrote(s);
    }
    if (what)
        z->wseq = ++s_wseq;
    if (what && whole) {
        ID3D11DeviceContext_ClearDepthStencilView(s_ctx, z->dsv,
            ((what & 1) ? D3D11_CLEAR_DEPTH : 0) | ((what & 2) ? D3D11_CLEAR_STENCIL : 0),
            zv, (UINT8)(zstencil & 0xFF));
        what = 0;
    }
    if ((cbits && !(whole && cbits == 0xF)) || what)
        quad_clear(s, z, x0, y0, x1, y1, (cbits && !(whole && cbits == 0xF)) ? cbits : 0,
                   c, what, zv, zstencil & 0xFF);
    if (s)
        s->used = s_frame;
}

/* ---- the 2D engine's copy --------------------------------------------------------- */

/* Target to target, when the source is one (the usual case: a title copies the
 * scene it has just drawn). Anything else, such as a source the title's CPU
 * wrote, goes through guest memory: both rectangles are brought up to date
 * there, and what is kept of them is compared with it again. */
static int be_blit(const Nv2aBlit *b)
{
    uint32_t sb = (b->h - 1) * b->src_pitch + b->w * b->bytes_per_pixel;
    uint32_t db = (b->h - 1) * b->dst_pitch + b->w * b->bytes_per_pixel;
    Surf *s, *d = NULL;
    uint32_t i;

    if (s_lost)
        return 0;
    s = surf_over(b->src_va, b->src_va + sb);
    if (s && !s->swz && s->bpp == b->bytes_per_pixel && s->pitch == b->src_pitch
        && b->src_va >= s->va && (b->src_va - s->va) % s->bpp == 0
        && !spans_meet(b->src_va, sb, b->dst_va, db)) {
        uint32_t off = b->src_va - s->va, x = off % s->pitch / s->bpp, y = off / s->pitch;
        Nv2aSurface ns;

        memset(&ns, 0, sizeof ns);
        /* The target the destination is part of, or one of its own. */
        d = surf_over(b->dst_va, b->dst_va + db);
        ns.color_va = d && !d->swz && d->pitch == b->dst_pitch && d->va <= b->dst_va
                      ? d->va : b->dst_va;
        off = b->dst_va - ns.color_va;
        ns.pitch = b->dst_pitch;
        ns.bytes_per_pixel = b->bytes_per_pixel;
        ns.clip_x = off % b->dst_pitch / b->bytes_per_pixel;
        ns.clip_y = off / b->dst_pitch;
        ns.width = b->w;
        ns.height = b->h;
        d = NULL;
        if (x + b->w <= s->w && y + b->h <= s->h && off % b->bytes_per_pixel == 0) {
            s->used = s_frame;              /* not the one a new target replaces */
            surf_refresh(s);
            d = surf_get(&ns);
        }
        if (d && d != s) {
            D3D11_BOX box;
            box.left = x;
            box.top = y;
            box.front = 0;
            box.right = x + b->w;
            box.bottom = y + b->h;
            box.back = 1;
            surf_begin(d, !ns.clip_x && !ns.clip_y && b->w == d->w && b->h == d->h);
            ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 0, NULL, NULL);
            ID3D11DeviceContext_CopySubresourceRegion(s_ctx, (ID3D11Resource *)d->tex, 0,
                                                      ns.clip_x, ns.clip_y, 0,
                                                      (ID3D11Resource *)s->tex, 0, &box);
            surf_wrote(d);
            s_stat.rt_copies++;
            return 1;
        }
    }
    surf_readback_over(b->src_va, b->src_va + sb);
    surf_readback_over(b->dst_va, b->dst_va + db);
    for (i = 0; i < MAX_SURF; i++)
        if (s_surf[i].tex && spans_meet(s_surf[i].va, s_surf[i].bytes, b->dst_va, db))
            s_surf[i].checked = s_frame - 1;
    for (i = 0; i < TEX_SLOTS; i++)
        s_tex[i].checked = s_frame - 1;
    return 0;
}

/* ---- flip and present ------------------------------------------------------------ */

/* Before the flip's window copy: the surface the window will show (the
 * executor's drawn surface) into guest memory. */
static void be_present_sync(void)
{
    if (!s_lost && s_show)
        surf_readback(s_show, RB_SHOW);
}

static void be_flip(void)
{
    static LARGE_INTEGER freq, last;
    LARGE_INTEGER now;
    HRESULT hr;

    s_frame++;
    if (!s_frame)
        s_frame = 1;
    s_show_stale = 1;               /* as the executor's drawn surface goes stale */
    if (!s_lost && FAILED(hr = ID3D11Device_GetDeviceRemovedReason(s_dev))) {
        s_lost = 1;
        LOG("the device was lost (0x%08lX): the CPU rasteriser draws from here on\n",
            (unsigned long)hr);
        nv2a_backend_register(NULL);
        return;
    }
    if ((s_frame & 511) == 0)
        tex_sweep();
    QueryPerformanceCounter(&now);
    if (!freq.QuadPart) {
        QueryPerformanceFrequency(&freq);
        last = now;
    }
    if (now.QuadPart - last.QuadPart >= freq.QuadPart * 5) {
        double secs = (double)(now.QuadPart - last.QuadPart) / (double)freq.QuadPart;
        double ms = 1000.0 / (double)freq.QuadPart;
        char most[3][96];
        int i, k;

        STAT_LOG("%.1f s: %llu draws (%llu vertex-program), %llu triangles, %.0f ms submitting; "
            "%llu shaders compiled, %llu batches skipped; constants %llu written, "
            "%llu unchanged; vertex/index rings wrapped %llu times\n", secs,
            (unsigned long long)s_stat.draws, (unsigned long long)s_stat.vp_draws,
            (unsigned long long)s_stat.tris, (double)s_stat.ticks * ms,
            (unsigned long long)s_stat.compiles, (unsigned long long)s_stat.skipped,
            (unsigned long long)s_stat.cb_written, (unsigned long long)s_stat.cb_same,
            (unsigned long long)s_stat.ring_wraps);
        STAT_LOG("  targets: %llu read back (shown %llu, other shape over them %llu, sampled "
            "in another shape %llu, evicted %llu), %llu uploaded (new %llu, CPU-written "
            "%llu), %llu sampled in place, %llu self-copies, %llu cube faces copied\n",
            (unsigned long long)(s_stat.rb[RB_SHOW] + s_stat.rb[RB_OVERLAP]
                                 + s_stat.rb[RB_SAMPLE] + s_stat.rb[RB_EVICT]),
            (unsigned long long)s_stat.rb[RB_SHOW], (unsigned long long)s_stat.rb[RB_OVERLAP],
            (unsigned long long)s_stat.rb[RB_SAMPLE], (unsigned long long)s_stat.rb[RB_EVICT],
            (unsigned long long)(s_stat.up[UP_NEW] + s_stat.up[UP_CPU]),
            (unsigned long long)s_stat.up[UP_NEW], (unsigned long long)s_stat.up[UP_CPU],
            (unsigned long long)s_stat.rt_reads, (unsigned long long)s_stat.rt_copies,
            (unsigned long long)s_stat.cube_copies);
        for (k = 0; k < 3; k++) {
            Remade *best = NULL;
            for (i = 0; i < 16; i++)
                if (s_remade[i].n && (!best || s_remade[i].n > best->n))
                    best = &s_remade[i];
            most[k][0] = 0;
            if (best) {
                snprintf(most[k], sizeof most[k], "; %08X %ux%u fmt %02X pitch %u lv %u x%u%s",
                         best->offset, best->w, best->h, best->color, best->pitch,
                         best->levels, best->n, best->rt ? " (over a target)" : "");
                best->n = 0;
            }
        }
        STAT_LOG("  textures: %llu made, %llu re-made%s%s%s\n",
            (unsigned long long)s_stat.tex_made, (unsigned long long)s_stat.tex_redone,
            most[0], most[1], most[2]);
        if (s_stat.occ)
            STAT_LOG("  visibility tests: %llu counted, %.0f ms waiting for them\n",
                     (unsigned long long)s_stat.occ, (double)s_stat.t_occ * ms);
        STAT_LOG("  ms: decoding %.0f, reading back %.0f, uploading %.0f, hashing %.0f\n",
            (double)s_stat.t_decode * ms, (double)s_stat.t_readback * ms,
            (double)s_stat.t_upload * ms, (double)s_stat.t_hash * ms);
        memset(&s_stat, 0, sizeof s_stat);
        memset(s_remade, 0, sizeof s_remade);
        last = now;
    }
}

/* ---- start --------------------------------------------------------------------------- */

static const Nv2aBackend s_backend = {
    be_clear, be_draw, be_flip,
    NV2A_BACKEND_WANT_PIPELINE | NV2A_BACKEND_CLIPS_HOMOGENEOUS | NV2A_BACKEND_GPU_VERTEX_PROGRAMS
        | NV2A_BACKEND_CUBE_MAPS | NV2A_BACKEND_VOLUME_TEXTURES,
    be_draw_vp,
    be_blit
};

static int make_shaders(void)
{
    static const D3D11_INPUT_ELEMENT_DESC el[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(ScreenVertex, pos),  D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(ScreenVertex, d0),   D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR",    1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(ScreenVertex, d1),   D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(ScreenVertex, t[0]), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(ScreenVertex, t[1]), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(ScreenVertex, t[2]), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 3, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(ScreenVertex, t[3]), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 4, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(ScreenVertex, fog),  D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    const char *src = gpu_hlsl_pipeline();
    UINT fl = D3DCOMPILE_OPTIMIZATION_LEVEL3;
    ID3DBlob *vs = compile(src, "pipeline", "vs_screen", "vs_5_0", fl);
    ID3DBlob *gs = compile(src, "pipeline", "gs_cull", "gs_5_0", fl);
    ID3DBlob *vq = compile(src, "pipeline", "vs_quad", "vs_5_0", fl);
    ID3DBlob *pf = compile(src, "pipeline", "ps_fill", "ps_5_0", fl);
    ID3DBlob *pd = compile(src, "pipeline", "ps_depth", "ps_5_0", fl);
    int ok = vs && gs && vq && pf && pd && ps_comb(0, PS_Z) != NULL;

    if (ok)
        ok = SUCCEEDED(ID3D11Device_CreateVertexShader(s_dev, ID3D10Blob_GetBufferPointer(vs),
                           ID3D10Blob_GetBufferSize(vs), NULL, &s_vs_screen))
          && SUCCEEDED(ID3D11Device_CreateInputLayout(s_dev, el, sizeof el / sizeof el[0],
                           ID3D10Blob_GetBufferPointer(vs), ID3D10Blob_GetBufferSize(vs),
                           &s_layout_screen))
          && SUCCEEDED(ID3D11Device_CreateGeometryShader(s_dev, ID3D10Blob_GetBufferPointer(gs),
                           ID3D10Blob_GetBufferSize(gs), NULL, &s_gs_cull))
          && SUCCEEDED(ID3D11Device_CreateVertexShader(s_dev, ID3D10Blob_GetBufferPointer(vq),
                           ID3D10Blob_GetBufferSize(vq), NULL, &s_vs_quad))
          && SUCCEEDED(ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(pf),
                           ID3D10Blob_GetBufferSize(pf), NULL, &s_ps_fill))
          && SUCCEEDED(ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(pd),
                           ID3D10Blob_GetBufferSize(pd), NULL, &s_ps_depth));
    if (vs) ID3D10Blob_Release(vs);
    if (gs) ID3D10Blob_Release(gs);
    if (vq) ID3D10Blob_Release(vq);
    if (pf) ID3D10Blob_Release(pf);
    if (pd) ID3D10Blob_Release(pd);
    return ok;
}

static int make_states(void)
{
    D3D11_RASTERIZER_DESC r;
    D3D11_BLEND_DESC b;
    D3D11_DEPTH_STENCIL_DESC d;

    memset(&r, 0, sizeof r);
    r.FillMode = D3D11_FILL_SOLID;
    r.CullMode = D3D11_CULL_NONE;          /* gs_cull decides, from projected positions */
    r.DepthClipEnable = FALSE;             /* window z clips only by SET_CLIP_MIN/MAX */
    r.ScissorEnable = TRUE;                /* the clip, or a clear's rectangle */
    memset(&b, 0, sizeof b);
    b.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    b.RenderTarget[0].DestBlend = D3D11_BLEND_ZERO;
    b.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    b.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    b.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
    b.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    b.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    memset(&d, 0, sizeof d);
    d.DepthEnable = FALSE;
    d.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    d.DepthFunc = D3D11_COMPARISON_ALWAYS;
    return SUCCEEDED(ID3D11Device_CreateRasterizerState(s_dev, &r, &s_raster))
        && SUCCEEDED(ID3D11Device_CreateBlendState(s_dev, &b, &s_blend_off))
        && SUCCEEDED(ID3D11Device_CreateDepthStencilState(s_dev, &d, &s_depth_off))
        && (s_cb_draw = cbuffer_make(sizeof(GpuDrawCB))) != NULL
        && (s_cb_comb = cbuffer_make(sizeof(GpuCombCB))) != NULL
        && (s_cb_vpc = cbuffer_make(192 * 16)) != NULL;
}

static void adapter_name(char *out, size_t cap)
{
    IDXGIDevice *xd = NULL;
    IDXGIAdapter *ad = NULL;
    DXGI_ADAPTER_DESC desc;

    snprintf(out, cap, "unknown adapter");
    if (SUCCEEDED(ID3D11Device_QueryInterface(s_dev, &IID_IDXGIDevice, (void **)&xd))) {
        if (SUCCEEDED(IDXGIDevice_GetAdapter(xd, &ad))) {
            if (SUCCEEDED(IDXGIAdapter_GetDesc(ad, &desc)))
                snprintf(out, cap, "%ls", desc.Description);
            IDXGIAdapter_Release(ad);
        }
        IDXGIDevice_Release(xd);
    }
}

static int device_start(void)
{
    static const D3D_FEATURE_LEVEL want[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    D3D_FEATURE_LEVEL got;
    char name[160];
    HRESULT hr;
    const char *e;

    memset(s_cb_shadow, 0, sizeof s_cb_shadow);     /* no buffer written yet */
    hr = D3D11CreateDevice(NULL, GPU_D3D11_DRIVER, NULL, 0, want, 2,
                           D3D11_SDK_VERSION, &s_dev, &got, &s_ctx);
    if (FAILED(hr))
        hr = D3D11CreateDevice(NULL, GPU_D3D11_DRIVER, NULL, 0, want + 1, 1,
                               D3D11_SDK_VERSION, &s_dev, &got, &s_ctx);
    if (FAILED(hr)) {
        LOG("no hardware device (0x%08lX); trying WARP, the software one\n", (unsigned long)hr);
        hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, want + 1, 1,
                               D3D11_SDK_VERSION, &s_dev, &got, &s_ctx);
    }
    if (FAILED(hr)) {
        LOG("could not create a D3D11 device (0x%08lX)\n", (unsigned long)hr);
        return 0;
    }
    if (!(s_tex = (Tex *)calloc(TEX_SLOTS, sizeof *s_tex)) || !make_states() || !make_shaders()) {
        LOG("could not create the shaders or states\n");
        return 0;
    }
    e = getenv("RECOMP_STRIP_ALT_WINDING");
    s_cull_ok = e && strcmp(e, "0") != 0;
    adapter_name(name, sizeof name);
    LOG("drawing on %s (feature level %x.%x); culling %s\n", name,
        (unsigned)got >> 12, ((unsigned)got >> 8) & 0xF,
        s_cull_ok ? "as the title asks" : "off (RECOMP_STRIP_ALT_WINDING is not on)");
    return 1;
}

int gpu_d3d11_backend_start(void)
{
    static volatile LONG state;     /* 0 not tried, 1 starting, 2 running, 3 off */
    const char *e = getenv("RECOMP_GPU_BACKEND");

    if (state >= 2)
        return state == 2;
    if (!e || _stricmp(e, "d3d11") != 0) {
        if (e && *e && strcmp(e, "0") != 0 && InterlockedCompareExchange(&state, 3, 0) == 0)
            LOG("RECOMP_GPU_BACKEND=%s is not a back end this build has (d3d11)\n", e);
        return 0;
    }
    if (InterlockedCompareExchange(&state, 1, 0) != 0)
        return 0;
    if (!device_start()) {
        LOG("RECOMP_GPU_BACKEND=d3d11 is off: the CPU rasteriser draws\n");
        InterlockedExchange(&state, 3);
        return 0;
    }
    nv2a_backend_register_with_present_sync(&s_backend, be_present_sync);
    nv2a_backend_set_zpass_result(occ_result);
    InterlockedExchange(&state, 2);
    return 1;
}

#endif /* _WIN32 */
