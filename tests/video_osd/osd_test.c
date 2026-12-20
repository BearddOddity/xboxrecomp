/*
 * osd.c: the runtime's one notice over the presented frame.
 *
 * Draws into plain buffers on a made-up clock and checks what a player would
 * see: nothing when no notice is up; a dark box with the text in white; the
 * glyphs (an "I" lights exactly its 11 cells, an "L" is not mirrored, lower
 * case looks like upper, unknown characters are blank); a timed notice
 * fading over its last 250 ms and gone after; a bar that fills with the time
 * and stays full a while; the 16-bit path; long text cut to fit; padding past
 * a row never written; clear and replace; and arguments it must refuse.
 */
#include "osd.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

static void check(int ok, const char *what, const char *detail)
{
    printf("  %-62s %s", what, ok ? "PASS" : "FAIL");
    if (!ok && detail) printf(" -- %s", detail);
    putchar('\n');
    if (!ok) failures++;
}

enum { W = 640, H = 480, BG = 0x00404040u, MARK = 0xA5000000u };

static uint32_t frame[W * H];

static void clear_frame(void)
{
    unsigned i;
    for (i = 0; i < W * H; i++)
        frame[i] = MARK | BG;           /* top byte must survive the blend */
}

static unsigned count32(uint32_t rgb)
{
    unsigned i, n = 0;
    for (i = 0; i < W * H; i++)
        n += (frame[i] & 0xFFFFFFu) == rgb;
    return n;
}

static unsigned changed32(void)
{
    unsigned i, n = 0;
    for (i = 0; i < W * H; i++)
        n += frame[i] != (MARK | BG);
    return n;
}

static int marks_kept(void)
{
    unsigned i;
    for (i = 0; i < W * H; i++)
        if ((frame[i] & 0xFF000000u) != MARK)
            return 0;
    return 1;
}

/* The box: the bounding rectangle of every changed pixel. */
static void box_of(int *x0, int *y0, int *x1, int *y1)
{
    int x, y;
    *x0 = W; *y0 = H; *x1 = -1; *y1 = -1;
    for (y = 0; y < H; y++)
        for (x = 0; x < W; x++)
            if (frame[y * W + x] != (MARK | BG)) {
                if (x < *x0) *x0 = x;
                if (x > *x1) *x1 = x;
                if (y < *y0) *y0 = y;
                if (y > *y1) *y1 = y;
            }
}

static void nothing_up(void)
{
    char text[OSD_TEXT_MAX];

    osd_clear();
    clear_frame();
    check(!osd_draw(frame, W, H, W * 4, 4, 1000) && changed32() == 0,
          "no notice: nothing drawn", NULL);
    check(!osd_active(1000, text, sizeof text) && text[0] == 0,
          "no notice: not active, no text", NULL);
}

static void timed_notice(void)
{
    char text[OSD_TEXT_MAX], detail[96];
    int x0, y0, x1, y1;
    unsigned box, white, faded_box, faded_white;

    osd_show("Movie skipped", 1000, 1500, 0);
    clear_frame();
    check(!osd_draw(frame, W, H, W * 4, 4, 999) && changed32() == 0,
          "before its start time: nothing drawn", NULL);
    check(osd_active(1000, text, sizeof text) && strcmp(text, "Movie skipped") == 0,
          "active at its start, with its text", text);
    check(osd_draw(frame, W, H, W * 4, 4, 1000), "drawn at its start", NULL);
    box_of(&x0, &y0, &x1, &y1);
    snprintf(detail, sizeof detail, "box %d,%d-%d,%d", x0, y0, x1, y1);
    check(x0 > 0 && x1 < W - 1 && (x0 + x1) / 2 >= W / 2 - 1
          && (x0 + x1) / 2 <= W / 2 && y1 < H - H / 20 && y0 > H / 2,
          "a box centred, in the lower part, clear of the edges", detail);
    box = frame[(y0 + 1) * W + x0 + 1] & 0xFFu;
    white = count32(0xFFFFFFu);
    snprintf(detail, sizeof detail, "box pixel %u, %u white", box, white);
    check(box < 0x20 && white > 100, "the box darkens, the text is white", detail);
    check(marks_kept(), "the top byte of each pixel is left as it was", NULL);

    /* Fading: half way through the last 250 ms, about half as strong. */
    clear_frame();
    osd_draw(frame, W, H, W * 4, 4, 1000 + 1500 - 125);
    faded_box = frame[(y0 + 1) * W + x0 + 1] & 0xFFu;
    faded_white = count32(0xFFFFFFu);
    snprintf(detail, sizeof detail, "box pixel %u (was %u), %u white", faded_box,
             box, faded_white);
    check(faded_box > box + 0x10 && faded_box < 0x40 && faded_white == 0,
          "125 ms before its end it is fading", detail);
    clear_frame();
    check(osd_draw(frame, W, H, W * 4, 4, 2499) && osd_active(2499, NULL, 0),
          "1 ms before its end it is still up", NULL);
    clear_frame();
    check(!osd_draw(frame, W, H, W * 4, 4, 2500) && changed32() == 0
          && !osd_active(2500, NULL, 0), "at its end it is gone", NULL);
}

/* Lit cells of the 5x7 "I": 3 + 5 + 3, at 2x2 pixels on a 480-line frame. */
static void glyphs(void)
{
    char detail[64];
    unsigned n;

    osd_show("I", 0, 1000, 0);
    clear_frame();
    osd_draw(frame, W, H, W * 4, 4, 0);
    n = count32(0xFFFFFFu);
    snprintf(detail, sizeof detail, "%u white pixels", n);
    check(n == 11 * 4, "\"I\" lights its 11 cells, 2x2 each at 480 lines", detail);

    /* "L": the top row lights only the left column, so a mirrored or
     * flipped glyph shows. */
    {
        int x, y, top = -1, left = W, top_right = -1;
        osd_show("L", 0, 1000, 0);
        clear_frame();
        osd_draw(frame, W, H, W * 4, 4, 0);
        for (y = 0; y < H; y++)
            for (x = 0; x < W; x++)
                if ((frame[y * W + x] & 0xFFFFFFu) == 0xFFFFFFu) {
                    if (top < 0) top = y;
                    if (x < left) left = x;
                    if (y == top && x > top_right) top_right = x;
                }
        snprintf(detail, sizeof detail, "top row %d: x %d-%d", top, left, top_right);
        check(top >= 0 && top_right == left + 1 && count32(0xFFFFFFu) == 11 * 4,
              "\"L\": its top row lights only the left column", detail);
    }

    osd_show("i", 0, 1000, 0);
    clear_frame();
    osd_draw(frame, W, H, W * 4, 4, 0);
    check(count32(0xFFFFFFu) == 11 * 4, "lower case is drawn as upper case", NULL);

    osd_show("@#~", 0, 1000, 0);
    clear_frame();
    check(osd_draw(frame, W, H, W * 4, 4, 0) && count32(0xFFFFFFu) == 0
          && changed32() > 0, "unknown characters: the box, no glyphs", NULL);
}

static void bar(void)
{
    char detail[96];
    int x, y, row = -1, x0, y0, x1, y1;
    unsigned half = 0, full = 0, start = 0, grey = 0;

    osd_show("Hold A to skip", 0, 1000, 1);
    clear_frame();
    osd_draw(frame, W, H, W * 4, 4, 1000);          /* full */
    box_of(&x0, &y0, &x1, &y1);
    for (y = y1; y > y0 && row < 0; y--)            /* lowest white row */
        for (x = x0; x <= x1; x++)
            if ((frame[y * W + x] & 0xFFFFFFu) == 0xFFFFFFu) { row = y; break; }
    for (x = 0; x < W && row >= 0; x++)
        full += (frame[row * W + x] & 0xFFFFFFu) == 0xFFFFFFu;

    clear_frame();
    osd_draw(frame, W, H, W * 4, 4, 500);           /* half */
    for (x = 0; x < W && row >= 0; x++) {
        half += (frame[row * W + x] & 0xFFFFFFu) == 0xFFFFFFu;
        grey += (frame[row * W + x] & 0xFFFFFFu) == 0x606060u;
    }
    snprintf(detail, sizeof detail, "row %d: full %u, half %u (+%u grey)",
             row, full, half, grey);
    check(row > 0 && full > 100 && half * 2 >= full - 2 && half * 2 <= full + 2
          && half + grey == full, "the bar is half full half way through", detail);

    clear_frame();
    osd_draw(frame, W, H, W * 4, 4, 0);
    for (x = 0; x < W && row >= 0; x++)
        start += (frame[row * W + x] & 0xFFFFFFu) == 0xFFFFFFu;
    check(start == 0, "...and empty at the start", NULL);

    clear_frame();
    check(osd_draw(frame, W, H, W * 4, 4, 1000 + OSD_BAR_LINGER - 1)
          && (frame[row * W + (x0 + x1) / 2] & 0xFFFFFFu) == 0xFFFFFFu,
          "a full bar stays up, unfaded, until it is cleared", NULL);
    check(!osd_active(1000 + OSD_BAR_LINGER, NULL, 0),
          "...or until it has lingered OSD_BAR_LINGER", NULL);
}

static void rgb565(void)
{
    static uint16_t f16[W * H];
    unsigned i, white = 0, dark = 0;
    char detail[64];

    for (i = 0; i < W * H; i++)
        f16[i] = 0x8410;                 /* mid grey */
    osd_show("I", 0, 1000, 0);
    check(osd_draw(f16, W, H, W * 2, 2, 0), "16-bit frame: drawn", NULL);
    for (i = 0; i < W * H; i++) {
        white += f16[i] == 0xFFFF;
        dark += f16[i] != 0x8410 && f16[i] != 0xFFFF && (f16[i] >> 11) < 0x08;
    }
    snprintf(detail, sizeof detail, "%u white, %u darkened", white, dark);
    check(white == 11 * 4 && dark > 100, "16-bit: the glyph white, the box dark",
          detail);
}

static void long_text(void)
{
    static uint32_t small[100 * 240];
    char text[OSD_TEXT_MAX + 20], got[OSD_TEXT_MAX];
    unsigned i, edge = 0;

    memset(text, 'W', sizeof text - 1);
    text[sizeof text - 1] = 0;
    osd_show(text, 0, 1000, 0);
    osd_active(0, got, sizeof got);
    check(strlen(got) == OSD_TEXT_MAX - 1, "text is kept to OSD_TEXT_MAX - 1", NULL);

    for (i = 0; i < 100 * 240; i++)
        small[i] = BG;
    check(osd_draw(small, 100, 240, 100 * 4, 4, 0), "too long for the frame: drawn",
          NULL);
    for (i = 0; i < 240; i++)
        edge += small[i * 100] != BG || small[i * 100 + 99] != BG;
    check(edge == 0, "...cut to fit, the frame's edges untouched", NULL);
}

static void padded_rows(void)
{
    enum { PW = 320, PH = 240, PITCH = PW * 4 + 64 };
    static uint8_t buf[PITCH * PH];
    unsigned y, x, bad = 0;

    memset(buf, 0x5A, sizeof buf);
    osd_show("Movie skipped", 0, 1000, 0);
    osd_draw(buf, PW, PH, PITCH, 4, 0);
    for (y = 0; y < PH; y++)
        for (x = PW * 4; x < PITCH; x++)
            bad += buf[y * PITCH + x] != 0x5A;
    check(bad == 0, "bytes past each row (pitch > width) never written", NULL);
}

static void clear_and_replace(void)
{
    char text[OSD_TEXT_MAX];

    osd_show("Hold A to skip", 0, 1000, 1);
    osd_show("Movie skipped", 10, 1500, 0);
    check(osd_active(10, text, sizeof text) && strcmp(text, "Movie skipped") == 0,
          "a new notice replaces the last", text);
    osd_clear();
    clear_frame();
    check(!osd_active(10, NULL, 0) && !osd_draw(frame, W, H, W * 4, 4, 10)
          && changed32() == 0, "cleared: gone at once", NULL);

    xbox_OsdNotice("Movie skipped", 1000);
    check(osd_active(xbox_OsdNowMs(), NULL, 0), "xbox_OsdNotice: up on the host clock",
          NULL);
    xbox_OsdClear();
    check(!osd_active(xbox_OsdNowMs(), NULL, 0), "xbox_OsdClear: gone", NULL);
}

static void refused(void)
{
    static uint32_t tiny[64 * 8];
    unsigned i, n = 0;

    osd_show("Movie skipped", 0, 1000, 0);
    clear_frame();
    check(!osd_draw(NULL, W, H, W * 4, 4, 0), "no pixels: refused", NULL);
    check(!osd_draw(frame, W, H, W * 4, 3, 0) && changed32() == 0,
          "24-bit: refused", NULL);
    check(!osd_draw(frame, W, H, W * 4 - 4, 4, 0) && changed32() == 0,
          "pitch shorter than a row: refused", NULL);
    for (i = 0; i < 64 * 8; i++)
        tiny[i] = BG;
    osd_draw(tiny, 64, 8, 64 * 4, 4, 0);
    for (i = 0; i < 64 * 8; i++)
        n += tiny[i] != BG;
    check(n == 0, "a frame too small for the box: left alone", NULL);
    osd_clear();
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    nothing_up();
    timed_notice();
    glyphs();
    bar();
    rgb565();
    long_text();
    padded_rows();
    clear_and_replace();
    refused();
    printf("\n%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
