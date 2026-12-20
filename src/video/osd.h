/*
 * osd.h - one short notice drawn over the presented frame.
 *
 * The runtime has things to tell a player that the title does not show: a
 * movie skipped by holding A (RECOMP_SKIP_MOVIES=hold), for one. A notice is
 * a line of text in a dark box near the bottom of the picture, optionally
 * with a bar that fills over a time (a hold under way). It is drawn into the
 * window's copy of the frame just before it is shown, so the guest's memory,
 * the frame dumps the executor writes, and the title never see it.
 *
 * One notice at a time: a new one replaces the last. Any thread may set or
 * clear it; the window thread draws it. Text is upper-cased; letters, digits,
 * space and . : - ! ? / % ( ) ' , are drawn, anything else as a space.
 * Portable (tests/video_osd); times are milliseconds on the caller's clock,
 * and the xbox_Osd* wrappers use the host's monotonic clock.
 */
#ifndef XBOXRECOMP_OSD_H
#define XBOXRECOMP_OSD_H

#include <stdint.h>

#define OSD_TEXT_MAX   48
#define OSD_FADE_MS    250u   /* a timed notice fades out over its last 250 ms */
#define OSD_BAR_LINGER 2000u  /* a bar left full this long is taken down */

/* Show text from now_ms for show_ms. With bar set, a bar under the text
 * fills over show_ms; the notice then stays, full, until it is replaced or
 * cleared (or OSD_BAR_LINGER passes). */
void osd_show(const char *text, uint64_t now_ms, unsigned show_ms, int bar);
void osd_clear(void);

/* Nonzero while a notice is up at now_ms; its text into text (if given). */
int osd_active(uint64_t now_ms, char *text, unsigned text_size);

/* Draw the notice into a w x h frame of 32-bit XRGB (bpp 4) or R5G6B5
 * (bpp 2) pixels, pitch bytes per row. Returns nonzero if it drew. */
int osd_draw(void *pixels, unsigned w, unsigned h, unsigned pitch, int bpp,
             uint64_t now_ms);

/* The same, on the host's monotonic clock. */
uint64_t xbox_OsdNowMs(void);
void     xbox_OsdNotice(const char *text, unsigned show_ms);
void     xbox_OsdBar(const char *text, unsigned fill_ms);
void     xbox_OsdClear(void);

#endif /* XBOXRECOMP_OSD_H */
