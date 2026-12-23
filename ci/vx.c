/* vx.c -- vertex program benchmark at the executor: game-like programs, triangles all off the surface */
#define _GNU_SOURCE
#include <math.h>
#define main rb_main
#include "rb.c"
#undef main
#include "nv2a_vsh_interp.h"
#include "progs.h"
#define NV_ 24000
typedef struct { float p[3], w[2], n[3]; uint32_t c; uint8_t bone[4]; float t0[2], t1[2]; } MV;   /* 56 bytes */
static double best(uint32_t prim, uint32_t n, int split)
{
    double b = 1e30; int r;
    for (r = 0; r < 9; r++) { double t = now(); uint32_t s;
        for (s = 0; s < n; s += (uint32_t)split) { m(0x17FC, prim); for (uint32_t q = s; q < s + (uint32_t)split && q < n; q += 256) { uint32_t c = s + split - q; if (c > 256) c = 256; if (q + c > n) c = n - q; m(0x1810, (c - 1) << 24 | q); } m(0x17FC, 0); }
        t = now() - t; if (t < b) b = t; }
    return b / n;
}
static uint32_t oh(uint32_t n) { uint32_t h = 2166136261u, i; const uint32_t *p = (const uint32_t *)s_xf; for (i = 0; i < n * sizeof *s_xf / 4; i++) h = (h ^ p[i]) * 16777619u; return h; }
int main(void)
{
    uint32_t i; MV *v;
    s_mem = (uint8_t *)calloc(1, MEM_BYTES);
    if (!getenv("RECOMP_RASTER_THREADS")) setenv("RECOMP_RASTER_THREADS", "1", 1);
    m(0x0208, 0x0128); m(0x0200, W << 16); m(0x0204, H << 16); m(0x020C, W * 4 | (W * 4) << 16); m(0x0210, COLOR_AT); m(0x0214, 0x300000);
    for (i = 0; i < 192; i++) { float c[4] = { (lcg() % 1000) * 0.002f - 1, (lcg() % 1000) * 0.002f - 1, (lcg() % 1000) * 0.002f - 1, (lcg() % 1000) * 0.002f }; nv2a_vsh_set_constant(i, c); }
    { const float c58[4] = {320, -240, 1000, 0}, c59[4] = {90000, 240, 0, 0}, w1[4] = {0, 0, 0, 1}, row3[4] = {0, 0, 0.01f, 5}; nv2a_vsh_set_constant(58, c58); nv2a_vsh_set_constant(59, c59); nv2a_vsh_set_constant(104, w1); nv2a_vsh_set_constant(99, row3); }
    v = (MV *)(s_mem + POS_AT);
    for (i = 0; i < NV_; i++) { int k; for (k = 0; k < 3; k++) { v[i].p[k] = (lcg() % 1000) * 0.01f; v[i].n[k] = (lcg() % 1000) * 0.002f - 1; } v[i].w[0] = 0.7f; v[i].w[1] = 0.3f; v[i].c = lcg(); v[i].bone[0] = (uint8_t)(lcg() % 16 * 3); v[i].bone[1] = (uint8_t)(lcg() % 16 * 3); v[i].t0[0] = v[i].t0[1] = v[i].t1[0] = v[i].t1[1] = (lcg() % 1000) * 0.01f; }
#define ATTR(a, off, type, size) (m(0x1720 + 4 * (a), POS_AT + (uint32_t)(off)), m(0x1760 + 4 * (a), (type) | (size) << 4 | (uint32_t)sizeof(MV) << 8))
    ATTR(0, 0, 2, 3); ATTR(1, 12, 2, 2); ATTR(2, 20, 2, 3); ATTR(3, 32, 0, 4); ATTR(5, 36, 4, 4); ATTR(9, 40, 2, 2); ATTR(10, 48, 2, 2);
    m(0x1E94, 2);
    nv2a_vsh_set_start_slot(0);
    { int p; for (p = 0; p < 2; p++) { double a, b; uint32_t h0, h1;
        if (p) prog_skinned(); else prog_static();
#ifdef HAVE_BATCH
        s_vsh_batch = 0;
#endif
        a = best(5, NV_, NV_); h0 = oh(NV_);
        printf("%-8s %2u instructions: one by one %.1f ns a vertex", p ? "skinned" : "static", pc, a);
#ifdef HAVE_BATCH
        s_vsh_batch = 1; b = best(5, NV_, NV_); h1 = oh(NV_);
        printf(", batch %.1f (%.1fx) %s", b, a / b, h0 == h1 ? "same" : "DIFFERENT");
        { double t, tb = 1e30, tr = 1e30; int r; uint32_t inp, q; Nv2aVshOutput *o[NV2A_VSH_GROUP]; for (q = 0; q < NV2A_VSH_GROUP; q++) o[q] = &s_xf[q];
          s_gpu.idx_count = NV_; for (q = 0; q < NV_; q++) s_gpu.idx[q] = q;
          for (r = 0; r < 9; r++) { t = now(); vsh_batch(s_xf); t = now() - t; if (t < tb) tb = t; t = now(); nv2a_vsh_group_begin(NV_, &inp); for (q = 0; q < NV_; q += NV2A_VSH_GROUP) nv2a_vsh_group_run(NV2A_VSH_GROUP, o); t = now() - t; if (t < tr) tr = t; }
          printf("\n   vsh_batch alone %.1f ns a vertex, of which running %.1f", tb / NV_, tr / NV_); }
        { static const int sp[] = {4, 6, 24, 60, 300}; int k; printf("\n   by batch size:"); for (k = 0; k < 5; k++) { s_vsh_batch = 0; a = best(sp[k] == 4 ? 8 : 5, NV_, sp[k]); s_vsh_batch = 1; b = best(sp[k] == 4 ? 8 : 5, NV_, sp[k]); printf("  %d: %.0f -> %.0f", sp[k], a, b); } }
#else
        (void)b; (void)h0; (void)h1;
#endif
        printf("\n"); } }
    return 0;
}
