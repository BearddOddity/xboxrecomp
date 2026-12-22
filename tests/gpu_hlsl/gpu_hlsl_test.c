/*
 * gpu_hlsl: the D3D11 back end's shader text (src/video/gpu_hlsl.c).
 *
 * 1. Decode, against the CPU interpreter. Random programs (every field
 *    random, FINAL on the last slot) and random inputs and constants run
 *    through nv2a_vsh_run() and through gpu_vp_eval(), which follows the
 *    rules the generated shader follows. Every output must match bit for bit
 *    (NaN matches NaN): oPos, both colours (clamped, as the interpreter hands
 *    them over), fog and the four texture coordinates. The interpreter
 *    writes c[] with CXT_WRITE_EN on; constants are reloaded for every
 *    vertex, so its writes and the shader's private copy agree.
 * 2. The text. Hand-made instructions must come out as the expected HLSL
 *    statements (sources, swizzles, negation, relative constants, the ILU's
 *    R1 when paired, outputs, constant writes, the w fixup).
 * 3. With an output folder as argv[1], write the shaders there, for the
 *    glslangValidator steps CMake adds when it finds the tool (gs_cull from
 *    a copy without the clip-distance semantic, which crashes that tool).
 */
#include "gpu_hlsl.h"
#include "nv2a_vsh_interp.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int s_fail;

#define CHECK(c) do { if (!(c)) { s_fail = 1; \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static uint32_t s_rng = 12345u;
static uint32_t rnd(void)
{
    s_rng ^= s_rng << 13; s_rng ^= s_rng >> 17; s_rng ^= s_rng << 5;
    return s_rng;
}

static float rnd_float(void)
{
    uint32_t r = rnd() % 16;
    if (r == 0) return 0.0f;
    if (r == 1) return -0.0f;
    if (r == 2) return 1.0f;
    return ((float)(rnd() % 20001) - 10000.0f) / 1250.0f;
}

static int same(float a, float b)
{
    uint32_t x, y;
    if (a != a && b != b)
        return 1;
    memcpy(&x, &a, 4);
    memcpy(&y, &b, 4);
    return x == y;
}

static int same4(const float *a, const float *b)
{
    return same(a[0], b[0]) && same(a[1], b[1]) && same(a[2], b[2]) && same(a[3], b[3]);
}

static void clamp4(const float *s, float *d)
{
    int k;
    for (k = 0; k < 4; k++)
        d[k] = s[k] > 1.0f ? 1.0f : (s[k] >= 0.0f ? s[k] : 0.0f);
}

static void differential(void)
{
    static float c[192][4];
    float in[16][4];
    uint32_t prog[GPU_VP_SLOTS][4];
    GpuVpIns ins[GPU_VP_SLOTS];
    int p, v, mismatches = 0, runs = 0;

    for (p = 0; p < 3000; p++) {
        uint32_t len = 1 + rnd() % 24, s, n;
        for (s = 0; s < len; s++) {
            prog[s][0] = 0;
            prog[s][1] = rnd();
            prog[s][2] = rnd();
            prog[s][3] = rnd() & ~1u;
            /* Keep a0.x small, often: relative reads then land in range. */
            if ((rnd() & 3) == 0)
                prog[s][1] = (prog[s][1] & ~(0xFu << 21)) | (13u << 21);
        }
        prog[len - 1][3] |= 1u;
        n = gpu_vp_decode((const uint32_t (*)[4])prog, len, ins);
        CHECK(n == len);
        for (s = 0; s < len; s++)
            nv2a_vsh_set_instruction(s, prog[s]);
        nv2a_vsh_set_start_slot(0);
        nv2a_vsh_set_cxt_write(1);
        for (v = 0; v < 4; v++) {
            Nv2aVshOutput ref;
            float opos[4], o[13][4], d0[4], d1[4];
            int k, i, ok;
            for (i = 0; i < 16; i++)
                for (k = 0; k < 4; k++)
                    in[i][k] = rnd_float();
            for (i = 0; i < 192; i++)
                for (k = 0; k < 4; k++)
                    c[i][k] = (rnd() % 8) ? rnd_float() : (float)(rnd() % 5) - 2.0f;
            for (i = 0; i < 192; i++)
                nv2a_vsh_set_constant((uint32_t)i, c[i]);
            if (!nv2a_vsh_run((const float (*)[4])in, &ref)) {
                CHECK(!"interpreter ran no program");
                continue;
            }
            gpu_vp_eval(ins, n, (const float (*)[4])in, (const float (*)[4])c, opos, o);
            clamp4(o[3], d0);
            clamp4(o[4], d1);
            ok = same4(ref.pos, opos) && same4(ref.d0, d0) && same4(ref.d1, d1)
              && same4(ref.fog, o[5]) && same4(ref.tex[0], o[9])
              && same4(ref.tex[1], o[10]) && same4(ref.tex[2], o[11])
              && same4(ref.tex[3], o[12]);
            runs++;
            if (!ok && mismatches++ < 4)
                printf("  program %d vertex %d: pos %g %g %g %g vs %g %g %g %g\n",
                       p, v, ref.pos[0], ref.pos[1], ref.pos[2], ref.pos[3],
                       opos[0], opos[1], opos[2], opos[3]);
        }
    }
    printf("  %d random vertices, %d differ from the interpreter\n", runs, mismatches);
    CHECK(runs == 12000 && mismatches == 0);
}

/* ---- the text ------------------------------------------------------------ */

/* An instruction from fields (nv2a_vsh_interp.c's table). Sources: mux 1
 * temp, 2 input, 3 constant; swizzle 0x1B is .xyzw. */
typedef struct {
    int mac, ilu, cidx, vin;
    int amux, areg, aneg, asw;
    int bmux, breg, bneg, bsw;
    int cmux, creg, cneg, csw;
    int mac_mask, tdst, ilu_mask, omask, to_o, oaddr, from_ilu, rel, final;
} Ins;

static void enc(const Ins *i, uint32_t w[4])
{
    w[0] = 0;
    w[1] = ((uint32_t)i->ilu << 25) | ((uint32_t)i->mac << 21) | ((uint32_t)i->cidx << 13)
         | ((uint32_t)i->vin << 9) | ((uint32_t)i->aneg << 8) | (uint32_t)i->asw;
    w[2] = ((uint32_t)i->areg << 28) | ((uint32_t)i->amux << 26) | ((uint32_t)i->bneg << 25)
         | ((uint32_t)i->bsw << 17) | ((uint32_t)i->breg << 13) | ((uint32_t)i->bmux << 11)
         | ((uint32_t)i->cneg << 10) | ((uint32_t)i->csw << 2) | ((uint32_t)(i->creg >> 2) & 3);
    w[3] = (((uint32_t)i->creg & 3) << 30) | ((uint32_t)i->cmux << 28)
         | ((uint32_t)i->mac_mask << 24) | ((uint32_t)i->tdst << 20)
         | ((uint32_t)i->ilu_mask << 16) | ((uint32_t)i->omask << 12)
         | ((uint32_t)i->to_o << 11) | ((uint32_t)i->oaddr << 3)
         | ((uint32_t)i->from_ilu << 2) | ((uint32_t)i->rel << 1) | (uint32_t)i->final;
}

static char *build(const Ins *list, int n, uint32_t mask, GpuVpIns *dec)
{
    uint32_t w[GPU_VP_SLOTS][4];
    int i;
    for (i = 0; i < n; i++)
        enc(&list[i], w[i]);
    if (gpu_vp_decode((const uint32_t (*)[4])w, (uint32_t)n, dec) != (uint32_t)n)
        return NULL;
    return gpu_hlsl_vp(dec, (uint32_t)n, mask);
}

static int has(const char *text, const char *needle)
{
    int ok = text && strstr(text, needle) != NULL;
    if (!ok)
        printf("  missing: %s\n", needle);
    return ok;
}

static void text_cases(const char *dir)
{
    GpuVpIns dec[GPU_VP_SLOTS];
    char *t;

    /* The XDK's epilogue shape: dp4s against c[96..99] into oPos, a
     * paired MAC + ILU (RCC into R1 whatever the temp field says), then a
     * MAD into oPos with R1.x; texture coordinate and colour moves. */
    {
        Ins p[6];
        memset(p, 0, sizeof p);
        p[0].mac = 7; p[0].amux = 2; p[0].vin = 0; p[0].asw = 0x1B;      /* dp4 o[0].x, v0, c[96] */
        p[0].bmux = 3; p[0].cidx = 96; p[0].bsw = 0x1B;
        p[0].omask = 8; p[0].to_o = 1; p[0].oaddr = 0;
        p[1].mac = 1; p[1].amux = 1; p[1].areg = 12; p[1].asw = 0x1B;     /* mov o[0].yzw, r12 */
        p[1].ilu = 3; p[1].cmux = 1; p[1].creg = 12; p[1].csw = 0xFF;     /* rcc r1.x, r12.w */
        p[1].tdst = 7; p[1].ilu_mask = 8;
        p[1].omask = 7; p[1].to_o = 1; p[1].oaddr = 0;
        p[2].mac = 4; p[2].amux = 1; p[2].areg = 12; p[2].asw = 0x1B;     /* mad o[0], r12, r1.x, c[59] */
        p[2].bmux = 1; p[2].breg = 1; p[2].bsw = 0x00;
        p[2].cmux = 3; p[2].cidx = 59; p[2].csw = 0x1B;
        p[2].omask = 15; p[2].to_o = 1; p[2].oaddr = 0;
        p[3].mac = 1; p[3].amux = 2; p[3].vin = 9; p[3].asw = 0x1B;      /* mov o[9].xy, v9 */
        p[3].omask = 12; p[3].to_o = 1; p[3].oaddr = 9;
        p[4].mac = 1; p[4].amux = 2; p[4].vin = 3; p[4].asw = 0x1B; p[4].aneg = 1;   /* mov o[3], -v3.wzyx */
        p[4].asw = 0xE4;                                                  /* .wzyx */
        p[4].omask = 15; p[4].to_o = 1; p[4].oaddr = 3;
        p[5].mac = 3; p[5].amux = 1; p[5].areg = 13; p[5].asw = 0x1B;     /* add r2, r13 (reads r0), c[a0+5] */
        p[5].cmux = 3; p[5].cidx = 5; p[5].rel = 1; p[5].csw = 0x1B;
        p[5].mac_mask = 15; p[5].tdst = 2; p[5].final = 1;
        t = build(p, 6, (1u << 0) | (1u << 3) | (1u << 9), dec);
        CHECK(t != NULL);
        CHECK(has(t, "float4 v0 : ATTR0;") && has(t, "float4 v9 : ATTR9;")
           && has(t, "float4 v1 = float4(0, 0, 0, 1);"));
        CHECK(has(t, "A = v0.xyzw, B = c[96].xyzw") && has(t, "m = dot(A, B).xxxx;")
           && has(t, "r[12].x = m.x;"));
        CHECK(has(t, "C = r[12].wwww") && has(t, "r[1].x = l.x;") && !strstr(t, "r[7]"));
        CHECK(has(t, "r[12].yzw = m.yzw;"));
        CHECK(has(t, "B = r[1].xxxx, C = c[59].xyzw") && has(t, "m = A * B + C;")
           && has(t, "r[12].xyzw = m.xyzw;"));
        CHECK(has(t, "o[9].xy = m.xy;"));
        CHECK(has(t, "A = -v3.wzyx"));
        CHECK(has(t, "A = r[0].xyzw") && has(t, "c[((uint)(5 + ar) < 192u) ? 5 + ar : 0]")
           && has(t, "r[2].xyzw = m.xyzw;"));
        CHECK(has(t, "(asuint(w) & 0x80000000u) == 0) w = 1;"));
        CHECK(!strstr(t, "cl["));
        if (dir && t) {
            char path[512];
            FILE *f;
            snprintf(path, sizeof path, "%s/vp_epilogue.hlsl", dir);
            if ((f = fopen(path, "wb")) != NULL) { fputs(t, f); fclose(f); }
        }
        free(t);
    }
    /* Every MAC and ILU op, a constant write, an ARL; the shader keeps a
     * private copy of c[] once anything writes it. */
    {
        Ins p[20];
        int i, k = 0;
        memset(p, 0, sizeof p);
        for (i = 1; i <= 13; i++, k++) {
            p[k].mac = i; p[k].amux = 2; p[k].vin = 1; p[k].asw = 0x1B;
            p[k].bmux = 3; p[k].cidx = 10; p[k].bsw = 0x1B;
            p[k].cmux = 1; p[k].creg = 3; p[k].csw = 0x1B;
            p[k].mac_mask = 15; p[k].tdst = 4;
        }
        for (i = 2; i <= 7; i++, k++) {
            p[k].ilu = i; p[k].cmux = 2; p[k].vin = 2; p[k].csw = 0x1B;
            p[k].ilu_mask = 15; p[k].tdst = 5;
        }
        p[k - 1].omask = 15; p[k - 1].to_o = 0; p[k - 1].oaddr = 120; p[k - 1].from_ilu = 1;
        p[k - 1].final = 1;
        t = build(p, k, (1u << 1) | (1u << 2), dec);
        CHECK(t != NULL);
        CHECK(has(t, "m = A * B;") && has(t, "m = A + C;") && has(t, "m = dot(A.xyz, B.xyz).xxxx;")
           && has(t, "m = (dot(A.xyz, B.xyz) + B.w).xxxx;") && has(t, "m = float4(1, A.y * B.y, A.z, B.w);")
           && has(t, "m = (A < B) ? A : B;") && has(t, "m = (A >= B) ? A : B;")
           && has(t, "m = (A < B) ? float4(1, 1, 1, 1)") && has(t, "m = (A >= B) ? float4(1, 1, 1, 1)")
           && has(t, "ar = (int)floor(A.x + 0.001);"));
        CHECK(has(t, "C.x == 0 ? asfloat(0x7F800000u)") && has(t, "clamp(abs(f), 5.42101e-20, 1.884467e19)")
           && has(t, "l = (1.0 / sqrt(abs(C.x))).xxxx;") && has(t, "exp2(f), C.x - f, exp2(C.x), 1")
           && has(t, "float e = floor(log2(ax));") && has(t, "pow_c(nh, p)"));
        CHECK(has(t, "r[5].xyzw = l.xyzw;") && has(t, "cl[120].xyzw = l.xyzw;")
           && has(t, "float4 cl[192];") && has(t, "B = cl[10].xyzw"));
        if (dir && t) {
            char path[512];
            FILE *f;
            snprintf(path, sizeof path, "%s/vp_ops.hlsl", dir);
            if ((f = fopen(path, "wb")) != NULL) { fputs(t, f); fclose(f); }
        }
        free(t);
    }
    /* No FINAL in the slots given: nothing to draw. */
    {
        Ins p[2];
        uint32_t w[2][4];
        memset(p, 0, sizeof p);
        p[0].mac = 1; p[1].mac = 1;
        enc(&p[0], w[0]); enc(&p[1], w[1]);
        CHECK(gpu_vp_decode((const uint32_t (*)[4])w, 2, dec) == 0);
    }
    /* The shared text has every entry point. */
    {
        const char *s = gpu_hlsl_pipeline();
        CHECK(has(s, "VOut vs_screen(SIn i)") && has(s, "void gs_cull(") && has(s, "float4 ps_comb(VOut i)")
           && has(s, "float4 vs_quad(") && has(s, "float4 ps_fill("));
        /* Stages: part of a render target (uvx), no-alpha formats over one,
         * cube maps; the clear quad's depth. */
        CHECK(has(s, "float4 uvx[4];") && has(s, "float4 qz;") && has(s, "TextureCube cx3 : register(t7);"));
        CHECK(has(s, "c = cu.Sample(s, any(tc.xyz) ? tc.xyz : ") && has(s, "tc.xy / q * x.xy + x.zw")
           && has(s, "if ((on & 2) != 0) c.a = 1;"));
        CHECK(has(s, "stage(tx3, cx3, sm3, tc3, (prog >> 15) & 31, texon.w, uvx[3])"));
        CHECK(has(s, "return float4(p * float2(2, -2) + float2(-1, 1), qz.x, 1);"));
    }
    /* The C constant buffers lay out as the HLSL ones: float4 rows. */
    {
        CHECK(sizeof(GpuDrawCB) == 128 && sizeof(GpuCombCB) == 624);
        CHECK(offsetof(GpuCombCB, texon) == 448 && offsetof(GpuCombCB, fill) == 464);
        CHECK(offsetof(GpuCombCB, uvx) == 480 && offsetof(GpuCombCB, qz) == 544);
        CHECK(offsetof(GpuCombCB, zt) == 560);
    }
    {
        const char *s = gpu_hlsl_pipeline();
        if (dir) {
            char path[512];
            FILE *f;
            snprintf(path, sizeof path, "%s/pipeline.hlsl", dir);
            if ((f = fopen(path, "wb")) != NULL) { fputs(s, f); fclose(f); }
            /* glslangValidator crashes on a clip distance in a geometry
             * shader's input; the copy it checks gs_cull in carries that
             * member as an ordinary interpolant. */
            snprintf(path, sizeof path, "%s/pipeline_gs.hlsl", dir);
            if ((f = fopen(path, "wb")) != NULL) {
                const char *p = s, *hit;
                while ((hit = strstr(p, "SV_ClipDistance0")) != NULL) {
                    fwrite(p, 1, (size_t)(hit - p), f);
                    fputs("TEXCOORD6", f);
                    p = hit + strlen("SV_ClipDistance0");
                }
                fputs(p, f);
                fclose(f);
            }
        }
    }
}

int main(int argc, char **argv)
{
    differential();
    text_cases(argc > 1 ? argv[1] : NULL);
    printf(s_fail ? "FAIL\n" : "PASS\n");
    return s_fail;
}
