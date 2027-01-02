/*
 * gpu_hlsl.c -- HLSL for the D3D11 render back end. See gpu_hlsl.h.
 *
 * Vertex programs. The decode is nv2a_vsh_interp.c's, field for field (its
 * table at the top of that file): a source mux of 1 reads a temp (13-15 read
 * R0), 2 an input, 3 or 0 a constant, c + a0.x when relative and c[0] when
 * that leaves 0-191; temp 12 is oPos; with both units busy the ILU writes R1;
 * both units read before either writes; ARL writes only a0.x. Arithmetic is
 * run_mac() and run_ilu(): RCP of 0 is +infinity, RCC keeps its result's
 * size within 5.42101e-20 .. 1.884467e19, LOG of 0 is -infinity, and a MAC op
 * that computes nothing (ARL, 14, 15) passes A through to an output write.
 *
 * The one difference is c[] writes. The CPU interpreter writes the live
 * constants when the title enabled it (SET_TRANSFORM_PROGRAM_CXT_WRITE_EN),
 * so a vertex sees what the vertices before it wrote. A shader runs vertices
 * side by side, so it writes a private copy and a vertex sees only its own
 * writes.
 *
 * The pixel pipeline is nv2a_combiner.c (eval_generic) and the executor's
 * stage fetch (rc_stage_fetch): stage modes none (0,0,0,1), 2D/3D projective
 * (s/q, t/q; q = 0 reads as 1), cube map (the face the direction points
 * at; without a cube texture s, t), pass-through (the clamped coordinate),
 * clip plane (drops the pixel by the signs of the coordinate, else zero);
 * a stage with no texture reads (1,1,1,1) as a failed fetch does. The
 * dot-product and dependent stages are its rc_dot_stage, the bump stages its
 * BUMPENVMAP. BRDF and depth replacement read zero here too.
 */
#include "gpu_hlsl.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- decode ------------------------------------------------------------- */

static uint32_t fld(const uint32_t *w, int dw, int lo, int n)
{
    return (w[dw] >> lo) & ((1u << n) - 1u);
}

static void dec_src(const uint32_t *ins, int which, GpuVpSrc *d)
{
    uint32_t swz, reg, mux;

    if (which == 0) {
        d->neg = (uint8_t)fld(ins, 1, 8, 1);  swz = fld(ins, 1, 0, 8);
        mux = fld(ins, 2, 26, 2);              reg = fld(ins, 2, 28, 4);
    } else if (which == 1) {
        d->neg = (uint8_t)fld(ins, 2, 25, 1); swz = fld(ins, 2, 17, 8);
        mux = fld(ins, 2, 11, 2);              reg = fld(ins, 2, 13, 4);
    } else {
        d->neg = (uint8_t)fld(ins, 2, 10, 1); swz = fld(ins, 2, 2, 8);
        mux = fld(ins, 3, 28, 2);
        reg = (fld(ins, 2, 0, 2) << 2) | fld(ins, 3, 30, 2);
    }
    d->sw[0] = (uint8_t)((swz >> 6) & 3);
    d->sw[1] = (uint8_t)((swz >> 4) & 3);
    d->sw[2] = (uint8_t)((swz >> 2) & 3);
    d->sw[3] = (uint8_t)(swz & 3);
    d->c = (uint8_t)fld(ins, 1, 13, 8);
    d->rel = (uint8_t)fld(ins, 3, 1, 1);
    d->idx = 0;
    if (mux == 1) {
        d->mux = GPU_VP_TEMP;
        d->idx = (uint8_t)(reg <= 12 ? reg : 0);
    } else if (mux == 2) {
        d->mux = GPU_VP_INPUT;
        d->idx = (uint8_t)fld(ins, 1, 9, 4);
    } else {
        d->mux = GPU_VP_CONST;
    }
}

uint32_t gpu_vp_decode(const uint32_t (*prog)[4], uint32_t len, GpuVpIns *out)
{
    uint32_t s;

    if (len > GPU_VP_SLOTS)
        len = GPU_VP_SLOTS;
    for (s = 0; s < len; s++) {
        const uint32_t *w = prog[s];
        GpuVpIns *d = &out[s];
        uint32_t tdst = fld(w, 3, 20, 4), it, omask, oaddr;
        int k;

        memset(d, 0, sizeof *d);
        d->mac = (uint8_t)fld(w, 1, 21, 4);
        d->ilu = (uint8_t)fld(w, 1, 25, 3);
        it = d->mac ? 1u : tdst;
        d->mac_dst = (uint8_t)(tdst <= 12 ? tdst : GPU_VP_NO_DST);
        d->ilu_dst = (uint8_t)(it <= 12 ? it : GPU_VP_NO_DST);
        d->mac_mask = (uint8_t)((d->mac && d->mac != 13) ? fld(w, 3, 24, 4) : 0);
        d->ilu_mask = (uint8_t)(d->ilu ? fld(w, 3, 16, 4) : 0);
        omask = fld(w, 3, 12, 4);
        oaddr = fld(w, 3, 3, 8);
        d->out_mask = (uint8_t)omask;
        d->out_addr = (uint8_t)oaddr;
        d->out_from_ilu = (uint8_t)fld(w, 3, 2, 1);
        if (!omask)
            d->out_kind = GPU_VP_OUT_NONE;
        else if (!fld(w, 3, 11, 1))
            d->out_kind = oaddr < 192 ? GPU_VP_OUT_CONST : GPU_VP_OUT_NONE;
        else if (oaddr == 0)
            d->out_kind = GPU_VP_OUT_OPOS;
        else
            d->out_kind = oaddr < 13 ? GPU_VP_OUT_REG : GPU_VP_OUT_NONE;
        if (d->mac)
            d->reads |= 1;
        if (d->mac == 2 || (d->mac >= 4 && d->mac <= 12))
            d->reads |= 2;
        if (d->mac == 3 || d->mac == 4 || d->ilu)
            d->reads |= 4;
        for (k = 0; k < 3; k++)
            dec_src(w, k, &d->src[k]);
        if (fld(w, 3, 0, 1))
            return s + 1;
    }
    return 0;
}

int gpu_vp_writes_constants(const GpuVpIns *ins, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        if (ins[i].out_kind == GPU_VP_OUT_CONST)
            return 1;
    return 0;
}

/* ---- the same rules in C ------------------------------------------------- */

static void ev_read(const GpuVpSrc *s, const float in[16][4], float c[192][4],
                    float r[13][4], int a0, float out[4])
{
    const float *p;
    int k;

    if (s->mux == GPU_VP_TEMP)
        p = r[s->idx];
    else if (s->mux == GPU_VP_INPUT)
        p = in[s->idx];
    else {
        int ci = (int)s->c + (s->rel ? a0 : 0);
        if (ci < 0 || ci >= 192)
            ci = 0;
        p = c[ci];
    }
    for (k = 0; k < 4; k++)
        out[k] = s->neg ? -p[s->sw[k]] : p[s->sw[k]];
}

static void ev_write(float *d, const float s[4], uint32_t mask)
{
    if (mask & 8) d[0] = s[0];
    if (mask & 4) d[1] = s[1];
    if (mask & 2) d[2] = s[2];
    if (mask & 1) d[3] = s[3];
}

static void splat(float r[4], float f) { r[0] = r[1] = r[2] = r[3] = f; }

static float rcc(float x)
{
    float f = 1.0f / x, a = fabsf(f);
    if (a < 5.42101e-20f) a = 5.42101e-20f;
    if (a > 1.884467e19f) a = 1.884467e19f;
    return f < 0.0f ? -a : a;
}

static float pow_c(float b, float e)
{
    return powf(b, e);
}

void gpu_vp_eval(const GpuVpIns *ins, uint32_t n, const float in[16][4],
                 const float c0[192][4], float opos[4], float o[13][4])
{
    static float c[192][4];
    float r[13][4];
    int a0 = 0;
    uint32_t i;
    int k;

    memcpy(c, c0, sizeof c);
    memset(r, 0, sizeof r);
    r[12][3] = 1.0f;
    memset(o, 0, 13 * sizeof o[0]);
    o[3][3] = o[4][3] = 1.0f;
    o[9][3] = o[10][3] = o[11][3] = o[12][3] = 1.0f;

    for (i = 0; i < n; i++) {
        const GpuVpIns *d = &ins[i];
        float A[4] = {0, 0, 0, 0}, B[4] = {0, 0, 0, 0}, C[4] = {0, 0, 0, 0};
        float m[4] = {0, 0, 0, 0}, l[4] = {0, 0, 0, 0};

        if (d->reads & 1) ev_read(&d->src[0], in, c, r, a0, A);
        if (d->reads & 2) ev_read(&d->src[1], in, c, r, a0, B);
        if (d->reads & 4) ev_read(&d->src[2], in, c, r, a0, C);
        switch (d->mac) {
        case 0: break;
        case 2: for (k = 0; k < 4; k++) m[k] = A[k] * B[k]; break;
        case 3: for (k = 0; k < 4; k++) m[k] = A[k] + C[k]; break;
        case 4: for (k = 0; k < 4; k++) m[k] = A[k] * B[k] + C[k]; break;
        case 5: splat(m, A[0] * B[0] + A[1] * B[1] + A[2] * B[2]); break;
        case 6: splat(m, A[0] * B[0] + A[1] * B[1] + A[2] * B[2] + B[3]); break;
        case 7: splat(m, A[0] * B[0] + A[1] * B[1] + A[2] * B[2] + A[3] * B[3]); break;
        case 8: m[0] = 1.0f; m[1] = A[1] * B[1]; m[2] = A[2]; m[3] = B[3]; break;
        case 9: for (k = 0; k < 4; k++) m[k] = A[k] < B[k] ? A[k] : B[k]; break;
        case 10: for (k = 0; k < 4; k++) m[k] = A[k] >= B[k] ? A[k] : B[k]; break;
        case 11: for (k = 0; k < 4; k++) m[k] = A[k] < B[k] ? 1.0f : 0.0f; break;
        case 12: for (k = 0; k < 4; k++) m[k] = A[k] >= B[k] ? 1.0f : 0.0f; break;
        case 13: memcpy(m, A, sizeof m); a0 = (int)floorf(A[0] + 0.001f); break;
        default: memcpy(m, A, sizeof m); break;            /* mov, 14, 15 */
        }
        switch (d->ilu) {
        case 0: break;
        case 2: splat(l, C[0] == 0.0f ? INFINITY : 1.0f / C[0]); break;
        case 3: splat(l, rcc(C[0])); break;
        case 4: splat(l, 1.0f / sqrtf(fabsf(C[0]))); break;
        case 5: { float f = floorf(C[0]);
                  l[0] = exp2f(f); l[1] = C[0] - f; l[2] = exp2f(C[0]); l[3] = 1.0f; break; }
        case 6: { float ax = fabsf(C[0]);
                  if (ax == 0.0f) { l[0] = l[2] = -INFINITY; l[1] = 1.0f; }
                  else { float e = floorf(log2f(ax));
                         l[0] = e; l[1] = ax / exp2f(e); l[2] = log2f(ax); }
                  l[3] = 1.0f; break; }
        case 7: { float nl = C[0] > 0.0f ? C[0] : 0.0f, nh = C[1] > 0.0f ? C[1] : 0.0f;
                  float p = C[3] < -127.9961f ? -127.9961f : (C[3] > 127.9961f ? 127.9961f : C[3]);
                  l[0] = 1.0f; l[1] = nl; l[2] = C[0] > 0.0f ? pow_c(nh, p) : 0.0f; l[3] = 1.0f;
                  break; }
        default: memcpy(l, C, sizeof l); break;            /* mov */
        }
        if (d->mac_mask && d->mac_dst != GPU_VP_NO_DST)
            ev_write(r[d->mac_dst], m, d->mac_mask);
        if (d->ilu_mask && d->ilu_dst != GPU_VP_NO_DST)
            ev_write(r[d->ilu_dst], l, d->ilu_mask);
        if (d->out_kind != GPU_VP_OUT_NONE) {
            const float *src = d->out_from_ilu ? l : m;
            if (d->out_kind == GPU_VP_OUT_CONST)
                ev_write(c[d->out_addr], src, d->out_mask);
            else if (d->out_kind == GPU_VP_OUT_OPOS)
                ev_write(r[12], src, d->out_mask);
            else
                ev_write(o[d->out_addr], src, d->out_mask);
        }
    }
    memcpy(opos, r[12], 4 * sizeof(float));
}

/* ---- HLSL text ------------------------------------------------------------ */

typedef struct { char *p; size_t n, cap; int bad; } Buf;

static void put(Buf *b, const char *fmt, ...)
{
    va_list ap;
    int n;

    if (b->bad)
        return;
    for (;;) {
        va_start(ap, fmt);
        n = b->cap > b->n ? vsnprintf(b->p + b->n, b->cap - b->n, fmt, ap) : -1;
        va_end(ap);
        if (n >= 0 && (size_t)n < b->cap - b->n) {
            b->n += (size_t)n;
            return;
        }
        {
            size_t cap = b->cap ? b->cap * 2 : 16384;
            char *p = (char *)realloc(b->p, cap);
            if (!p) {
                b->bad = 1;
                return;
            }
            b->p = p;
            b->cap = cap;
        }
    }
}

static const char k_comp[4] = { 'x', 'y', 'z', 'w' };

static const char *mask_str(uint32_t m, char out[6])
{
    int i, n = 0;
    out[n++] = '.';
    for (i = 0; i < 4; i++)
        if (m & (8u >> i))
            out[n++] = k_comp[i];
    out[n] = 0;
    return out;
}

static void src_str(char *out, size_t cap, const GpuVpSrc *s, const char *cb)
{
    char base[96];

    if (s->mux == GPU_VP_TEMP)
        snprintf(base, sizeof base, "r[%u]", s->idx);
    else if (s->mux == GPU_VP_INPUT)
        snprintf(base, sizeof base, "v%u", s->idx);
    else if (s->rel)
        snprintf(base, sizeof base, "%s[((uint)(%u + ar) < 192u) ? %u + ar : 0]",
                 cb, s->c, s->c);
    else
        snprintf(base, sizeof base, "%s[%u]", cb, s->c < 192 ? s->c : 0);
    snprintf(out, cap, "%s%s.%c%c%c%c", s->neg ? "-" : "", base,
             k_comp[s->sw[0]], k_comp[s->sw[1]], k_comp[s->sw[2]], k_comp[s->sw[3]]);
}

/* The shared text: constant buffers, interpolants, the fog unit, the
 * clip-space position from a surface position, and the pixel pipeline. */
static const char k_pipeline[] =
"cbuffer Draw : register(b0) {\n"
"  float4 scr;    /* surface width, height (real pixels), 1/16777215; polygon offset's scale */\n"
"  float4 zclip;  /* SET_CLIP_MIN, SET_CLIP_MAX, near w, on; 2 more: a w-buffer */\n"
"  float4 aa;     /* anti-aliasing scale x, y; specular on; fog on */\n"
"  float4 fogp;   /* fog mode, p0, p1; polygon offset's bias */\n"
"  float4 ts01;   /* texture scale: stage 0 s t, stage 1 s t */\n"
"  float4 ts23;\n"
"  uint4  cull;   /* 0 none, 1 drop front, 2 drop back, 3 all; front is CCW */\n"
"  uint4  atest;  /* on, function, reference */\n"
"  float4 area;   /* what is drawn: left, top, right, bottom */\n"
"};\n"
"cbuffer Comb : register(b1) {\n"
"  uint4  cw[8];  /* colour ICW, colour OCW, alpha ICW, alpha OCW */\n"
"  float4 k0[9];\n"
"  float4 k1[9];\n"
"  uint4  misc;   /* control, final0, final1, stage program */\n"
"  float4 fogc;\n"
"  uint4  texon;  /* per stage: 1 texture, 2 alpha reads 1, 4 cube map, 16.. clip plane */\n"
"  float4 fill;\n"
"  float4 uvx[4]; /* per stage: scale s t, offset s t (a part of a render target) */\n"
"  float4 qz;     /* vs_quad's window z (0..1); y z w: the eye vector */\n"
"  uint4  zt[4];  /* per stage reading depths: width, height, GPU_DEPTH_*, border */\n"
"  float4 bump[4];   /* per stage: bump environment matrix m00 m01 m10 m11 */\n"
"  float4 bumpl[4];  /* per stage: luminance scale, offset */\n"
"  uint4  opt;    /* window clip, logic op, depth-replacing stage */\n"
"  float4 zlim;   /* the replaced depth's least and largest */\n"
"  uint4  cut[4]; /* per stage: GPU_CUT_*, colour key, texture width, height */\n"
"  int4   wclip[8];\n"
"};\n"
"struct VOut {\n"
"  float4 pos : SV_Position;\n"
"  float4 d0 : COLOR0;\n"
"  float4 d1 : COLOR1;\n"
"  float4 t0 : TEXCOORD0;\n"
"  float4 t1 : TEXCOORD1;\n"
"  float4 t2 : TEXCOORD2;\n"
"  float4 t3 : TEXCOORD3;\n"
"  float4 fog : TEXCOORD4;\n"
"  float4 sp : TEXCOORD5;\n"
"  nointerpolation float4 wr : TEXCOORD6;\n"
"  float4 clip : SV_ClipDistance0;\n"
"};\n"
/* The executor's fog_factor(): fog off reads 1; an infinite distance is no
 * fog in LINEAR and EXP and full fog in the others. */
"float fog_factor(float d) {\n"
"  uint mode = (uint)fogp.x;\n"
"  float f;\n"
"  if (aa.w == 0) return 1;\n"
"  if (isinf(d)) return (mode == 0x801 || mode == 0x802 || mode == 0x803) ? 0 : 1;\n"
"  if (mode == 0x800 || mode == 0x802) f = fogp.y + exp2(d * fogp.z * 16.0) - 1.5;\n"
"  else if (mode == 0x801 || mode == 0x803) f = fogp.y + exp2(-d * d * fogp.z * fogp.z * 32.0) - 1.5;\n"
"  else f = fogp.y + d * fogp.z - 1.0;\n"
"  if (mode == 0x802 || mode == 0x803 || mode == 0x804) f = abs(f);\n"
"  if (f != f) f = 1;\n"
"  return saturate(f);\n"
"}\n"
/* A surface position (real pixels, window z) and w to clip space. Every
 * term is the clip-space value times something linear in it, so D3D's
 * clipper and interpolation see the title's own projection: the near plane
 * cuts at w = near, and SET_CLIP_MIN/MAX clip window z when set. Polygon offset
 * moves the depth alone, after that clip; its slope part is the rasteriser's.
 *
 * With a w-buffer (zclip.w 2, or 3 with SET_CLIP_MIN/MAX) the depth is w, which
 * is not linear over the screen as D3D wants a vertex's depth to be: it goes to
 * ps_comb_w in sp.z, and the clip is by w. What the whole triangle shares, wr,
 * comes from gs_cull. */
"VOut vout(float sx, float sy, float z, float w, float4 d0, float4 d1, float fog,\n"
"          float4 t0, float4 t1, float4 t2, float4 t3) {\n"
"  VOut o;\n"
"  o.pos = float4((sx / scr.x * 2 - 1) * w, (1 - sy / scr.y * 2) * w, (z + fogp.w) * scr.z * w, w);\n"
"  o.clip = float4(zclip.w != 0 ? (z - zclip.x) * w : 1,\n"
"                  zclip.w != 0 ? (zclip.y - z) * w : 1, w - zclip.z, 1);\n"
"  if (zclip.w >= 2) {\n"
"    o.pos.z = 0;\n"
"    o.clip.xy = zclip.w == 3 ? float2(w - zclip.x, zclip.y - w) : float2(1, 1);\n"
"  }\n"
"  o.sp = float4(sx, sy, w, 0);\n"
"  o.wr = 0;\n"
"  o.d0 = d0; o.d1 = d1;\n"
"  o.fog = float4(fog, 0, 0, 0);\n"
"  o.t0 = t0; o.t1 = t1; o.t2 = t2; o.t3 = t3;\n"
"  return o;\n"
"}\n"
"#ifndef GPU_VP\n"
/* Batches the executor transformed (fixed function, pre-transformed, or a
 * vertex program run on the CPU): surface pixels, window z and 1/w. A 1/w of
 * 0 (a pre-transformed quad that gives none) draws at w = 1. A w-buffer rounds
 * down to whole steps: a whole w must not come back from 1/w a little smaller.
 * A back end without gs_cull gives what it would work out (wr) after the fog. */
"struct SIn {\n"
"  float4 pos : POSITION;\n"
"  float4 d0 : COLOR0;\n"
"  float4 d1 : COLOR1;\n"
"  float4 t0 : TEXCOORD0;\n"
"  float4 t1 : TEXCOORD1;\n"
"  float4 t2 : TEXCOORD2;\n"
"  float4 t3 : TEXCOORD3;\n"
"  float4 fog : TEXCOORD4;\n"
"};\n"
"VOut vs_screen(SIn i) {\n"
"  float rhw = i.pos.w;\n"
"  float w = (rhw != 0 && !isinf(rhw) && rhw == rhw) ? 1.0 / rhw : 1.0;\n"
"  if (zclip.w >= 2 && abs(w - round(w)) < w * 2e-7) w = round(w);\n"
"  VOut o = vout(i.pos.x, i.pos.y, i.pos.z, w, i.d0, i.d1, i.fog.x, i.t0, i.t1, i.t2, i.t3);\n"
"  o.wr = float4(i.fog.yzw, 0);\n"
"  return o;\n"
"}\n"
/* nv2a_wbuffer_slope(), which says where its rule is from: one slope of w for
 * the triangle, at the 2x2 block where its topmost corner is. A corner behind
 * the eye (w below 0) still gives the right plane; the triangle then goes on to
 * where 1/w has no end, and the block is the topmost of the others. */
"float w_slope(VOut v[3], float area2) {\n"
"  float3 w = float3(v[0].sp.z, v[1].sp.z, v[2].sp.z), iw = 1 / w;\n"
"  float2 a = v[1].sp.xy - v[0].sp.xy, b = v[2].sp.xy - v[0].sp.xy;\n"
"  float2 d = iw.yz - iw.x, top = float2(1e30, 1e30);\n"
"  float2 g = float2(d.x * b.y - d.y * a.y, d.y * a.x - d.x * b.x) / area2;\n"
"  float lo = 1e30, hi = 0;\n"
"  [unroll] for (int k = 0; k < 3; k++) {\n"
"    float2 c = v[k].sp.xy;\n"
"    if (w[k] > 0) {\n"
"      lo = min(lo, iw[k]);\n"
"      if (c.y < top.y || (c.y == top.y && c.x < top.x)) top = c;\n"
"    }\n"
"    hi = max(hi, w[k] > 0 ? iw[k] : 1e6);\n"
"  }\n"
"  if (lo > hi) return 0;\n"
"  top = 2 * floor(clamp(floor(top), area.xy, area.zw - 1) / 2) + 1;\n"
"  float at = clamp(iw.x + dot(g, top - v[0].sp.xy), lo, hi);\n"
"  return max(abs(g.x), abs(g.y)) / (at * at);\n"
"}\n"
/* Culling from the projected positions, as the NV2A decides it (the
 * surface's y points down: a positive area is clockwise). */
"[maxvertexcount(3)]\n"
"void gs_cull(triangle VOut v[3], inout TriangleStream<VOut> s) {\n"
"  float area2 = (v[1].sp.x - v[0].sp.x) * (v[2].sp.y - v[0].sp.y)\n"
"              - (v[2].sp.x - v[0].sp.x) * (v[1].sp.y - v[0].sp.y);\n"
"  bool front = (cull.y != 0) ? (area2 < 0) : (area2 > 0);\n"
"  if (cull.x == 3 || area2 == 0 || area2 != area2) return;\n"
"  if ((cull.x == 1 && front) || (cull.x == 2 && !front)) return;\n"
"  if (zclip.w >= 2) {\n"
"    float3 w = float3(v[0].sp.z, v[1].sp.z, v[2].sp.z);\n"
"    float off = scr.w != 0 ? scr.w * w_slope(v, area2) : 0;\n"
"    v[0].wr = v[1].wr = v[2].wr = float4(min(w.x, min(w.y, w.z)), max(w.x, max(w.y, w.z)), off + fogp.w, 0);\n"
"  }\n"
"  s.Append(v[0]); s.Append(v[1]); s.Append(v[2]);\n"
"  s.RestartStrip();\n"
"}\n"
"Texture2D tx0 : register(t0);\n"
"Texture2D tx1 : register(t1);\n"
"Texture2D tx2 : register(t2);\n"
"Texture2D tx3 : register(t3);\n"
"TextureCube cx0 : register(t4);\n"
"TextureCube cx1 : register(t5);\n"
"TextureCube cx2 : register(t6);\n"
"TextureCube cx3 : register(t7);\n"
"#ifdef GPU_OPT_IN\n"
"Texture3D vx0 : register(t8);\n"
"Texture3D vx1 : register(t9);\n"
"Texture3D vx2 : register(t10);\n"
"Texture3D vx3 : register(t11);\n"
"Texture2D tdst : register(t12);  /* with a logic op: the target before the draw */\n"
"#endif\n"
"SamplerState sm0 : register(s0);\n"
"SamplerState sm1 : register(s1);\n"
"SamplerState sm2 : register(s2);\n"
"SamplerState sm3 : register(s3);\n"
"static float4 R[16];\n"
/* PS_INPUTMAPPING (nv2a_combiner.c map_in). */
"float3 imap(float3 x, uint m) {\n"
"  float3 p = max(x, 0);\n"
"  switch (m) {\n"
"  case 0: return p;\n"
"  case 1: return 1 - saturate(x);\n"
"  case 2: return 2 * p - 1;\n"
"  case 3: return -2 * p + 1;\n"
"  case 4: return p - 0.5;\n"
"  case 5: return -p + 0.5;\n"
"  case 6: return x;\n"
"  default: return -x;\n"
"  }\n"
"}\n"
"float3 rgb_in(uint b) { float4 v = R[b & 15]; return imap((b & 16) ? v.aaa : v.rgb, (b >> 5) & 7); }\n"
"float alpha_in(uint b) { float4 v = R[b & 15]; return imap(((b & 16) ? v.a : v.b).xxx, (b >> 5) & 7).x; }\n"
/* PS_COMBINEROUTPUT scale and bias (map_out). */
"float3 omap(float3 x, uint m) {\n"
"  if (m == 0x08) return x - 0.5;\n"
"  if (m == 0x10) return x * 2;\n"
"  if (m == 0x18) return (x - 0.5) * 2;\n"
"  if (m == 0x20) return x * 4;\n"
"  if (m == 0x30) return x * 0.5;\n"
"  return x;\n"
"}\n"
/* The executor's rc_stage_fetch. A stage reading part of a render target
 * maps its coordinates into the target (uvx); a format with no alpha over a
 * target reads alpha 1; a cube map samples the face the direction points at, and
 * +X's first texel where there is no direction, as on the CPU rasteriser
 * (in any other mode, face 0 is bound as a 2D texture). */
"float4 stage(Texture2D t, TextureCube cu, SamplerState s, float4 tc, uint mode, uint on, float4 x) {\n"
"  float4 c;\n"
"  if (mode == 0) return float4(0, 0, 0, 1);\n"
"  if (mode == 4) return saturate(tc);\n"
"  if (mode == 5) {\n"
"    bool4 ge = (on.xxxx & uint4(16, 32, 64, 128)) != 0;\n"
"    if (any(ge ? tc >= 0 : tc < 0)) discard;\n"
"    return 0;\n"
"  }\n"
"  if (mode != 1 && mode != 2 && mode != 3) return float4(0, 0, 0, 0);\n"
"  if ((on & 1) == 0) return float4(1, 1, 1, 1);\n"
"  if (mode == 3 && (on & 4) != 0) {\n"
"    c = cu.Sample(s, any(tc.xyz) ? tc.xyz : float3(1, 0.9999, 0.9999));\n"
"  } else {\n"
"    float q = (mode != 3 && tc.w != 0) ? tc.w : 1;\n"
"    c = t.Sample(s, tc.xy / q * x.xy + x.zw);\n"
"  }\n"
"  if ((on & 2) != 0) c.a = 1;\n"
"  return c;\n"
"}\n"
"#ifdef GPU_OPT_IN\n"
/* A stage reading a volume texture at a point of it. */
"float4 vstage(Texture3D t, SamplerState s, float3 p, uint on) {\n"
"  float4 c = t.Sample(s, p);\n"
"  if ((on & 2) != 0) c.a = 1;\n"
"  return c;\n"
"}\n"
"#endif\n"
/* The executor's rc_dot_stage: a stage whose coordinates come from the colour
 * of an earlier one (R[8] is stage 0's), by the bits GPU_STAGE_* of texon. TC
 * holds the stages' own coordinates; `rows` has a bit for each stage whose dot
 * product, in DP, is known. */
"static float4 TC[4];\n"
"static float DP[4];\n"
"static uint rows;\n"
"float dmap(float c, uint m) {\n"
"  float b = floor(c * 255.0 + 0.5);\n"
"  if (m == 0) return c;\n"
"  if (m == 1) return (c * 255.0 - 128.0) / 127.0;\n"
"  if (b >= 128) b -= 256;\n"
"  return m == 2 ? (2 * b + 1) / 255.0 : b / 127.0;\n"
"}\n"
"float3 dvec(float4 c, uint m) {\n"
"  if (m < 4) return float3(dmap(c.r, m), dmap(c.g, m), dmap(c.b, m));\n"
"  float2 v = floor((c.ag * 256 + c.rb) * 255.0 + 0.5);\n"
"  if (m == 4) return float3(v / 65535.0, 1);\n"
"  v = (v >= 32768 ? v - 65536 : v) / 32767.0;\n"
"  return float3(v, sqrt(max(0, 1 - dot(v, v))));\n"
"}\n"
"bool drow(uint st, uint have) {\n"
"  uint from = (texon[st] >> 12) & 15, m = (texon[st] >> 16) & 7;\n"
"  if (from >= have || m == 5 || m == 6) return false;\n"
"  DP[st] = dot(TC[st].xyz, dvec(R[8 + from], m));\n"
"  rows |= 1u << st;\n"
"  return true;\n"
"}\n"
/* The executor's BUMPENVMAP stages: an earlier stage's blue and green bytes,
 * signed, through the stage's matrix move its coordinates; mode 7 scales what is
 * read there by that stage's red. */
"float4 bstage(uint st, Texture2D t, TextureCube cu, SamplerState s, uint m, uint on) {\n"
"  uint from = (on >> 12) & 15;\n"
"  if (from >= st) return float4(0, 0, 0, 1);\n"
"  float4 c = R[8 + from], tc = TC[st], o;\n"
"  float2 d = float2(dmap(c.b, 3), dmap(c.g, 3)), by;\n"
"  by = float2(dot(bump[st].xz, d), dot(bump[st].yw, d));\n"
"  if ((on & 0x201) == 0x201) {\n"
"    float w, h;\n"
"    t.GetDimensions(w, h);\n"
"    by /= float2(w, h) * uvx[st].xy;\n"
"  }\n"
"  o = stage(t, cu, s, float4(tc.xy / (tc.w != 0 ? tc.w : 1) + by, 0, 1), 1, on, uvx[st]);\n"
"  return m == 7 ? o * (bumpl[st].x * c.r + bumpl[st].y) : o;\n"
"}\n"
"float4 dstage(uint st, Texture2D t, TextureCube cu, SamplerState s) {\n"
"  uint prog = misc.w, on = texon[st], m = (prog >> (5 * st)) & 31;\n"
"  uint before = (prog >> (5 * st - 5)) & 31, first = (prog >> 5) & 31, last = (prog >> 15) & 31;\n"
"  uint how = 0;  /* 1: a point of the texture, 3: a direction in a cube map */\n"
"  if (m == 6 || m == 7) return bstage(st, t, cu, s, m, on);\n"
"  float3 p = 0;\n"
"  if (m == 15 || m == 16) {\n"
"    uint from = (on >> 12) & 15;\n"
"    if (from >= st) return 0;\n"
"    p.xy = m == 15 ? R[8 + from].ar : R[8 + from].gb;\n"
"    how = 1;\n"
"  } else if (drow(st, st) && ((rows >> (st - 1)) & 1) != 0) {\n"
"    if (m == 9) {\n"
"      p.xy = float2(DP[st - 1], DP[st]);\n"
"      how = before == 17 ? 1 : 0;\n"
"    } else if (m == 11) {\n"
"      if (st == 2 && before == 17 && (last == 12 || last == 18) && drow(3, 2)) how = 3;\n"
"      p = float3(DP[1], DP[2], DP[3]);\n"
"    } else if (st == 3 && first == 17 && (rows & 2) != 0) {\n"
"      p = float3(DP[1], DP[2], DP[3]);\n"
"      if (m == 13) how = before == 17 ? 1 : 0;\n"
"      if (m == 14) how = before == 17 ? 3 : 0;\n"
"      if ((m == 12 || m == 18) && (before == 17 || before == 11)) {\n"
"        float3 e = m == 12 ? float3(TC[1].w, TC[2].w, TC[3].w) : qz.yzw;\n"
"        float nn = dot(p, p);\n"
"        p = nn != 0 ? 2 * dot(p, e) / nn * p - e : 0;\n"
"        how = 3;\n"
"      }\n"
"    }\n"
"  }\n"
"  if (how == 0) return 0;\n"
"#ifdef GPU_OPT_IN\n"
"  if (m == 13 && (on & 8) != 0) return vstage(vx3, s, p, on);\n"
"#endif\n"
"  if (how == 3 && (on & 4) == 0) how = 1;\n"
"  if (how == 1 && (on & 0x201) == 0x201) {\n"
"    float w, h;\n"
"    t.GetDimensions(w, h);\n"
"    p.xy /= float2(w, h) * uvx[st].xy;\n"
"  }\n"
"  return stage(t, cu, s, float4(p, 1), how, on, uvx[st]);\n"
"}\n"
/* A stage whose texture is a depth buffer or a depth texture (the executor's
 * rc_shadow and zbuf_word): 0 or 1 by how r/q compares with the depth of the
 * texel, or of the four around the point weighted as a bilinear tap; or, for a
 * title that copies its depth buffer as a colour texture, the D24S8 word with no
 * stencil. A depth buffer keeps window z / (2^24 - 1); a depth texture from
 * guest memory, or one the title drew as a colour surface, is the word itself.
 * Texels are read by number: a compare has to see the depths, not a blend. */
"int zwrap(int c, int n, uint mode) {\n"
"  int m;\n"
"  n = max(n, 1);\n"
"  if (mode == 1) return ((c % n) + n) % n;\n"
"  m = ((c % (2 * n)) + 2 * n) % (2 * n);\n"
"  if (mode == 2) return m < n ? m : 2 * n - 1 - m;\n"
"  return clamp(c, 0, n - 1);\n"
"}\n"
"float ztexel(Texture2D t, int2 p, uint4 z, float4 x) {\n"
"  uint mu = (z.z >> 12) & 15, mv = (z.z >> 16) & 15, w, h;\n"
"  int2 n = (int2)z.xy;\n"
"  float4 c;\n"
"  if ((z.z & 0x200) != 0 && ((mu == 4 && (p.x < 0 || p.x >= n.x))\n"
"                          || (mv == 4 && (p.y < 0 || p.y >= n.y)))) return (float)z.w;\n"
"  t.GetDimensions(w, h);\n"
"  p = int2(zwrap(p.x, n.x, mu), zwrap(p.y, n.y, mv)) + (int2)round(x.zw * float2(w, h));\n"
"  c = t.Load(int3(p, 0));\n"
"  if ((z.z & 0x40) == 0) return round(c.r * 16777215.0);\n"
"  c = round(c * 255.0);\n"
"  return (z.z & 0x100) != 0 ? c.g * 256.0 + c.b : c.a * 65536.0 + c.r * 256.0 + c.g;\n"
"}\n"
"float zpass(float r, float d, uint f) {\n"
"  switch (f) {\n"
"  case 0: return 0;\n"
"  case 1: return r >  d;\n"
"  case 2: return r == d;\n"
"  case 3: return r >= d;\n"
"  case 4: return r <  d;\n"
"  case 5: return r != d;\n"
"  case 6: return r <= d;\n"
"  default: return 1;\n"
"  }\n"
"}\n"
"float4 zstage(Texture2D t, float4 tc, uint on, uint4 z, float4 x) {\n"
"  float q = tc.w != 0 ? tc.w : 1, r;\n"
"  float2 uv = tc.xy / q * (float2)z.xy, w;\n"
"  uint f = z.z & 7;\n"
"  int2 p = (int2)floor(uv);\n"
"  if ((z.z & 0x20) != 0) {\n"
"    uint d = (uint)ztexel(t, p, z, x);\n"
"    return float4((d >> 8) & 255, d & 255, 0, (on & 2) != 0 ? 255 : d >> 16) / 255.0;\n"
"  }\n"
"  r = round(clamp(tc.z / q, 0, (z.z & 0x100) != 0 ? 65535.0 : 16777215.0));\n"
"  if ((z.z & 0x80) != 0) return zpass(r, ztexel(t, p, z, x), f).xxxx;\n"
"  p = (int2)floor(uv - 0.5);\n"
"  w = uv - 0.5 - (float2)p;\n"
"  return lerp(lerp(zpass(r, ztexel(t, p, z, x), f),\n"
"                   zpass(r, ztexel(t, p + int2(1, 0), z, x), f), w.x),\n"
"              lerp(zpass(r, ztexel(t, p + int2(0, 1), z, x), f),\n"
"                   zpass(r, ztexel(t, p + int2(1, 1), z, x), f), w.x), w.y).xxxx;\n"
"}\n"
"#ifdef GPU_OPT_IN\n"
/* The executor's texel_cut(): alpha kill where a stage read an alpha of 0, and
 * the colour key, which is held against the nearest texel of level 0 (read by
 * number: a sampler would blend). Only a stage in mode 1 or 2 has a key. */
"float4 texcut(uint4 k, Texture2D t, float4 tc, float4 x, uint m, float4 o) {\n"
"  if ((k.x & 4) != 0 && o.a == 0) discard;\n"
"  if ((k.x & 3) == 0 || m > 2) return o;\n"
"  uint w, h;\n"
"  int2 p = (int2)floor(tc.xy / (tc.w != 0 ? tc.w : 1) * (float2)k.zw), n = (int2)k.zw;\n"
"  p = int2(zwrap(p.x, n.x, (k.x >> 4) & 15), zwrap(p.y, n.y, (k.x >> 8) & 15));\n"
"  t.GetDimensions(w, h);\n"
"  p += (int2)round(x.zw * float2(w, h));\n"
"  uint4 c = (uint4)round(t.Load(int3(p, 0)) * 255.0);\n"
"  uint v = c.a << 24 | c.r << 16 | c.g << 8 | c.b;\n"
"  if (((v ^ k.y) & ((k.x & 0x1000) != 0 ? 0xFFFFFF : 0xFFFFFFFF)) != 0) return o;\n"
"  if ((k.x & 3) == 3) discard;\n"
"  return float4((k.x & 3) == 2 ? float3(0, 0, 0) : o.rgb, 0);\n"
"}\n"
/* The executor's window_clipped(). */
"void window_clip(int2 p) {\n"
"  bool within = false;\n"
"  [unroll] for (int i = 0; i < 8; i++)\n"
"    within = within || (all(p >= wclip[i].xy) && all(p < wclip[i].zw));\n"
"  if (within == (opt.x == 2)) discard;\n"
"}\n"
/* The executor's logic_result() on the colour about to be written. */
"float4 logic_op(float4 c, int2 p) {\n"
"  uint4 s = (uint4)(c * 255.0 + 0.5), d = (uint4)round(tdst.Load(int3(p, 0)) * 255.0), r = 0;\n"
"  if ((opt.y & 8) != 0) r |= s & d;\n"
"  if ((opt.y & 4) != 0) r |= s & ~d;\n"
"  if ((opt.y & 2) != 0) r |= ~s & d;\n"
"  if ((opt.y & 1) != 0) r |= ~s & ~d;\n"
"  return (float4)(r & 255) / 255.0;\n"
"}\n"
"#endif\n"
/* The executor's alpha_test_pass(): 8-bit compare, GL functions. */
"void alpha_test(float a) {\n"
"  if (atest.x == 0) return;\n"
"  int v = (int)(saturate(a) * 255.0 + 0.5), r = (int)(atest.z & 255);\n"
"  bool ok = true;\n"
"  switch (atest.y) {\n"
"  case 0x200: ok = false; break;\n"
"  case 0x201: ok = v <  r; break;\n"
"  case 0x202: ok = v == r; break;\n"
"  case 0x203: ok = v <= r; break;\n"
"  case 0x204: ok = v >  r; break;\n"
"  case 0x205: ok = v != r; break;\n"
"  case 0x206: ok = v >= r; break;\n"
"  default: ok = true; break;\n"
"  }\n"
"  if (!ok) discard;\n"
"}\n"
"float4 ps_comb(VOut i) : SV_Target {\n"
"  uint prog = misc.w, n = min(misc.x & 0xFF, 8), fl = misc.x >> 8, st;\n"
"#ifdef GPU_OPT_IN\n"
"  if (opt.x != 0) window_clip((int2)i.pos.xy);\n"
"#endif\n"
"  float4 tc0 = i.t0, tc1 = i.t1, tc2 = i.t2, tc3 = i.t3;\n"
"  R[0] = 0; R[1] = 0; R[2] = 0;\n"
"  R[3] = float4(fogc.rgb, i.fog.x);\n"
"  R[4] = i.d0; R[5] = i.d1; R[6] = 0; R[7] = 0;\n"
"  if (zt[0].z != 0) R[8] = zstage(tx0, tc0, texon.x, zt[0], uvx[0]);\n"
"#ifdef GPU_OPT_IN\n"
"  else if ((texon.x & 8) != 0) R[8] = vstage(vx0, sm0, tc0.xyz / (tc0.w != 0 ? tc0.w : 1), texon.x);\n"
"#endif\n"
"  else R[8] = stage(tx0, cx0, sm0, tc0,  prog        & 31, texon.x, uvx[0]);\n"
"  if (zt[1].z != 0) R[9] = zstage(tx1, tc1, texon.y, zt[1], uvx[1]);\n"
"#ifdef GPU_OPT_IN\n"
"  else if ((texon.y & 8) != 0) R[9] = vstage(vx1, sm1, tc1.xyz / (tc1.w != 0 ? tc1.w : 1), texon.y);\n"
"#endif\n"
"  else R[9] = stage(tx1, cx1, sm1, tc1, (prog >> 5)  & 31, texon.y, uvx[1]);\n"
"  if (zt[2].z != 0) R[10] = zstage(tx2, tc2, texon.z, zt[2], uvx[2]);\n"
"#ifdef GPU_OPT_IN\n"
"  else if ((texon.z & 8) != 0) R[10] = vstage(vx2, sm2, tc2.xyz / (tc2.w != 0 ? tc2.w : 1), texon.z);\n"
"#endif\n"
"  else R[10] = stage(tx2, cx2, sm2, tc2, (prog >> 10) & 31, texon.z, uvx[2]);\n"
"  if (zt[3].z != 0) R[11] = zstage(tx3, tc3, texon.w, zt[3], uvx[3]);\n"
"#ifdef GPU_OPT_IN\n"
"  else if ((texon.w & 8) != 0) R[11] = vstage(vx3, sm3, tc3.xyz / (tc3.w != 0 ? tc3.w : 1), texon.w);\n"
"#endif\n"
"  else R[11] = stage(tx3, cx3, sm3, tc3, (prog >> 15) & 31, texon.w, uvx[3]);\n"
"#ifdef GPU_OPT_IN\n"
/* A dot-product, dependent or bump stage is cut below, where it is read. */
"  R[8] = texcut(cut[0], tx0, tc0, uvx[0], prog & 31, R[8]);\n"
"  if ((texon.y & 0x100) == 0) R[9] = texcut(cut[1], tx1, tc1, uvx[1], (prog >> 5) & 31, R[9]);\n"
"  if ((texon.z & 0x100) == 0) R[10] = texcut(cut[2], tx2, tc2, uvx[2], (prog >> 10) & 31, R[10]);\n"
"  if ((texon.w & 0x100) == 0) R[11] = texcut(cut[3], tx3, tc3, uvx[3], (prog >> 15) & 31, R[11]);\n"
"#endif\n"
"  R[12] = float4(0, 0, 0, (prog & 31) ? R[8].a : 1);\n"
"  R[13] = 0; R[14] = 0; R[15] = 0;\n"
"  if (((texon.y | texon.z | texon.w) & 0x100) != 0) {\n"
"    TC[0] = tc0; TC[1] = tc1; TC[2] = tc2; TC[3] = tc3;\n"
"    DP[0] = DP[1] = DP[2] = DP[3] = 0;\n"
"    rows = 0;\n"
"    if ((texon.y & 0x100) != 0) R[9] = dstage(1, tx1, cx1, sm1);\n"
"    if ((texon.z & 0x100) != 0) R[10] = dstage(2, tx2, cx2, sm2);\n"
"    if ((texon.w & 0x100) != 0) R[11] = dstage(3, tx3, cx3, sm3);\n"
"#ifdef GPU_OPT_IN\n"
"    if (((cut[1].x & 4) != 0 && R[9].a == 0) || ((cut[2].x & 4) != 0 && R[10].a == 0)\n"
"        || ((cut[3].x & 4) != 0 && R[11].a == 0)) discard;\n"
"#endif\n"
"  }\n"
"  [loop] for (st = 0; st < n; st++) {\n"
"    uint ci = cw[st].x, co = cw[st].y, ai = cw[st].z, ao = cw[st].w;\n"
"    uint cf = co >> 12, af = ao >> 12, d;\n"
"    R[1] = k0[(fl & 0x010) ? st : 0];\n"
"    R[2] = k1[(fl & 0x100) ? st : 0];\n"
"    bool mx = (fl & 1) ? R[12].a >= 0.5 : (((int)(R[12].a * 255.0)) & 1) != 0;\n"
"    float3 A = rgb_in(ci >> 24), B = rgb_in(ci >> 16), C = rgb_in(ci >> 8), D = rgb_in(ci);\n"
"    float aA = alpha_in(ai >> 24), aB = alpha_in(ai >> 16), aC = alpha_in(ai >> 8), aD = alpha_in(ai);\n"
"    float3 pab = (cf & 2) ? dot(A, B).xxx : A * B;\n"
"    float3 pcd = (cf & 1) ? dot(C, D).xxx : C * D;\n"
"    float3 sum = (cf & 4) ? (mx ? pcd : pab) : pab + pcd;\n"
"    float3 ab = clamp(omap(pab, cf & 0x38), -1, 1);\n"
"    float3 cd = clamp(omap(pcd, cf & 0x38), -1, 1);\n"
"    float3 ms = clamp(omap(sum, cf & 0x38), -1, 1);\n"
"    float apab = aA * aB, apcd = aC * aD;\n"
"    float asum = (af & 4) ? (mx ? apcd : apab) : apab + apcd;\n"
"    float aab = clamp(omap(apab.xxx, af & 0x38).x, -1, 1);\n"
"    float acd = clamp(omap(apcd.xxx, af & 0x38).x, -1, 1);\n"
"    float ams = clamp(omap(asum.xxx, af & 0x38).x, -1, 1);\n"
"    d = (co >> 4) & 15; if (d) { R[d].rgb = ab; if (cf & 0x80) R[d].a = ab.b; }\n"
"    d = co & 15;        if (d) { R[d].rgb = cd; if (cf & 0x40) R[d].a = cd.b; }\n"
"    d = (co >> 8) & 15; if (d) R[d].rgb = ms;\n"
"    d = (ao >> 4) & 15; if (d) R[d].a = aab;\n"
"    d = ao & 15;        if (d) R[d].a = acd;\n"
"    d = (ao >> 8) & 15; if (d) R[d].a = ams;\n"
"    R[0] = 0;\n"
"  }\n"
"  float4 c = R[12];\n"
"  if (misc.y != 0 || misc.z != 0) {\n"
"    uint f0 = misc.y, f1 = misc.z, ff = f1 & 0xFF;\n"
"    R[1] = k0[8]; R[2] = k1[8];\n"
"    float3 a = (ff & 0x40) ? 1 - R[5].rgb : R[5].rgb;\n"
"    float3 b = (ff & 0x20) ? 1 - R[12].rgb : R[12].rgb;\n"
"    R[14] = float4((ff & 0x80) ? saturate(a + b) : a + b, 0);\n"
"    float3 E = rgb_in(f1 >> 24), F = rgb_in(f1 >> 16);\n"
"    R[15] = float4(E * F, 0);\n"
"    float3 A = rgb_in(f0 >> 24), B = rgb_in(f0 >> 16), C = rgb_in(f0 >> 8), D = rgb_in(f0);\n"
"    c.rgb = D + C * (1 - A) + B * A;\n"
"    c.a = alpha_in(f1 >> 8);\n"
"  }\n"
"  c = saturate(c);\n"
"  alpha_test(c.a);\n"
"#ifdef GPU_OPT_IN\n"
"  if (opt.y != 0) c = logic_op(c, (int2)i.pos.xy);\n"
"#endif\n"
"  return c;\n"
"}\n"
/* ps_comb where a DOT_ZW stage gives the depth: the dot product of the stage
 * before it over its own, in whole depth steps. */
"float4 ps_comb_z(VOut i, out float depth : SV_Depth) : SV_Target {\n"
"  float4 c = ps_comb(i);\n"
"  uint both = 3u << (opt.z - 1);\n"
"  float z = floor(DP[opt.z - 1] / DP[opt.z]);\n"
"  if ((rows & both) != both || !(z >= max(zlim.x, 0) && z <= zlim.y)) discard;\n"
"  depth = z / 16777215.0;\n"
"  return c;\n"
"}\n"
/* ps_comb with a w-buffer: w over the triangle as any coordinate is, kept
 * within the corners' own so that a surface at one w has one depth; then polygon
 * offset, and down to a whole depth step. */
"float4 ps_comb_w(VOut i, out float depth : SV_Depth) : SV_Target {\n"
"  depth = saturate(floor(clamp(i.sp.z, i.wr.x, i.wr.y) + i.wr.z) * scr.z);\n"
"  return ps_comb(i);\n"
"}\n"
/* A clear the views' own clears cannot do (part of a surface, or some
 * colour channels): a triangle over the viewport, which is the clear's
 * rectangle, at window z qz.x. */
"float4 vs_quad(uint id : SV_VertexID) : SV_Position {\n"
"  float2 p = float2((id << 1) & 2, id & 2);\n"
"  return float4(p * float2(2, -2) + float2(-1, 1), qz.x, 1);\n"
"}\n"
"float4 ps_fill(float4 p : SV_Position) : SV_Target { return fill; }\n"
/* The same quad giving a depth buffer the depths of another one (tx0). */
"float ps_depth(float4 p : SV_Position) : SV_Depth { return tx0.Load(int3((int2)p.xy, 0)).r; }\n"
"#endif\n";

const char *gpu_hlsl_pipeline(void)
{
    return k_pipeline;
}

static void emit_ins(Buf *b, const GpuVpIns *d, const char *cb)
{
    char A[160], B[160], C[160], mk[6], om[6];

    src_str(A, sizeof A, &d->src[0], cb);
    src_str(B, sizeof B, &d->src[1], cb);
    src_str(C, sizeof C, &d->src[2], cb);
    put(b, "  {\n    float4 A = %s, B = %s, C = %s, m = 0, l = 0;\n",
        (d->reads & 1) ? A : "0", (d->reads & 2) ? B : "0", (d->reads & 4) ? C : "0");
    switch (d->mac) {
    case 0:  break;
    case 2:  put(b, "    m = A * B;\n"); break;
    case 3:  put(b, "    m = A + C;\n"); break;
    case 4:  put(b, "    m = A * B + C;\n"); break;
    case 5:  put(b, "    m = dot(A.xyz, B.xyz).xxxx;\n"); break;
    case 6:  put(b, "    m = (dot(A.xyz, B.xyz) + B.w).xxxx;\n"); break;
    case 7:  put(b, "    m = dot(A, B).xxxx;\n"); break;
    case 8:  put(b, "    m = float4(1, A.y * B.y, A.z, B.w);\n"); break;
    case 9:  put(b, "    m = (A < B) ? A : B;\n"); break;
    case 10: put(b, "    m = (A >= B) ? A : B;\n"); break;
    case 11: put(b, "    m = (A < B) ? float4(1, 1, 1, 1) : float4(0, 0, 0, 0);\n"); break;
    case 12: put(b, "    m = (A >= B) ? float4(1, 1, 1, 1) : float4(0, 0, 0, 0);\n"); break;
    case 13: put(b, "    m = A; ar = (int)floor(A.x + 0.001);\n"); break;
    default: put(b, "    m = A;\n"); break;
    }
    switch (d->ilu) {
    case 0: break;
    case 2: put(b, "    l = (C.x == 0 ? asfloat(0x7F800000u) : 1.0 / C.x).xxxx;\n"); break;
    case 3: put(b, "    { float f = 1.0 / C.x, a = clamp(abs(f), 5.42101e-20, 1.884467e19);\n"
                   "      l = (f < 0 ? -a : a).xxxx; }\n"); break;
    case 4: put(b, "    l = (1.0 / sqrt(abs(C.x))).xxxx;\n"); break;
    case 5: put(b, "    { float f = floor(C.x); l = float4(exp2(f), C.x - f, exp2(C.x), 1); }\n"); break;
    case 6: put(b, "    { float ax = abs(C.x);\n"
                   "      if (ax == 0) l = float4(-asfloat(0x7F800000u), 1, -asfloat(0x7F800000u), 1);\n"
                   "      else { float e = floor(log2(ax)); l = float4(e, ax / exp2(e), log2(ax), 1); } }\n"); break;
    case 7: put(b, "    { float nl = C.x > 0 ? C.x : 0, nh = C.y > 0 ? C.y : 0;\n"
                   "      float p = clamp(C.w, -127.9961, 127.9961);\n"
                   "      l = float4(1, nl, C.x > 0 ? pow_c(nh, p) : 0, 1); }\n"); break;
    default: put(b, "    l = C;\n"); break;
    }
    if (d->mac_mask && d->mac_dst != GPU_VP_NO_DST)
        put(b, "    r[%u]%s = m%s;\n", d->mac_dst, mask_str(d->mac_mask, mk), mk);
    if (d->ilu_mask && d->ilu_dst != GPU_VP_NO_DST)
        put(b, "    r[%u]%s = l%s;\n", d->ilu_dst, mask_str(d->ilu_mask, mk), mk);
    if (d->out_kind != GPU_VP_OUT_NONE) {
        const char *src = d->out_from_ilu ? "l" : "m";
        mask_str(d->out_mask, om);
        if (d->out_kind == GPU_VP_OUT_CONST)
            put(b, "    cl[%u]%s = %s%s;\n", d->out_addr, om, src, om);
        else if (d->out_kind == GPU_VP_OUT_OPOS)
            put(b, "    r[12]%s = %s%s;\n", om, src, om);
        else
            put(b, "    o[%u]%s = %s%s;\n", d->out_addr, om, src, om);
    }
    put(b, "  }\n");
}

char *gpu_hlsl_vp(const GpuVpIns *ins, uint32_t n, uint32_t attr_mask)
{
    Buf b = { NULL, 0, 0, 0 };
    int cw = gpu_vp_writes_constants(ins, n);
    uint32_t i, a;

    put(&b, "#define GPU_VP 1\n%s", k_pipeline);
    put(&b, "cbuffer VPC : register(b2) { float4 c[192]; };\n");
    /* powf(): pow(0, 0) is 1, pow(0, e > 0) is 0, pow(0, e < 0) +infinity. */
    put(&b, "float pow_c(float b, float e) {\n"
            "  if (b == 0) return e == 0 ? 1 : (e > 0 ? 0 : asfloat(0x7F800000u));\n"
            "  return pow(b, e);\n}\n");
    put(&b, "struct VIn {\n");
    for (a = 0; a < 16; a++)
        if (attr_mask & (1u << a))
            put(&b, "  float4 v%u : ATTR%u;\n", a, a);
    if (!attr_mask)
        put(&b, "  uint id : SV_VertexID;\n");
    put(&b, "};\nVOut vs_vp(VIn vin) {\n");
    for (a = 0; a < 16; a++)
        put(&b, (attr_mask & (1u << a)) ? "  float4 v%u = vin.v%u;\n"
                                        : "  float4 v%u = float4(0, 0, 0, 1);\n", a, a);
    put(&b, "  float4 r[13], o[13];\n  int ar = 0, q;\n"
            "  [unroll] for (q = 0; q < 13; q++) { r[q] = 0; o[q] = 0; }\n"
            "  r[12].w = 1; o[3].w = 1; o[4].w = 1;\n"
            "  o[9].w = 1; o[10].w = 1; o[11].w = 1; o[12].w = 1;\n");
    if (cw)
        put(&b, "  float4 cl[192];\n  [loop] for (q = 0; q < 192; q++) cl[q] = c[q];\n");
    for (i = 0; i < n; i++)
        emit_ins(&b, &ins[i], cw ? "cl" : "c");
    /* The executor's fixups: a w of +0 or +infinity draws at w = 1, -0 stays
     * behind the eye; the program's viewport is in logical pixels. */
    put(&b,
        "  float4 P = r[12];\n"
        "  float w = P.w;\n"
        "  if ((w == 0 || isinf(w)) && (asuint(w) & 0x80000000u) == 0) w = 1;\n"
        "  float4 t0 = o[9], t1 = o[10], t2 = o[11], t3 = o[12];\n"
        "  t0.xy *= ts01.xy; t1.xy *= ts01.zw; t2.xy *= ts23.xy; t3.xy *= ts23.zw;\n"
        "  return vout(P.x * aa.x, P.y * aa.y, P.z, w, saturate(o[3]),\n"
        "              aa.z != 0 ? saturate(o[4]) : float4(0, 0, 0, 1),\n"
        "              fog_factor(o[5].x), t0, t1, t2, t3);\n"
        "}\n");
    if (b.bad) {
        free(b.p);
        return NULL;
    }
    return b.p;
}
