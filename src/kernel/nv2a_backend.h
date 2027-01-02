/*
 * NV2A render back-end interface.
 *
 * The pushbuffer executor (nv2a_pb_exec.c) decodes what a title asks the GPU
 * to do. By default it carries that out itself, on the CPU, into guest memory.
 * A game project can instead register a back end -- a D3D11 renderer, say --
 * and the executor hands it the work in already-decoded form:
 *
 *   surface state + clears, triangles (transformed to surface pixels, with
 *   per-vertex colour and texel-space UVs), the texture each batch samples,
 *   and the flip that ends a frame.
 *
 * Everything is called on the NV2A poll thread, one call at a time, so a back
 * end may create its window and device lazily on the first call and pump its
 * window messages from flip().
 *
 * Fixed-function, pre-transformed and vertex-program batches all arrive the
 * same way: the executor transforms fixed-function vertices itself, runs
 * vertex programs on the CPU (nv2a_vsh_interp.c) and clips at the near plane,
 * so a back end only ever sees surface pixels. Blend, depth, alpha, cull and
 * stencil state arrive in Nv2aRenderState.
 *
 * A back end that draws "texture x diffuse" sees stage 0 and the diffuse
 * colour. One that emulates the pixel pipeline itself (all four texture stages
 * and the register combiners) sets NV2A_BACKEND_WANT_PIPELINE in
 * Nv2aBackend.flags and then also receives Nv2aBatch.ex / stages / comb. The
 * executor builds that data only for such a back end, so every other path is
 * unchanged. Extend Nv2aBatch rather than adding callbacks.
 */
#ifndef NV2A_BACKEND_H
#define NV2A_BACKEND_H

#include <stdint.h>

#include "nv2a_combiner.h"      /* Nv2aCombiner: the pixel pipeline's registers */

/* The colour surface being drawn into, in real (anti-aliased) pixels.
 * aa_sx/aa_sy give the anti-aliasing factor, so width/aa_sx is the logical
 * size the title thinks it renders at (e.g. 640x480).
 *
 * A title draws a shadow map with no colour surface. color_va and
 * bytes_per_pixel are then 0, pitch is the depth surface's own (its address is
 * Nv2aRenderState.zeta_va), a clear has only the Z and stencil bits, and only
 * depth and stencil are drawn. */
typedef struct {
    uint32_t color_va;          /* guest address of pixel (0,0); 0: no colour
                                 * surface, only depth and stencil are drawn */
    uint32_t width, height;     /* clip rectangle size, real pixels */
    uint32_t pitch;             /* bytes per row */
    uint32_t bytes_per_pixel;   /* 2 or 4 */
    uint32_t aa_sx, aa_sy;      /* 1 or 2 each */
    /* SET_SURFACE_FORMAT as the title wrote it: colour format in bits 0-3,
     * zeta format in bits 4-7 (1 Z16, 2 Z24S8), type in bits 8-11 (2:
     * swizzled, log2 width and height in bits 16-23 and 24-31), anti-aliasing
     * in bits 12-15. A back end that keeps surfaces of its own needs it to put
     * a swizzled surface back into guest memory the way the title reads it,
     * and to read the depth clear value (Z16: the low 16 bits). Appended
     * last, so a back end built against the older struct is unaffected. */
    uint32_t format;
    /* Where the clip rectangle starts (real pixels): the CPU rasteriser
     * draws nothing outside clip_x .. clip_x + width, clip_y .. clip_y +
     * height, and a title can narrow it to a window of a bigger surface
     * (an options list scrolled under a frame). A back end should scissor
     * to it. Appended last. */
    uint32_t clip_x, clip_y;
    /* What a CLEAR_SURFACE fills now, as the CPU rasteriser fills it, x0 .. x1
     * and y0 .. y1 exclusive: the clip rectangle for a linear surface; for a
     * swizzled one SET_CLEAR_RECT when the title sent both halves, cut to
     * the surface. Appended last. */
    uint32_t clear_x0, clear_y0, clear_x1, clear_y1;
    /* Bytes per row of the depth surface: its width when color_va is 0.
     * Appended last. */
    uint32_t zeta_pitch;
} Nv2aSurface;

/* A texture as the title programmed it. uv in Nv2aVertex are in texels. */
typedef struct {
    uint32_t offset;            /* guest address of texel (0,0) */
    uint32_t width, height;
    uint32_t pitch;             /* linear formats only */
    uint32_t color;             /* NV097 colour-format code */
    uint32_t addr_u, addr_v;    /* NV097 wrap mode per axis (1 wrap, 3 clamp) */
    /* Mip levels stored after level 0 (the format word's MIPMAP_LEVELS; 1 for
     * a linear texture) and the raw SET_TEXTURE_FILTER word (MIN in bits
     * 16-23). A back end that ignores them samples level 0. */
    uint32_t levels, filter;
    /* Palettised formats (P8, colour code 0x0B): guest address of the palette
     * (A8R8G8B8 entries) and how many entries it holds; 0 for every other
     * format. A back end that ignores them cannot draw a P8 texture, and the
     * executor's own sampler already reads the palette. Appended last, so a
     * back end built against the older struct is unaffected. */
    uint32_t palette, palette_len;
    /* Only with NV2A_BACKEND_CUBE_MAPS: 1 for a cube map, whose six faces
     * (+X -X +Y -Y +Z -Z, each with its mip levels) start face_stride bytes
     * apart from offset; 0 otherwise. A cube map's stage coordinates are the
     * direction, not normalised. Appended last. */
    uint32_t cube, face_stride;
    /* A depth texture (D24S8 0x2A and 0x2E, D16 0x2C and 0x30) in a projective
     * stage gives 0 or 1, by how r/q compares with the depth there:
     * SET_SHADOW_COMPARE_FUNC (0 never, 1 r > z, 2 ==, 3 >=, 4 <, 5 !=, 6 <=,
     * 7 always). With border_on a texel outside a BORDER axis is `border`, a
     * word in the texture's own format. Appended last. */
    uint32_t shadow_func, border, border_on;
    /* SET_TEXTURE_CONTROL0 as the title wrote it: enable in bit 30, the
     * lowest and highest mip level sampled in bits 18-29 and 6-17 (4.8 fixed
     * point), log2 of the largest anisotropy in bits 4-5. 0: not written.
     * Appended last. */
    uint32_t control0;
    /* Only with NV2A_BACKEND_VOLUME_TEXTURES: how many slices a volume texture
     * has, and its wrap mode along them; 0 otherwise. It is read with all of
     * s t r, divided by q. Appended last. */
    uint32_t depth, addr_w;
    /* Texels that drop a pixel, depth and all, whether or not the combiners use
     * the stage. Bit 2, alpha kill: where the stage reads an alpha of 0. Bits
     * 0-1, colour key: a nearest texel equal to color_key (A8R8G8B8; alpha
     * not compared for a format without one) loses its alpha (1), loses its
     * alpha and colour (2) or drops the pixel (3). Only ever set under
     * RECOMP_TEXEL_KILL=1. Appended last. */
    uint32_t texel_kill, color_key;
} Nv2aTexture;

typedef struct {
    float    x, y, z;           /* surface pixels; z as the title produced it */
    float    rhw;               /* 1/w, 1 for pre-transformed batches */
    uint32_t diffuse;           /* 0xAARRGGBB */
    float    u, v;              /* texels */
} Nv2aVertex;

/* Mip level `level` of tex as a texture of its own: where it starts, its size
 * and the levels from there on, ready for nv2a_backend_decode_texture, or for
 * copying as it is when it is compressed. The levels follow one another with
 * no padding, each at least 1x1 (a compressed one at least one 4x4 block).
 * Returns 0 for a level the texture does not have and for a format the
 * executor cannot sample. It reads nothing but *tex, so any thread may call
 * it; `out` may be `tex`. */
int nv2a_backend_texture_level(const Nv2aTexture *tex, uint32_t level, Nv2aTexture *out);

/* Render state as the title set it, in NV2A's own (OpenGL) enum values:
 * blend factors GL_ZERO/GL_ONE/0x300..0x308/0x8001..0x8004, equations
 * GL_FUNC_ADD 0x8006 etc., compare functions GL_NEVER 0x200 .. GL_ALWAYS 0x207.
 * color_mask uses NV2A's bytes: A 0x01000000, R 0x00010000, G 0x100, B 0x1. */
typedef struct {
    uint32_t blend_enable, blend_src, blend_dst, blend_eq, blend_color;
    uint32_t alpha_test_enable, alpha_func, alpha_ref;   /* ref 0..255 */
    uint32_t depth_test_enable, depth_func, depth_write;
    uint32_t color_mask;
    uint32_t cull_enable, cull_face, front_face;
    uint32_t zeta_va;                                    /* 0: no depth surface */
    /* 1: depth is the clip w, 1 / (rhw interpolated linearly on the screen),
     * in depth steps rounded down, and not z, which then may be anything.
     * depth_min/max are then limits on w. See nv2a_wbuffer.h. Only ever set
     * under RECOMP_WBUFFER=1. */
    uint32_t w_buffer;
    float    depth_min, depth_max;                       /* SET_CLIP_MIN/MAX */
    /* SET_STENCIL_*: compare function as above; ops GL_KEEP 0x1E00, GL_ZERO 0,
     * GL_REPLACE 0x1E01, GL_INCR 0x1E02, GL_DECR 0x1E03, GL_INVERT 0x150A,
     * GL_INCR_WRAP 0x8507, GL_DECR_WRAP 0x8508. Reset values GL_ALWAYS, masks
     * 0xFF, GL_KEEP. A title can confine a pass to the pixels an earlier pass
     * marked (a full-screen quad that only marked pixels pass); a back end
     * that ignores these draws that pass over the whole surface. */
    uint32_t stencil_enable, stencil_func, stencil_ref, stencil_func_mask;
    uint32_t stencil_write_mask, stencil_fail, stencil_zfail, stencil_zpass;
    /* Polygon offset: each pixel's depth moves by poly_offset_scale times the
     * steeper of the triangle's two depth slopes per pixel, plus
     * poly_offset_bias, both in the depth buffer's own steps, and stays within
     * the buffer's range. Both 0 when the title has it off for what it draws.
     * Appended last. */
    float poly_offset_scale, poly_offset_bias;
    /* A visibility test is counting: the pixels this draw puts on the surface
     * (past the depth, stencil and alpha tests) add to this count. 0: none, as
     * always in clear(). See nv2a_backend_set_zpass_result. Appended last. */
    uint32_t zpass_id;
    /* How the drawn colour and the one there combine bit by bit, in place of
     * blending: GL_CLEAR 0x1500 .. GL_SET 0x150F; 0: not at all. Only ever set
     * under RECOMP_LOGIC_OP=1. Appended last. */
    uint32_t logic_op;
    /* The stage (2 or 3) in DOT_ZW mode that gives a pixel its depth: the dot
     * product of the stage before it over its own, in depth steps rounded down.
     * A pixel outside depth_min .. depth_max is not drawn. 0: depth is the
     * triangle's. Only ever set under RECOMP_DEPTH_REPLACE=1. */
    uint32_t depth_replace_stage;
    /* 1: draw only inside one of these eight rectangles, 2: only outside all of
     * them, 0: anywhere. Surface pixels, x0 y0 x1 y1, x1 and y1 excluded. For
     * draws, not for clears. Only ever set under RECOMP_WINDOW_CLIP=1. */
    uint32_t window_clip;
    int32_t  window_clip_rects[8][4];
} Nv2aRenderState;

/* What the NV2A's pixel pipeline sees per vertex, for a back end that emulates
 * the register combiners rather than drawing texture x colour. Parallel to
 * Nv2aBatch.vertices. d0/d1 are clamped to 0..1 (d1 is 0,0,0,1 with specular
 * off); fog is the fog factor before the pixel stage clamps it (1 = no fog);
 * t[] are the texture coordinates s t r q per stage, with s and t already
 * divided by the texture size for a linear (texel-addressed) texture, so a
 * back end samples t.xy / t.w. */
typedef struct {
    float d0[4], d1[4];
    float fog;
    float t[4][4];
} Nv2aVertexEx;

typedef struct {
    const Nv2aVertex  *vertices;    /* triangle list: count is a multiple of 3 */
    uint32_t           count;
    const Nv2aTexture *texture;     /* NULL: untextured */
    const Nv2aRenderState *state;
    /* Only with NV2A_BACKEND_WANT_PIPELINE (NULL otherwise). Appended last. */
    const Nv2aVertexEx *ex;         /* per vertex, parallel to vertices */
    const Nv2aTexture  *stages[4];  /* texture per stage; NULL = none bound */
    const Nv2aCombiner *comb;       /* the pixel pipeline's registers */
} Nv2aBatch;

/* A vertex-program batch handed over untransformed, for a back end that runs
 * the program on the GPU (NV2A_BACKEND_GPU_VERTEX_PROGRAMS + Nv2aBackend.draw_vp).
 * The executor only gathers the program's inputs:
 *
 *   attrs: vertex_count vertices, each the inputs v[i] for every bit i set in
 *          attr_mask, as float4, packed in ascending i (so the stride is
 *          16 * popcount(attr_mask) bytes). Component conversion (D3DCOLOR,
 *          shorts, current values for absent arrays) is already done.
 *   indices: index_count (a multiple of 3) triangle-list indices into attrs;
 *          strips, fans and quads are already expanded.
 *   program: program_len microcode slots (4 dwords each) from the start slot to
 *          the FINAL instruction, in the format xemu's vsh.c documents.
 *   constants: the 192 float4 constants c[0..191]. The program may write
 *          constants; the back end applies those writes to a private copy.
 *   *_gen: change whenever the program / the constants change, for caching
 *          compiled shaders and constant uploads.
 *
 * The program leaves oPos in surface pixels with w = clip w (the XDK tail does
 * the viewport scale and the perspective divide), so a back end scales x and y
 * by aa_sx / aa_sy, as for pre-transformed vertices. Like the executor's own
 * path, it then draws a w of +0 or +infinity at w = 1 (a program that never
 * divided by w, or a 0 RHW). Fog is the fixed pipeline's job, so its registers
 * ride along; oD1 is used as the program writes it, as the executor's own path
 * does. Triangle strips arrive in the order the executor's own path draws
 * them, so RECOMP_STRIP_ALT_WINDING applies to both. */
typedef struct {
    uint32_t        vertex_count;
    const float    *attrs;
    uint32_t        index_count;
    const uint32_t *indices;
    uint32_t        attr_mask;
    uint32_t        program_len;
    const uint32_t (*program)[4];
    uint32_t        program_gen;
    const float   (*constants)[4];
    uint32_t        constants_gen;
    float           aa_sx, aa_sy;
    uint32_t        specular_on;                /* oD1 is used as written (else 0,0,0,1);
                                                   the executor reports 1, as its CPU path uses it */
    uint32_t        fog_enable, fog_mode;       /* SET_FOG_ENABLE / SET_FOG_MODE */
    float           fog_p0, fog_p1;             /* SET_FOG_PARAMS */
    float           tex_scale[4][2];            /* s,t multiplier per stage: 1/size for
                                                   texel-addressed (linear) textures, else 1 */
    const Nv2aRenderState *state;
    const Nv2aTexture *stages[4];
    const Nv2aCombiner *comb;
} Nv2aVpBatch;

/* A copy by the 2D engine (NV_IMAGE_BLIT, what D3D's CopyRects sends): w x h
 * pixels of bytes_per_pixel from src_va to dst_va, the guest addresses of each
 * rectangle's first pixel. The rectangles may overlap. */
typedef struct {
    uint32_t src_va, src_pitch;
    uint32_t dst_va, dst_pitch;
    uint32_t w, h;
    uint32_t bytes_per_pixel;   /* 1, 2 or 4 */
} Nv2aBlit;

typedef struct {
    /* flags: CLEAR_SURFACE bits (Z 0x1, stencil 0x2, colour 0xF0).
     * zstencil: SET_ZSTENCIL_CLEAR_VALUE (depth in the top 24 bits for Z24S8). */
    void (*clear)(const Nv2aSurface *s, const Nv2aRenderState *rs,
                  uint32_t flags, uint32_t argb, uint32_t zstencil);
    void (*draw)(const Nv2aSurface *s, const Nv2aBatch *b);
    void (*flip)(void);
    /* NV2A_BACKEND_* bits. Appended last: a back end whose initialiser stops
     * at flip leaves it 0, which asks for nothing. */
    uint32_t flags;
    /* Only with NV2A_BACKEND_GPU_VERTEX_PROGRAMS: vertex-program batches go
     * here instead of to draw(), untransformed. Leave NULL otherwise. */
    void (*draw_vp)(const Nv2aSurface *s, const Nv2aVpBatch *b);
    /* A copy by the 2D engine, with RECOMP_IMAGE_BLIT=1, on the thread that
     * calls draw(). 1: the back end has made it. 0: the executor makes it in
     * guest memory when this returns, so what the back end holds of both
     * rectangles has to be there by then, and what it keeps of the destination
     * is out of date. NULL (a back end built against the older struct): the
     * executor calls present_sync, when there is one, and copies in guest
     * memory. Appended last. */
    int (*blit)(const Nv2aBlit *b);
} Nv2aBackend;

/* Nv2aBackend.flags bits (0: the historical behaviour). */

/* The back end clips triangles in homogeneous space, so a vertex-program or
 * fixed-function triangle that reaches behind the eye is handed over whole,
 * with the signed 1/w in Nv2aVertex.rhw (negative behind the eye), instead of
 * being clipped to the near plane by the executor. A vertex with w == 0 still
 * drops its triangle. The CPU rasteriser path is unchanged. */
#define NV2A_BACKEND_CLIPS_HOMOGENEOUS 0x1u

/* The back end runs vertex programs itself (draw_vp). The executor then skips
 * its CPU interpreter for vertex-program batches and hands the raw program
 * inputs over; Nv2aVpBatch carries the stage textures and combiner registers
 * itself. Needs a loaded program and indices below 64 K; anything else takes
 * the CPU route unchanged. */
#define NV2A_BACKEND_GPU_VERTEX_PROGRAMS 0x2u

/* The back end wants Nv2aBatch.ex / stages / comb. */
#define NV2A_BACKEND_WANT_PIPELINE     0x4u

/* With WANT_PIPELINE or GPU_VERTEX_PROGRAMS: stages whose texture is a cube
 * map are handed over (Nv2aTexture.cube, face_stride) instead of left NULL.
 * The CPU rasteriser samples them (CUBEMAP stage mode: the face the
 * direction points at; other modes: face 0). */
#define NV2A_BACKEND_CUBE_MAPS         0x8u

/* With WANT_PIPELINE or GPU_VERTEX_PROGRAMS: a 3D_PROJECTIVE stage whose
 * texture is a volume says so (Nv2aTexture.depth, addr_w). Without it, or
 * without RECOMP_VOLUME_TEXTURES=1, such a stage is handed over as if its
 * texture had two dimensions. */
#define NV2A_BACKEND_VOLUME_TEXTURES   0x10u

/* Which pixels a draw or a clear may touch: x0 <= x < x1, y0 <= y < y1, in real
 * pixels from color_va, and nothing when x0 == x1 or y0 == y1. Nv2aSurface has
 * only the size of the clip rectangle, not where it starts: a title can narrow
 * the clip to a window of a bigger surface (a list scrolled inside a frame), and
 * a back end that ignores this draws and clears outside that window.
 *
 *   draw rect:  SET_SURFACE_CLIP. Use it as the scissor.
 *   clear rect: what CLEAR_SURFACE fills, the same as the draw rect, except on a
 *               swizzled surface when the title sent both halves of
 *               SET_CLEAR_RECT. Then it is that, cut to the surface.
 *
 * Ask from inside draw() or clear(), on the thread that calls them: the answer
 * is the surface's being drawn or cleared now. */
typedef struct {
    uint32_t x0, y0, x1, y1;
} Nv2aRect;
void nv2a_backend_draw_rect(Nv2aRect *out);
void nv2a_backend_clear_rect(Nv2aRect *out);

/* Register (or, with NULL, remove) the back end. Call before the title starts
 * submitting work; the executor must also be enabled (RECOMP_PB_EXEC). */
void nv2a_backend_register(const Nv2aBackend *backend);

/* Register a back end that must synchronize a surface into guest memory
 * before the flip's window snapshot or framebuffer dump. With RECOMP_FB_DUMP
 * set, the dumps outside a flip ask for it too: one with each report, and one
 * after each of the first 8 batches of a run that drew something. It is never
 * asked for per draw beyond those. present_sync runs synchronously on the
 * executor thread and must complete pending GPU work and readback before
 * returning; it must not present a window. flip still runs after the snapshot
 * and dump. A NULL present_sync disables synchronization;
 * a NULL backend removes both registrations. A later nv2a_backend_register
 * call replaces both registrations. */
void nv2a_backend_register_with_present_sync(const Nv2aBackend *backend,
                                             void (*present_sync)(void));

/* Visibility tests (the title's GET_REPORT: "how many pixels of this could be
 * seen?"). A back end that can count registers `result` after itself;
 * registering or removing a back end takes it away again. Every draw then says
 * in Nv2aRenderState.zpass_id which count it adds to. result(id) returns that
 * count, waiting for the GPU if it must, and the executor does not use the id
 * again. Ids go up by one and are asked for in that order, each once.
 *
 * It is called on the executor thread, never per draw and not at the report
 * either: a report waits until the title could miss it (the end of a stretch of
 * pushbuffer, a semaphore release, a flip), so that the tests of one stretch
 * cost one wait. Without `result` a report reads what the CPU rasteriser
 * counted, which is 0 when a back end draws. */
void nv2a_backend_set_zpass_result(uint32_t (*result)(uint32_t id));

/* Decode a whole texture to 0xAARRGGBB, row-major, width*height entries; of a
 * volume (Nv2aTexture.depth) every slice after the other, so * depth as well.
 * Handles every format the executor can sample (swizzled, linear, DXT).
 * Returns 0 if the format is not supported. */
int nv2a_backend_decode_texture(const Nv2aTexture *tex, uint32_t *argb_out);

/* D3D's semaphore, for a title that sets no target with
 * nv2a_pb_set_semaphore_target below: `va` returns its guest VA, or 0 while
 * there is none. It is asked each time, since D3D moves the word on a device
 * reset. With `fill`, method 0x0310's fence bits follow that word under every
 * walker. RECOMP_D3D_DEVICE sets this up (xbox_memory_layout.c); NULL, 0 turns
 * it off, as at the start.
 *
 * Threading: `va` is called on the NV2A poll thread, while it executes a
 * method, so it must return at once and not wait for the title or a host GPU.
 * Call nv2a_pb_set_d3d_semaphore itself before that thread starts. */
void nv2a_pb_set_d3d_semaphore(uint32_t (*va)(void), int fill);

/* Where BACK_END_WRITE_SEMAPHORE_RELEASE (0x1D70) values land: the guest VA
 * of the semaphore the title reads GPU progress from (for XDK D3D, the
 * pointer at device+0x30). The executor writes each release there once it
 * has executed everything before it -- which is
 * what lets D3D's fence waits and ring-space checks see real progress.
 *
 * ponytail: the title supplies the address instead of the executor resolving
 * the semaphore context DMA object through RAMIN. */
void nv2a_pb_set_semaphore_target(uint32_t guest_va);

#endif /* NV2A_BACKEND_H */
