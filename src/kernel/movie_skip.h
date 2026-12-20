/*
 * RECOMP_SKIP_MOVIES: the switch's value, and the hold-A skip.
 *
 *   RECOMP_SKIP_MOVIES=1             every movie file opens as "not found"
 *   RECOMP_SKIP_MOVIES=.xmv,.bik     only these extensions are "not found"
 *   RECOMP_SKIP_MOVIES=hold          movies play; holding A for 1 s ends the
 *                                    one playing
 *   RECOMP_SKIP_MOVIES=hold:<ms>     the same, with a hold of <ms>
 *
 * A held skip ends the movie the way a movie ends: its file reads return end
 * of file from then on. A press that was already down when the movie opened
 * (the A that started it) does not count: A has to be let go first.
 *
 * Only a movie that is the show ends: one playing behind a menu does not.
 * A menu redraws when A selects something, a cutscene goes on as it was, so a
 * hold during which the frames' draw counts spread (movie_hold_reacted) is
 * dropped, and A has to be let go and held again. Once a hold has lasted
 * a while over a steady picture (movie_notice_due) the window shows a notice
 * with a bar that fills over the hold, then "Movie skipped".
 *
 * Header-only so tests/kernel_skip_movies drives it with a fake clock.
 */
#ifndef XBOXRECOMP_MOVIE_SKIP_H
#define XBOXRECOMP_MOVIE_SKIP_H

#include <stdint.h>

#include <ctype.h>
#include <stdlib.h>

#define MOVIE_SKIP_OFF      0
#define MOVIE_SKIP_MISSING  1   /* the file is "not found" */
#define MOVIE_SKIP_HOLD     2   /* plays; held A ends it */

#define MOVIE_SKIP_EXTS     ".xmv,.bik,.sfd,.wmv"
#define MOVIE_HOLD_MS       1000u
#define MOVIE_HOLD_MS_MIN   100u
#define MOVIE_HOLD_MS_MAX   60000u

/* The mode for a RECOMP_SKIP_MOVIES value; *exts gets the extension list and
 * *hold_ms the hold time (MOVIE_HOLD_MS unless hold:<ms> names one, kept to
 * MOVIE_HOLD_MS_MIN..MOVIE_HOLD_MS_MAX). */
static inline int movie_skip_mode(const char *e, const char **exts,
                                  unsigned *hold_ms)
{
    *exts = MOVIE_SKIP_EXTS;
    *hold_ms = MOVIE_HOLD_MS;
    if (!e || !*e || *e == '0')
        return MOVIE_SKIP_OFF;
    if (*e == '.') {
        *exts = e;
        return MOVIE_SKIP_MISSING;
    }
    if (tolower((unsigned char)e[0]) == 'h' && tolower((unsigned char)e[1]) == 'o'
            && tolower((unsigned char)e[2]) == 'l' && tolower((unsigned char)e[3]) == 'd'
            && (e[4] == 0 || e[4] == ':')) {
        if (e[4] == ':') {
            unsigned long ms = strtoul(e + 5, NULL, 10);
            if (ms < MOVIE_HOLD_MS_MIN) ms = MOVIE_HOLD_MS_MIN;
            if (ms > MOVIE_HOLD_MS_MAX) ms = MOVIE_HOLD_MS_MAX;
            *hold_ms = (unsigned)ms;
        }
        return MOVIE_SKIP_HOLD;
    }
    return MOVIE_SKIP_MISSING;
}

/* One open movie's hold. */
typedef struct MovieHold {
    int       armed;     /* A has been up since the movie opened */
    long long down_ms;   /* when the hold under way began; -1: A is up */
    int       fired;     /* the movie is ended */
} MovieHold;

static inline void movie_hold_start(MovieHold *m)
{
    m->armed = 0;
    m->down_ms = -1;
    m->fired = 0;
}

/* The picture changed while A was held: over the frames that finished since
 * just before the press, the most draws in a frame exceed the fewest by more
 * than 4 plus a quarter of the fewest, or the most vertices exceed the fewest
 * by more than 4 plus 1/32 of the fewest. One title's movies drew 2 a frame
 * and 15, steady to the draw; its menu over a background movie drew 17-18
 * at rest and 26-108 as A changed it, but a screen that A replaced with
 * another of the same draws went by unseen: its text, and so its vertices,
 * changed. No frames (no executor, or none yet) is no answer, and the hold
 * counts as before. lo_hi as nv2a_frame_draws_since gives it: draws fewest
 * and most, then vertices fewest and most. */
static inline int movie_hold_reacted(unsigned frames, const uint32_t lo_hi[4])
{
    if (frames < 2)
        return 0;
    return lo_hi[1] - lo_hi[0] > 4 + lo_hi[0] / 4
        || lo_hi[3] - lo_hi[2] > 4 + lo_hi[2] / 32;
}

/* The notice shows only once a hold is a third of the way in (50-500 ms)
 * and, when the executor is drawing, two frames have finished since the
 * press: a menu answers A within a few frames, so its hold is dropped
 * (movie_hold_reacted) before anything shows. A tap never shows it. */
#define MOVIE_NOTICE_FRAMES 2u

static inline unsigned movie_notice_delay_ms(unsigned hold_ms)
{
    unsigned d = hold_ms / 3;
    return d < 50 ? 50 : d > 500 ? 500 : d;
}

/* Time to show the hold's notice: a hold under way, not ended, held
 * movie_notice_delay_ms, and `frames` (finished since the press) either
 * none at all (nothing draws, so only the time counts) or enough to have
 * seen a menu answer. */
static inline int movie_notice_due(const MovieHold *m, long long now_ms,
                                   unsigned hold_ms, unsigned frames)
{
    if (m->fired || m->down_ms < 0)
        return 0;
    if (now_ms - m->down_ms < (long long)movie_notice_delay_ms(hold_ms))
        return 0;
    return frames == 0 || frames >= MOVIE_NOTICE_FRAMES;
}

/* Drop the hold under way: A has to be let go and held again. */
static inline void movie_hold_cancel(MovieHold *m)
{
    m->armed = 0;
    m->down_ms = -1;
}

/* Feed one look at A (down or not) at now_ms. Returns nonzero once A has
 * been held for hold_ms after being let go, and from then on. */
static inline int movie_hold_step(MovieHold *m, int a_down, long long now_ms,
                                  unsigned hold_ms)
{
    if (m->fired)
        return 1;
    if (!a_down) {
        m->armed = 1;
        m->down_ms = -1;
        return 0;
    }
    if (!m->armed)
        return 0;
    if (m->down_ms < 0) {
        m->down_ms = now_ms;
        return 0;
    }
    if (now_ms - m->down_ms >= (long long)hold_ms)
        m->fired = 1;
    return m->fired;
}

#endif /* XBOXRECOMP_MOVIE_SKIP_H */
