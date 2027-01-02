/*
 * gpu_hlsl.h -- HLSL for the D3D11 render back end (RECOMP_GPU_BACKEND=d3d11).
 *
 * Portable C, no graphics API: it only writes shader source, so it builds and
 * is tested on every host. gpu_d3d11.c compiles what it writes.
 *
 *   gpu_hlsl_pipeline()  the shaders every draw shares: constant buffers, the
 *                        vertex shader for batches the executor transformed
 *                        (vs_screen), the culling geometry shader (gs_cull),
 *                        the NV2A pixel pipeline (ps_comb: four texture stages,
 *                        the register combiners and the final combiner), and
 *                        a quad for masked clears (vs_quad, ps_fill).
 *   gpu_vp_decode() /    a title's vertex program as a vertex shader with the
 *   gpu_hlsl_vp()        same output layout, so ps_comb draws both.
 *
 * The executor's CPU path is the specification: the decode follows the field
 * table and the read/write rules of nv2a_vsh_interp.c, the pixel pipeline
 * follows nv2a_combiner.c and the executor's stage fetch, and gpu_vp_eval()
 * runs a decoded program with the generated shader's rules, so a test can
 * hold the decode against nv2a_vsh_run().
 */
#ifndef XBOXRECOMP_GPU_HLSL_H
#define XBOXRECOMP_GPU_HLSL_H

#include <stdint.h>

#define GPU_VP_SLOTS 136                /* program memory, as NV2A_VSH_SLOTS */

enum { GPU_VP_TEMP = 1, GPU_VP_INPUT = 2, GPU_VP_CONST = 3 };
enum { GPU_VP_OUT_NONE, GPU_VP_OUT_OPOS, GPU_VP_OUT_REG, GPU_VP_OUT_CONST };
#define GPU_VP_NO_DST 0xFF

typedef struct {
    uint8_t mux;        /* GPU_VP_TEMP (idx 0-12, 12 = oPos), _INPUT, _CONST */
    uint8_t idx;        /* temp or input; a constant's index is in c */
    uint8_t c, rel;     /* constant index, and whether a0.x is added */
    uint8_t neg;
    uint8_t sw[4];      /* component read for x, y, z, w */
} GpuVpSrc;

typedef struct {
    uint8_t mac, ilu;               /* op codes as the microcode has them */
    uint8_t mac_dst, mac_mask;      /* temp 0-12 or GPU_VP_NO_DST; x=8 .. w=1 */
    uint8_t ilu_dst, ilu_mask;
    uint8_t out_kind, out_addr, out_mask, out_from_ilu;
    uint8_t reads;                  /* bit k: source k is read */
    GpuVpSrc src[3];
} GpuVpIns;

/* Decode slots [0, len) up to and including the first FINAL. Returns the
 * instruction count, or 0 if no slot carries FINAL. */
uint32_t gpu_vp_decode(const uint32_t (*prog)[4], uint32_t len, GpuVpIns *out);

/* Nonzero if any instruction writes c[] (the shader then keeps a copy). */
int gpu_vp_writes_constants(const GpuVpIns *ins, uint32_t n);

/* One vertex through decoded instructions, by the rules the generated shader
 * follows: in[16] inputs, c[192] constants (written into a private copy),
 * out: oPos, and the output registers o[1..12] as the program left them
 * (o[3]/o[4] colours, o[5] fog, o[9..12] texture coordinates). */
void gpu_vp_eval(const GpuVpIns *ins, uint32_t n, const float in[16][4],
                 const float c[192][4], float opos[4], float o[13][4]);

/* The vertex shader "vs_vp" for decoded instructions, with an input
 * ATTR<i> for every bit i of attr_mask, after the shared header. malloc'd;
 * NULL if out of memory. */
char *gpu_hlsl_vp(const GpuVpIns *ins, uint32_t n, uint32_t attr_mask);

/* The shared shaders (static text). The pixel shaders ps_comb, ps_comb_w (the depth
 * is w) and ps_comb_z (the depth is a DOT_ZW stage's) come in two versions: with
 * GPU_OPT_IN defined they also read volume textures (t8-t11) and GpuCombCB.opt.xy
 * and .cut, with a copy of the target in t12. Without it they ignore those. */
const char *gpu_hlsl_pipeline(void);

/* Bits of GpuCombCB.texon for the dot-product, dependent and bump stages: the stage is
 * one, its texture is addressed in texels, and which stage's colour it works on
 * (SET_SHADER_OTHER_STAGE_INPUT) read by which mapping (SET_DOT_RGBMAPPING). */
#define GPU_STAGE_DOT          0x100u
#define GPU_STAGE_TEXELS       0x200u
#define GPU_STAGE_INPUT(st)    ((uint32_t)(st) << 12)
#define GPU_STAGE_MAPPING(map) ((uint32_t)(map) << 16)
/* Stage i's four bits of SET_SHADER_CLIP_PLANE_MODE where texon has them:
 * s, t, r, q from 16 up, set where 0 and above is cut rather than below 0. */
#define GPU_STAGE_CLIP(mode, i) ((((mode) >> ((i) * 4)) & 15u) << 4)

/* Constant-buffer layouts the shaders above declare. Sizes are multiples
 * of 16 bytes, as D3D11 requires. */
typedef struct {
    float    scr[4];        /* surface width, height (real pixels), 1/16777215; polygon
                               offset's scale, for a w-buffer */
    float    zclip[4];      /* SET_CLIP_MIN, SET_CLIP_MAX, near w; 1 when they clip, 2
                               added for a w-buffer */
    float    aa[4];         /* anti-aliasing scale x, y (vertex programs), specular on, fog on */
    float    fogp[4];       /* fog mode, p0, p1; polygon offset's bias, in depth steps */
    float    ts[4][2];      /* texture-coordinate scale s, t per stage (vertex programs) */
    uint32_t cull[4];       /* 0 none, 1 drop front, 2 drop back, 3 drop all; front is CCW */
    uint32_t atest[4];      /* alpha test on, function (GL), reference 0-255 */
    float    area[4];       /* what is drawn: left, top, right, bottom (the clip) */
} GpuDrawCB;

/* GpuCombCB.zt[i][2]. The compare function (SET_SHADOW_COMPARE_FUNC) is in bits
 * 0-2, the address modes in bits 12-15 (u) and 16-19 (v). */
#define GPU_DEPTH_COMPARE 0x010u    /* 0 or 1, by r/q against the depth */
#define GPU_DEPTH_WORD    0x020u    /* a depth buffer read as a 32-bit colour */
#define GPU_DEPTH_PACKED  0x040u    /* the texture holds the words, not depths */
#define GPU_DEPTH_NEAREST 0x080u    /* one texel, not four weighted */
#define GPU_DEPTH_16      0x100u    /* D16, not D24S8 */
#define GPU_DEPTH_BORDER  0x200u    /* outside a BORDER axis: the border's depth */

/* GpuCombCB.cut[i][0]: Nv2aTexture.texel_kill in bits 0-2, the address modes in
 * bits 4-7 (u) and 8-11 (v). */
#define GPU_CUT_NO_ALPHA  0x1000u   /* the key's alpha is not compared */
#define GPU_CUT_ADDR(u, v) (((u) & 15u) << 4 | ((v) & 15u) << 8)
/* GpuCombCB.opt[1] for a logic op as its truth table: bit 3 is what becomes of
 * drawn 1 over 1, bit 2 of 1 over 0, bit 1 of 0 over 1, bit 0 of 0 over 0. */
#define GPU_LOGIC(table)  (0x10u | (table))

typedef struct {
    uint32_t cw[8][4];      /* colour ICW, colour OCW, alpha ICW, alpha OCW */
    float    k0[9][4];      /* factor 0 per stage; [8]: final combiner's */
    float    k1[9][4];
    uint32_t misc[4];       /* control, final0, final1, stage program */
    float    fogc[4];       /* fog colour, r g b */
    uint32_t texon[4];      /* stage i: 1 has a texture, 2 alpha reads 1, 4 cube map, 8 volume,
                               GPU_STAGE_* and GPU_STAGE_CLIP */
    float    fill[4];       /* ps_fill's colour */
    float    uvx[4][4];     /* stage i: scale s, t and offset s, t into a render target */
    float    qz[4];         /* vs_quad's window z, 0..1; for ps_comb y z w: SET_EYE_VECTOR */
    uint32_t zt[4][4];      /* stage i reads depths: width, height, GPU_DEPTH_* (0: it
                               does not), the border's depth */
    float    bump[4][4];    /* stage i's bump environment matrix, m00 m01 m10 m11 */
    float    bumpl[4][4];   /* and its luminance scale and offset, -, - */
    /* The executor's opt-in parts; all 0 when a title uses none. */
    uint32_t opt[4];        /* window clip (1 inside, 2 outside), logic op (GPU_LOGIC), the
                               stage that replaces depth, - */
    float    zlim[4];       /* the replaced depth's least and largest, -, - */
    uint32_t cut[4][4];     /* stage i: GPU_CUT_*, the colour key, texture width, height */
    int32_t  wclip[8][4];   /* window clip: left, top, right, bottom */
} GpuCombCB;

#endif /* XBOXRECOMP_GPU_HLSL_H */
