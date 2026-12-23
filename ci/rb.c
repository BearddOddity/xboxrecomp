/* rb.c -- raster benchmark: game-like states on the software path. Includes the executor to reach its statics. */
#define _GNU_SOURCE
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include EXEC_C
#include "cc.h"
#define W 640
#define H 480
#define COLOR_AT 0x100000u
#define POS_AT   0x400000u
#define TEX0_AT  0x600000u
#define TEX1_AT  0x700000u
#define MEM_BYTES 0x1000000u
static uint8_t *s_mem;
ptrdiff_t xbox_GetMemoryOffset(void) { return (ptrdiff_t)s_mem; }
uint32_t g_xbox_image_lo, g_xbox_image_hi, g_xbox_stack_base, g_xbox_stack_size;
uint32_t xbox_ContiguousAllocatedBytes(void) { return 0; }
void xbox_FramebufferWindowSet(uint32_t va, uint32_t pitch) { (void)va; (void)pitch; }
void xbox_FramebufferWindowSetAA(uint32_t sy) { (void)sy; }
uint32_t xbox_Nv2aFenceWordVa(void) { return 0; }
int nv2a_pb_dma_walk(void) { return 1; }
void xbox_FramebufferWindowStart(void) {}
void xbox_FramebufferWindowFrameStats(uint32_t draws) { (void)draws; }
void xbox_FramebufferWindowPresent(uint32_t va, uint32_t pitch) { (void)va; (void)pitch; }
void xbox_Nv2aFrameCounterFlip(void) {}
void xbox_Nv2aProgressNotify(void) {}
int nv2a_pb_scan_in_call(void) { return 0; }
uint32_t xbox_VblankCount(void) { return 0; }
uint64_t xbox_HostNowNs(void) { return 0; }
uint32_t xbox_Nv2aFrameCountersOwned(void) { return 0; }
int xbox_Nv2aPgraphRaise(uint32_t addr, uint32_t data) { (void)addr; (void)data; return 0; }
int xbox_Nv2aPgraphWaitAck(uint32_t timeout_ms) { (void)timeout_ms; return 1; }
volatile uint32_t *xbox_Nv2aRegPtr(uint32_t offset) { (void)offset; return NULL; }
static void m(uint32_t method, uint32_t param) { nv2a_pb_exec_method(0, method, param); }
static uint32_t f2u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static void mf(uint32_t method, float f) { m(method, f2u(f)); }
static uint32_t rng = 1; static uint32_t lcg(void) { rng = rng * 1664525u + 1013904223u; return rng >> 8; }

typedef struct { float x, y, z; uint32_t d; float u0, v0, u1, v1; } V;   /* 32 bytes */
static uint32_t nv;
static V *vb(void) { return (V *)(s_mem + POS_AT); }
static void vtx(float x, float y, float z, uint32_t d, float u0, float v0, float u1, float v1)
{ V *v = vb() + nv++; v->x = x; v->y = y; v->z = z; v->d = d; v->u0 = u0; v->v0 = v0; v->u1 = u1; v->v1 = v1; }
static void draw(uint32_t prim, uint32_t n)
{
    uint32_t s; m(0x17FC, prim);
    for (s = 0; s < n; s += 256) m(0x1810, ((n - s > 256 ? 256 : n - s) - 1) << 24 | s);
    m(0x17FC, 0);
}
static void texture(int st, uint32_t at, uint32_t fmt, int lw, int lh, uint32_t filter)
{
    uint32_t o = 0x40u * (uint32_t)st;
    m(0x1B00 + o, at);
    m(0x1B04 + o, fmt << 8 | 1u << 16 | (uint32_t)lw << 20 | (uint32_t)lh << 24 | 2u << 4);
    m(0x1B08 + o, 0x010101);              /* wrap */
    m(0x1B14 + o, filter);
}
static void combiner1(void)            /* t0 * diffuse, fog blend */
{
    m(0x1E60, 1); m(0x1E70, 1);
    m(0x0AC0, 0x04080000); m(0x0260, 0x14180000); m(0x1E40, 0xC00); m(0x0AA0, 0xC00);
    m(0x0288, 0x130C0300); m(0x028C, 0x1C80);
}
static void combiner2(void)            /* t0 * diffuse, then * t1 * 2 */
{
    m(0x1E60, 2); m(0x1E70, 1 | 1 << 5);
    m(0x0AC0, 0x04080000); m(0x0260, 0x14180000); m(0x1E40, 0xC00); m(0x0AA0, 0xC00);
    m(0x0AC4, 0x0C090000); m(0x0264, 0x1C190000); m(0x1E44, 0x10C00); m(0x0AA4, 0xC00);
    m(0x0288, 0x130C0300); m(0x028C, 0x1C80);
}
static void combiner3(void)            /* detail + specular + lerp: 4 stages, constants */
{
    m(0x1E60, 4 | 0x11000 | 0x000); m(0x1E70, 1 | 1 << 5 | 1 << 10);
    m(0x0AC0, 0x04080000); m(0x0260, 0x14180000); m(0x1E40, 0xC00); m(0x0AA0, 0xC00);
    m(0x0AC4, 0x0C090A21); m(0x0264, 0x1C191A31); m(0x1E44, 0xC00); m(0x0AA4, 0xC00);
    m(0x0AC8, 0x0C010220); m(0x0268, 0x1C111230); m(0x1E48, 0xD00); m(0x0AA8, 0xD00);
    m(0x0ACC, 0x0C0D0520); m(0x026C, 0x1C1D1530); m(0x1E4C, 0x10C00); m(0x0AAC, 0xC00);
    m(0x0A60, 0xFF808080); m(0x0A80, 0xFFC0C0C0);
    m(0x0288, 0x130C0300); m(0x028C, 0x1C80);
}
static void run(const char *name, uint32_t prim, uint32_t n)
{
    double best = 1e30; int r; uint64_t p0, p1, d0, d1;
    p0 = s_gpu.xf_pixels; d0 = s_gpu.xf_depth_fail;
    draw(prim, n);
    p1 = s_gpu.xf_pixels - p0; d1 = s_gpu.xf_depth_fail - d0;
    for (r = 0; r < (getenv("ONCE") ? 0 : 5); r++) { double t = now(); draw(prim, n); t = now() - t; if (t < best) best = t; }
    printf("%-46s %8.2f ms  %8llu px  %6.1f ns/px  (zfail %llu)\n", name, best / 1e6, (unsigned long long)p1, best / (double)(p1 ? p1 : 1), (unsigned long long)d1);
}
static uint32_t crc(void) { uint32_t h = 2166136261u; uint32_t i; const uint32_t *p = (const uint32_t *)(s_mem + COLOR_AT); for (i = 0; i < W * H; i++) h = (h ^ p[i]) * 16777619u; return h; }
static void quad(float x0, float y0, float x1, float y1, float z, uint32_t d, float t)
{
    vtx(x0, y0, z, d, 0, 0, 0, 0); vtx(x1, y0, z, d, t, 0, 1, 0); vtx(x1, y1, z, d, t, t, 1, 1);
    vtx(x0, y0, z, d, 0, 0, 0, 0); vtx(x1, y1, z, d, t, t, 1, 1); vtx(x0, y1, z, d, 0, t, 0, 1);
}
int main(int argc, char **argv)
{
    static const float I[16] = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 };
    uint32_t i;
    (void)argc; (void)argv;
    s_mem = (uint8_t *)calloc(1, MEM_BYTES);
    if (!getenv("RECOMP_RASTER_THREADS")) setenv("RECOMP_RASTER_THREADS", "1", 1);
    for (i = 0; i < 0x200000; i += 4) { uint32_t v = lcg() ^ lcg() << 12; memcpy(s_mem + TEX0_AT + i, &v, 4); }
    m(0x0208, 0x0128); m(0x0200, W << 16); m(0x0204, H << 16); m(0x020C, W * 4 | (W * 4) << 16); m(0x0210, COLOR_AT); m(0x0214, 0x300000);
    for (i = 0; i < 16; i++) mf(0x0680 + 4 * i, I[i]);
    m(0x1E94, 0);
    m(0x1720, POS_AT); m(0x1760, 2 | 3 << 4 | sizeof(V) << 8);
    m(0x172C, POS_AT + 12); m(0x176C, 0 | 4 << 4 | sizeof(V) << 8);
    m(0x1744, POS_AT + 16); m(0x1784, 2 | 2 << 4 | sizeof(V) << 8);
    m(0x1748, POS_AT + 24); m(0x1788, 2 | 2 << 4 | sizeof(V) << 8);
    m(0x174C, POS_AT + 24); m(0x178C, 2 | 2 << 4 | sizeof(V) << 8);
    m(0x1D8C, 0xFFFFFF00); m(0x1D90, 0xFF203040); m(0x1D94, 0xF3);
    m(0x030C, 1); m(0x0354, 0x203); m(0x035C, 1);

    texture(0, TEX0_AT, 0x0C, 8, 8, 2u << 24 | 2u << 16);        /* DXT1 256x256 bilinear */
    texture(1, TEX1_AT, 0x06, 7, 7, 2u << 24 | 2u << 16);        /* A8R8G8B8 swizzled */
    texture(2, TEX1_AT + 0x40000, 0x05, 7, 7, 2u << 24 | 2u << 16);   /* R5G6B5 */
    combiner1();
    nv = 0; quad(0, 0, W, H, 100, 0xFFC0D0E0, 4);
    run("full screen, DXT1 bilinear, modulate", 5, nv); printf("   crc %08X\n", crc());
    texture(0, TEX0_AT, 0x0C, 8, 8, 1u << 24 | 1u << 16);
    run("same, nearest", 5, nv); printf("   crc %08X\n", crc());
    texture(0, TEX0_AT, 0x0C, 8, 8, 2u << 24 | 2u << 16);
    combiner2();
    run("full screen, DXT1 + ARGB lightmap, 2 stages", 5, nv); printf("   crc %08X\n", crc());
    combiner3();
    run("full screen, 3 textures, 4 stages", 5, nv); printf("   crc %08X\n", crc());
    combiner1();
    m(0x0304, 1); m(0x0344, 0x302); m(0x0348, 0x303); m(0x035C, 0);
    texture(0, TEX0_AT, 0x0F, 8, 8, 2u << 24 | 2u << 16);
    run("full screen, DXT5 alpha blended", 5, nv); printf("   crc %08X\n", crc());
    m(0x0304, 0); m(0x035C, 1);
    texture(0, TEX0_AT, 0x0C, 8, 8, 2u << 24 | 2u << 16);
    combiner2();
    nv = 0;                                                     /* 9600 triangles of ~32 px */
    { int x, y; for (y = 0; y < 60; y++) for (x = 0; x < 80; x++) { float j = (float)(lcg() % 100) * 0.03f; quad(x * 8.0f + j, y * 8.0f + j, x * 8 + 8.0f + j, y * 8 + 8.0f + j, 90, 0xFF000000u | lcg(), 0.2f); } }
    run("9600 triangles of 32 px, 2 textures", 5, nv); printf("   crc %08X\n", crc());
    nv = 0; for (i = 0; i < 400; i++) { float x = (float)(lcg() % 600), y = (float)(lcg() % 300); vtx(x, y, 80, 0xFFFFFFFF, 0, 0, 0, 0); vtx(x + 20, y + 170, 80, 0xFF80FFFF, 1, 0, 1, 0); vtx(x + 26, y + 168, 80, 0xFFFFFF80, 0, 1, 0, 1); }
    run("400 thin slanted triangles, 2 textures", 5, nv); printf("   crc %08X\n", crc());
    nv = 0; quad(0, 0, W, H, 200, 0xFFC0D0E0, 4);
    run("full screen, all behind (z fail)", 5, nv);
    { double t = now(); for (i = 0; i < 20; i++) m(0x1D94, 0xF3); printf("clear colour + depth: %.2f ms\n", (now() - t) / 20 / 1e6); }
    texture(0, TEX0_AT, 0x0C, 8, 8, 2u << 24 | 2u << 16); combiner1(); nv = 0;
    vtx(0, 0, 70, 0xFFC0D0E0, 0, 0, 0, 0); vtx(W, 0, 70, 0xFFC0D0E0, 20, 0, 1, 0); vtx(W, H, 70, 0xFFC0D0E0, 20, 2, 1, 1);
    vtx(0, 0, 70, 0xFFC0D0E0, 0, 0, 0, 0); vtx(W, H, 70, 0xFFC0D0E0, 20, 2, 1, 1); vtx(0, H, 70, 0xFFC0D0E0, 0, 2, 0, 1);
    run("full screen, 8 to 1 slope (RECOMP_TEX_ANISO)", 5, nv); printf("   crc %08X\n", crc());
    return 0;
}
