/*
 * osd.c - one short notice drawn over the presented frame (osd.h).
 */
#include "osd.h"
#include "platform/host_time.h"

#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include "platform/win32_compat.h"
#endif

/* 5x7 glyphs, one byte a row (bit 4 is the left column), for ASCII 32-95.
 * Lower case is drawn as upper case. */
static const uint8_t s_font[64][7] = {
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, /* space */
    { 0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04 }, /* ! */
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, /* " */
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, /* # */
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, /* $ */
    { 0x18, 0x19, 0x02, 0x04, 0x08, 0x13, 0x03 }, /* % */
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, /* & */
    { 0x0C, 0x04, 0x08, 0x00, 0x00, 0x00, 0x00 }, /* quote */
    { 0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02 }, /* ( */
    { 0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08 }, /* ) */
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, /* * */
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, /* + */
    { 0x00, 0x00, 0x00, 0x00, 0x0C, 0x04, 0x08 }, /* , */
    { 0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00 }, /* - */
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C }, /* . */
    { 0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x00 }, /* / */
    { 0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E }, /* 0 */
    { 0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E }, /* 1 */
    { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F }, /* 2 */
    { 0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E }, /* 3 */
    { 0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02 }, /* 4 */
    { 0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E }, /* 5 */
    { 0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E }, /* 6 */
    { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 }, /* 7 */
    { 0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E }, /* 8 */
    { 0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C }, /* 9 */
    { 0x00, 0x0C, 0x0C, 0x00, 0x0C, 0x0C, 0x00 }, /* : */
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, /* ; */
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, /* < */
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, /* = */
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, /* > */
    { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x00, 0x04 }, /* ? */
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, /* @ */
    { 0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 }, /* A */
    { 0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E }, /* B */
    { 0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E }, /* C */
    { 0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E }, /* D */
    { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F }, /* E */
    { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10 }, /* F */
    { 0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F }, /* G */
    { 0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 }, /* H */
    { 0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E }, /* I */
    { 0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C }, /* J */
    { 0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11 }, /* K */
    { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F }, /* L */
    { 0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11 }, /* M */
    { 0x11, 0x11, 0x19, 0x15, 0x13, 0x11, 0x11 }, /* N */
    { 0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E }, /* O */
    { 0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10 }, /* P */
    { 0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D }, /* Q */
    { 0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11 }, /* R */
    { 0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E }, /* S */
    { 0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04 }, /* T */
    { 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E }, /* U */
    { 0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04 }, /* V */
    { 0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0A }, /* W */
    { 0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11 }, /* X */
    { 0x11, 0x11, 0x11, 0x0A, 0x04, 0x04, 0x04 }, /* Y */
    { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F }, /* Z */
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, /* [ */
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, /* backslash */
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, /* ] */
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, /* ^ */
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 }, /* _ */
};

static struct {
    char     text[OSD_TEXT_MAX];
    uint64_t start_ms;
    unsigned show_ms;
    int      bar;
    int      on;
} s_osd;
static volatile LONG s_osd_lock;

static void osd_lock(void)
{
    while (InterlockedCompareExchange(&s_osd_lock, 1, 0) != 0)
        SwitchToThread();
}

static void osd_unlock(void)
{
    InterlockedExchange(&s_osd_lock, 0);
}

void osd_show(const char *text, uint64_t now_ms, unsigned show_ms, int bar)
{
    size_t i;

    osd_lock();
    for (i = 0; text && text[i] && i + 1 < sizeof s_osd.text; i++)
        s_osd.text[i] = text[i];
    s_osd.text[i] = 0;
    s_osd.start_ms = now_ms;
    s_osd.show_ms = show_ms;
    s_osd.bar = bar;
    s_osd.on = 1;
    osd_unlock();
}

void osd_clear(void)
{
    osd_lock();
    s_osd.on = 0;
    osd_unlock();
}

/* A copy of the notice, and its opacity at now_ms in 0..256 (0: not up). */
static unsigned osd_take(uint64_t now_ms, char *text, unsigned size,
                         unsigned *bar_fill256, int *bar)
{
    unsigned alpha = 0;
    uint64_t end, age;

    osd_lock();
    if (s_osd.on && now_ms >= s_osd.start_ms) {
        age = now_ms - s_osd.start_ms;
        end = (uint64_t)s_osd.show_ms + (s_osd.bar ? OSD_BAR_LINGER : 0);
        if (age < end) {
            alpha = 256;
            if (!s_osd.bar && end - age < OSD_FADE_MS)
                alpha = (unsigned)((end - age) * 256 / OSD_FADE_MS);
            if (text && size) {
                strncpy(text, s_osd.text, size - 1);
                text[size - 1] = 0;
            }
            *bar = s_osd.bar;
            *bar_fill256 = s_osd.show_ms && age < s_osd.show_ms
                         ? (unsigned)(age * 256 / s_osd.show_ms) : 256;
        } else {
            s_osd.on = 0;
        }
    }
    osd_unlock();
    return alpha;
}

int osd_active(uint64_t now_ms, char *text, unsigned text_size)
{
    unsigned fill;
    int bar;
    if (text && text_size)
        text[0] = 0;
    return osd_take(now_ms, text, text_size, &fill, &bar) != 0;
}

/* Blend colour (r, g, b) over the pixel at (x, y) with opacity a (0..256). */
static void put(uint8_t *row0, unsigned pitch, int bpp, unsigned x, unsigned y,
                unsigned r, unsigned g, unsigned b, unsigned a)
{
    uint8_t *row = row0 + (size_t)y * pitch;
    unsigned pr, pg, pb;

    if (bpp == 4) {
        uint32_t *p = (uint32_t *)row + x;
        pr = (*p >> 16) & 0xFF; pg = (*p >> 8) & 0xFF; pb = *p & 0xFF;
        pr = (pr * (256 - a) + r * a) >> 8;
        pg = (pg * (256 - a) + g * a) >> 8;
        pb = (pb * (256 - a) + b * a) >> 8;
        *p = (*p & 0xFF000000u) | (pr << 16) | (pg << 8) | pb;
    } else {
        uint16_t *p = (uint16_t *)row + x;
        pr = ((*p >> 11) & 0x1F) * 255 / 31;
        pg = ((*p >> 5) & 0x3F) * 255 / 63;
        pb = (*p & 0x1F) * 255 / 31;
        pr = (pr * (256 - a) + r * a) >> 8;
        pg = (pg * (256 - a) + g * a) >> 8;
        pb = (pb * (256 - a) + b * a) >> 8;
        *p = (uint16_t)(((pr * 31 / 255) << 11) | ((pg * 63 / 255) << 5)
                        | (pb * 31 / 255));
    }
}

static void fill(uint8_t *px, unsigned pitch, int bpp, unsigned w, unsigned h,
                 int x0, int y0, int x1, int y1,
                 unsigned r, unsigned g, unsigned b, unsigned a)
{
    int x, y;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int)w) x1 = (int)w;
    if (y1 > (int)h) y1 = (int)h;
    for (y = y0; y < y1; y++)
        for (x = x0; x < x1; x++)
            put(px, pitch, bpp, (unsigned)x, (unsigned)y, r, g, b, a);
}

static const uint8_t *glyph(char c)
{
    unsigned char u = (unsigned char)c;
    if (u >= 'a' && u <= 'z')
        u = (unsigned char)(u - 'a' + 'A');
    if (u < 32 || u > 95)
        u = ' ';
    return s_font[u - 32];
}

int osd_draw(void *pixels, unsigned w, unsigned h, unsigned pitch, int bpp,
             uint64_t now_ms)
{
    char text[OSD_TEXT_MAX];
    unsigned fill256 = 0, alpha, n, s, cw, ch, pad, tw, bw, bh, i, gx, gy;
    int bar = 0, x0, y0;
    uint8_t *px = (uint8_t *)pixels;

    if (!pixels || !w || !h || (bpp != 2 && bpp != 4) || pitch < w * (unsigned)bpp)
        return 0;
    alpha = osd_take(now_ms, text, sizeof text, &fill256, &bar);
    if (!alpha)
        return 0;
    n = (unsigned)strlen(text);
    /* Glyph pixels at a size that reads on the frame: 2 on a 480-line one. */
    s = h / 240u;
    if (s < 1) s = 1;
    cw = 6 * s;                  /* 5 columns and a gap */
    ch = 7 * s;
    pad = 4 * s;
    while (n && n * cw - s + 2 * pad > w)
        n--;                     /* what does not fit is left off */
    tw = n ? n * cw - s : 0;
    bw = tw + 2 * pad;
    bh = ch + 2 * pad + (bar ? 3 * s : 0);
    if (bw > w || bh > h)
        return 0;
    x0 = (int)((w - bw) / 2);
    y0 = (int)(h - bh - h / 10);
    fill(px, pitch, bpp, w, h, x0, y0, x0 + (int)bw, y0 + (int)bh,
         0, 0, 0, alpha * 180 / 256);
    for (i = 0; i < n; i++) {
        const uint8_t *g = glyph(text[i]);
        for (gy = 0; gy < 7; gy++)
            for (gx = 0; gx < 5; gx++)
                if (g[gy] & (0x10u >> gx)) {
                    int x = x0 + (int)(pad + i * cw + gx * s);
                    int y = y0 + (int)(pad + gy * s);
                    fill(px, pitch, bpp, w, h, x, y, x + (int)s, y + (int)s,
                         255, 255, 255, alpha);
                }
    }
    if (bar) {
        int by = y0 + (int)(pad + ch + s);
        int bx = x0 + (int)pad;
        int full = (int)(tw * fill256 / 256);
        fill(px, pitch, bpp, w, h, bx, by, bx + (int)tw, by + (int)(2 * s),
             96, 96, 96, alpha);
        fill(px, pitch, bpp, w, h, bx, by, bx + full, by + (int)(2 * s),
             255, 255, 255, alpha);
    }
    return 1;
}

uint64_t xbox_OsdNowMs(void)
{
    return xbox_HostNowNs() / 1000000u;
}

void xbox_OsdNotice(const char *text, unsigned show_ms)
{
    osd_show(text, xbox_OsdNowMs(), show_ms, 0);
}

void xbox_OsdBar(const char *text, unsigned fill_ms)
{
    osd_show(text, xbox_OsdNowMs(), fill_ms, 1);
}

void xbox_OsdClear(void)
{
    osd_clear();
}
