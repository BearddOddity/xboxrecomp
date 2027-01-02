/* A window to look at: GPU commands as a title sends them, decoded by the
 * pushbuffer executor, drawn by the Vulkan back end and shown in the SDK's own
 * framebuffer window. The title bar names the graphics card.
 *
 *   vulkan-window [frames] [picture.bmp]
 *
 * Runs until the window is closed, or for so many frames; the last one is then
 * written to the picture. If Vulkan cannot start it says so and ends, and never
 * shows the CPU rasteriser's picture instead. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#include <timeapi.h>
#define sleep_ms(n) Sleep(n)
#else
#include <unistd.h>
#define sleep_ms(n) usleep((n) * 1000)
#endif

#include "kernel.h"
#include "xbox_memory_layout.h"
#include "gpu_vulkan.h"
#include "video_player.h"

#define W 640u
#define H 480u
/* Guest memory nobody else uses here. */
#define FRAME_AT(i) (0x02000000u + 0x00200000u * (i))
#define ZETA_AT   0x02400000u
#define BOARD_AT  0x02600000u           /* a chequered texture */
#define LABEL_AT  0x02640000u           /* a word, for the cube */
#define BANNER_AT 0x02680000u
#define VERT_AT   0x02700000u
#define MAX_VERTS 0x1000u

typedef void (*recomp_func_t)(void);
recomp_func_t recomp_lookup(uint32_t va);
recomp_func_t recomp_lookup(uint32_t va) { (void)va; return NULL; }
recomp_func_t recomp_lookup_manual(uint32_t va);
recomp_func_t recomp_lookup_manual(uint32_t va) { (void)va; return NULL; }

extern void nv2a_pb_exec_method(uint32_t subch, uint32_t method, uint32_t param);
static void m(uint32_t method, uint32_t param) { nv2a_pb_exec_method(0, method, param); }
static void mf(uint32_t method, float f) { uint32_t u; memcpy(&u, &f, 4); m(method, u); }
static uint8_t *guest(uint32_t va) { return (uint8_t *)((uintptr_t)va + xbox_GetMemoryOffset()); }

static int s_frames;                    /* 0: until the window is closed */
static const char *s_picture;

/* ---- textures ------------------------------------------------------------ */

static const struct { char c; uint8_t row[7]; } k_font[] = {
    { 'A', { 14, 17, 17, 31, 17, 17, 17 } }, { 'B', { 30, 17, 17, 30, 17, 17, 30 } },
    { 'C', { 14, 17, 16, 16, 16, 17, 14 } }, { 'D', { 30, 17, 17, 17, 17, 17, 30 } },
    { 'E', { 31, 16, 16, 30, 16, 16, 31 } }, { 'K', { 17, 18, 20, 24, 20, 18, 17 } },
    { 'L', { 16, 16, 16, 16, 16, 16, 31 } }, { 'M', { 17, 27, 21, 21, 17, 17, 17 } },
    { 'N', { 17, 25, 21, 19, 17, 17, 17 } }, { 'O', { 14, 17, 17, 17, 17, 17, 14 } },
    { 'P', { 30, 17, 17, 30, 16, 16, 16 } }, { 'R', { 30, 17, 17, 30, 20, 18, 17 } },
    { 'U', { 17, 17, 17, 17, 17, 17, 14 } }, { 'V', { 17, 17, 17, 17, 17, 10, 4 } },
    { 'W', { 17, 17, 17, 21, 21, 27, 17 } }, { 'X', { 17, 17, 10, 4, 10, 17, 17 } },
    { 'Y', { 17, 17, 10, 4, 4, 4, 4 } } };

/* Textures are swizzled, as a title's are. */
static void texel(uint32_t at, uint32_t x, uint32_t y, uint32_t argb)
{
    uint32_t i, n = 0;
    for (i = 0; i < 8; i++)
        n |= ((x >> i) & 1u) << (2 * i) | ((y >> i) & 1u) << (2 * i + 1);
    memcpy(guest(at + 4 * n), &argb, 4);
}

static void text(uint32_t at, uint32_t x, uint32_t y, uint32_t size, const char *s, uint32_t argb)
{
    uint32_t i, r, c;

    for (; *s; s++, x += 6 * size)
        for (i = 0; i < sizeof k_font / sizeof k_font[0]; i++)
            if (k_font[i].c == *s)
                for (r = 0; r < 7 * size; r++)
                    for (c = 0; c < 5 * size; c++)
                        if (k_font[i].row[r / size] >> (4 - c / size) & 1)
                            texel(at, x + c, y + r, argb);
}

static void textures(void)
{
    uint32_t x, y;

    for (y = 0; y < 128; y++)
        for (x = 0; x < 128; x++) {
            int edge = x < 5 || y < 5 || x > 122 || y > 122;
            texel(BOARD_AT, x, y, ((x / 16 + y / 16) & 1) ? 0xFF4060A0u : 0xFF182038u);
            texel(LABEL_AT, x, y, edge ? 0xFFFFFFFFu : ((x / 8 + y / 8) & 1) ? 0xFFB0B0B0u : 0xFF909090u);
        }
    text(LABEL_AT, 13, 53, 3, "VULKAN", 0xFF101010u);
    for (y = 0; y < 256; y++)
        for (x = 0; x < 256; x++)
            texel(BANNER_AT, x, y, 0);
    text(BANNER_AT, 8, 4, 4, "XBOXRECOMP", 0xFFFFFFFFu);
    text(BANNER_AT, 39, 42, 2, "DRAWN BY VULKAN", 0xFF80D0FFu);
}

static void texture(uint32_t at, uint32_t log2, int clamp)
{
    m(0x1E70, 1);                                  /* stage 0: a 2D texture */
    m(0x0288, 0x08040000u);                        /* texture times diffuse */
    m(0x028C, 0x18u << 8);                         /* alpha: the texture's */
    m(0x1B00, at);
    m(0x1B04, 0x06u << 8 | 1u << 16 | log2 << 20 | log2 << 24 | 2u << 4);
    m(0x1B08, clamp ? 3u | 3u << 8 : 1u | 1u << 8);
    m(0x1B10, 0);
    m(0x1B14, 2u << 24 | 2u << 16);
    m(0x1B0C, 1u << 30);
}

static void plain(void)                            /* the diffuse colour alone */
{
    m(0x1E70, 0);
    m(0x0288, 4u);
    m(0x028C, 0x14u << 8);
}

/* ---- geometry ------------------------------------------------------------ */

typedef struct { float p[3]; uint32_t argb; float t[4]; } Vertex;
static Vertex s_v[MAX_VERTS];
static uint32_t s_n;

static void put(float x, float y, float z, uint32_t argb, float u, float v)
{
    Vertex *a = &s_v[s_n++];
    a->p[0] = x; a->p[1] = y; a->p[2] = z;
    a->argb = argb;
    a->t[0] = u; a->t[1] = v; a->t[2] = 0; a->t[3] = 1;
}

static void quad(const float p[4][3], const uint32_t argb[4], float u, float v)
{
    static const int k[6] = { 0, 1, 2, 0, 2, 3 };
    int i;
    for (i = 0; i < 6; i++)
        put(p[k[i]][0], p[k[i]][1], p[k[i]][2], argb[k[i]],
            k[i] == 1 || k[i] == 2 ? u : 0, k[i] >= 2 ? v : 0);
}

static void submit(void)
{
    uint32_t first;

    memcpy(guest(VERT_AT), s_v, s_n * sizeof s_v[0]);
    for (first = 0; first < s_n; first += 255) {   /* 255 is 85 triangles */
        uint32_t n = s_n - first < 255 ? s_n - first : 255;
        m(0x17FC, 5);
        m(0x1810, (n - 1) << 24 | first);
        m(0x17FC, 0);
    }
    s_n = 0;
}

static uint32_t shade(uint32_t rgb, float k, uint32_t a)
{
    float l = k < 0 ? 0 : k > 1 ? 1 : k;
    return a << 24 | (uint32_t)((rgb >> 16 & 255) * l) << 16
         | (uint32_t)((rgb >> 8 & 255) * l) << 8 | (uint32_t)((rgb & 255) * l);
}

/* A cube turned about two axes, each side lit by how it faces the light. */
static void cube(float cx, float cy, float cz, float r, float ya, float xa, uint32_t rgb)
{
    static const float side[6][4][3] = {
        { {-1, 1,-1}, { 1, 1,-1}, { 1,-1,-1}, {-1,-1,-1} }, { { 1, 1, 1}, {-1, 1, 1}, {-1,-1, 1}, { 1,-1, 1} },
        { {-1, 1, 1}, {-1, 1,-1}, {-1,-1,-1}, {-1,-1, 1} }, { { 1, 1,-1}, { 1, 1, 1}, { 1,-1, 1}, { 1,-1,-1} },
        { {-1, 1, 1}, { 1, 1, 1}, { 1, 1,-1}, {-1, 1,-1} }, { {-1,-1,-1}, { 1,-1,-1}, { 1,-1, 1}, {-1,-1, 1} } };
    static const uint32_t tint[6] = { 0xFF8060, 0x60FF90, 0x60A0FF, 0xFFE060, 0xE080FF, 0x60F0F0 };
    float sy = sinf(ya), co = cosf(ya), sx = sinf(xa), cx2 = cosf(xa);
    int f, i;

    for (f = 0; f < 6; f++) {
        float p[4][3], n[3] = { 0, 0, 0 }, light;
        uint32_t c[4];
        for (i = 0; i < 4; i++) {
            float x = side[f][i][0], y = side[f][i][1], z = side[f][i][2];
            float x1 = x * co + z * sy, z1 = z * co - x * sy;
            float y1 = y * cx2 - z1 * sx, z2 = z1 * cx2 + y * sx;
            n[0] += x1 / 4; n[1] += y1 / 4; n[2] += z2 / 4;
            p[i][0] = cx + r * x1; p[i][1] = cy + r * y1; p[i][2] = cz + r * z2;
        }
        light = 0.35f + 0.75f * (-0.35f * n[0] + 0.65f * n[1] - 0.67f * n[2] > 0
                                 ? -0.35f * n[0] + 0.65f * n[1] - 0.67f * n[2] : 0);
        for (i = 0; i < 4; i++)
            c[i] = shade(rgb ? rgb : tint[f], light, 255);
        quad((const float (*)[3])p, c, 1, 1);
    }
}

static void matrix(const float k[16])
{
    uint32_t i;
    for (i = 0; i < 16; i++)
        mf(0x0680 + 4 * i, k[i]);
}

static void pixels(void)                           /* positions are pixels */
{
    static const float k[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1 };
    matrix(k);
    m(0x030C, 0); m(0x035C, 0);
}

static void perspective(void)                      /* x right, y up, z away, from 0, 0, 0 */
{
    const float n = 0.5f, f = 60, d = 16777215.0f, s = 480;
    const float k[16] = { s, 0, W / 2.0f, 0,  0, -s, H / 2.0f, 0,
                          0, 0, d * f / (f - n), -d * f * n / (f - n),  0, 0, 1, 0 };
    matrix(k);
    m(0x030C, 1); m(0x0354, 0x203); m(0x035C, 1);
}

static void frame(uint32_t i)
{
    const float t = (float)i / 60.0f;
    const uint32_t sky[4] = { 0xFF0A1030u, 0xFF0A1030u, 0xFF6A3A70u, 0xFF6A3A70u };
    const uint32_t ground[4] = { 0xFF505050u, 0xFF505050u, 0xFFFFFFFFu, 0xFFFFFFFFu };
    const uint32_t white[4] = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };
    const float back[4][3] = { {0, 0, 0}, {W, 0, 0}, {W, H, 0}, {0, H, 0} };
    const float floor_[4][3] = { {-30, -2.1f, 50}, {30, -2.1f, 50}, {30, -2.1f, 1}, {-30, -2.1f, 1} };
    const float top[4][3] = { {192, 14, 0}, {448, 14, 0}, {448, 270, 0}, {192, 270, 0} };
    int k;

    m(0x0210, FRAME_AT(i & 1));
    m(0x1D8C, 0xFFFFFF00u); m(0x1D90, 0xFF000000u); m(0x1D94, 0xF3);

    pixels(); plain();
    quad(back, sky, 0, 0); submit();

    perspective();
    texture(BOARD_AT, 7, 0);
    quad(floor_, ground, 15, 12); submit();
    texture(LABEL_AT, 7, 1);
    cube(0, 0.1f, 6.5f, 1.25f, t * 0.9f, 0.45f + 0.3f * sinf(t * 0.7f), 0);
    submit();
    plain();
    for (k = 0; k < 8; k++) {
        static const uint32_t rgb[4] = { 0xFF5050, 0x50E070, 0x5090FF, 0xFFC040 };
        float a = t * 0.8f + (float)k * 0.785398f;
        cube(3.1f * cosf(a), -0.2f + 0.5f * sinf(2 * a + t), 6.5f + 2.6f * sinf(a), 0.26f,
             t * 2 + (float)k, t * 1.5f, rgb[k & 3]);
    }
    submit();

    /* Light that adds to what is behind it: reads the depth, does not write it. */
    m(0x0304, 1); m(0x0344, 0x302); m(0x0348, 1); m(0x0350, 0x8006); m(0x035C, 0);
    for (k = 0; k < 5; k++) {
        float a = -t * 0.6f + (float)k * 1.256637f, x = 2.2f * cosf(a), z = 6.5f + 2.2f * sinf(a);
        float y = 1.5f + 0.3f * sinf(t * 2 + (float)k), r = 0.5f;
        int j;
        for (j = 0; j < 16; j++) {
            float b = (float)j * 0.392699f, c = b + 0.392699f;
            put(x, y, z, 0xC060B0FFu, 0, 0);
            put(x + r * cosf(b), y + r * sinf(b), z, 0x0060B0FFu, 0, 0);
            put(x + r * cosf(c), y + r * sinf(c), z, 0x0060B0FFu, 0, 0);
        }
    }
    submit();

    pixels();
    m(0x0344, 0x302); m(0x0348, 0x303);
    texture(BANNER_AT, 8, 1);
    quad(top, white, 1, 1); submit();
    m(0x0304, 0);
    m(0x0130, 0);                                  /* FLIP_STALL: show it */
}

static void state(void)
{
    m(0x0200, W << 16); m(0x0204, H << 16);
    m(0x0208, 0x0028);                             /* linear A8R8G8B8, Z24S8 */
    m(0x020C, (W * 4) << 16 | W * 4);
    m(0x0214, ZETA_AT);
    m(0x1E94, 0);                                  /* fixed function */
    m(0x1720, VERT_AT);      m(0x1760, 2 | 3 << 4 | (uint32_t)sizeof(Vertex) << 8);
    m(0x172C, VERT_AT + 12); m(0x176C, 0 | 4 << 4 | (uint32_t)sizeof(Vertex) << 8);
    m(0x1744, VERT_AT + 16); m(0x1784, 2 | 4 << 4 | (uint32_t)sizeof(Vertex) << 8);
    m(0x1E60, 0);
    m(0x0358, 0x01010101u);
    mf(0x0394, 0); mf(0x0398, 16777215.0f);
}

static int write_bmp(const char *path, uint32_t va)
{
    uint8_t h[54] = { 'B', 'M' };
    uint32_t total = 54 + W * H * 3, head = 54, size = 40, w = W, t = H, y, x;
    FILE *f = fopen(path, "wb");

    if (!f)
        return 0;
    memcpy(h + 2, &total, 4); memcpy(h + 10, &head, 4); memcpy(h + 14, &size, 4);
    memcpy(h + 18, &w, 4); memcpy(h + 22, &t, 4); h[26] = 1; h[28] = 24;
    fwrite(h, 1, 54, f);
    for (y = H; y-- > 0;)
        for (x = 0; x < W; x++)
            fwrite(guest(va + 4 * (y * W + x)), 1, 3, f);
    return fclose(f) == 0;
}

static int scene(void)
{
    uint16_t title[48] = { 0 };
    char name[48];
    uint32_t i;

    xbox_FramebufferWindowStart();
    if (gpu_vulkan_backend_start() != GPU_VULKAN_ON) {
        fprintf(stderr, "Vulkan could not start on this PC; the reason is above.\n");
        return 1;
    }
    snprintf(name, sizeof name, "Vulkan: %s", gpu_vulkan_device_name());
    for (i = 0; name[i]; i++)
        title[i] = (uint8_t)name[i];
    xbox_FramebufferWindowSetTitle(title, 47);
#ifdef _WIN32
    timeBeginPeriod(1);                            /* or a sleep of 15 ms takes two ticks, 31 */
#endif
    textures();
    state();
    for (i = 0; !s_frames || i < (uint32_t)s_frames; i++) {
        frame(i);
        sleep_ms(15);                              /* about 60 a second */
    }
    if (s_picture && !write_bmp(s_picture, FRAME_AT((i - 1) & 1)))
        return 1;
    return 0;
}

static void set_env(const char *name, const char *value)
{
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

int main(int argc, char **argv)
{
    FILE *f = fopen(TEST_XBE, "rb");
    static uint8_t xbe[1 << 20];
    size_t n = f ? fread(xbe, 1, sizeof xbe, f) : 0;

    if (f)
        fclose(f);
    s_frames = argc > 1 ? atoi(argv[1]) : 0;
    s_picture = argc > 2 ? argv[2] : NULL;
    set_env("RECOMP_GPU_BACKEND", "vulkan");
    set_env("RECOMP_FB_WINDOW", "1");
    /* The SDK's memory, laid out for the small made-up XBE of its own tests. */
    if (!n || !xbox_MemoryLayoutInit(xbe, n)) {
        fprintf(stderr, "cannot lay out memory for %s\n", TEST_XBE);
        return 1;
    }
#ifdef _WIN32
    return scene();
#else
    return xbox_HostWindowMain(scene);
#endif
}
