/*
 * RECOMP_SKIP_MOVIES=hold: a movie plays, and holding A ends it.
 *
 * First the rule itself (movie_skip.h) on a made-up clock: the value forms,
 * the hold time, and that a press already down when the movie opened does
 * not count. Then the real path, through the thunk table against a host
 * folder standing in for the disc, with A supplied by xbox_MovieSetPadHook:
 *   - the movie opens and reads like any file
 *   - A held from before the open never ends it
 *   - A let go, then held for the hold time: the next read is end of file
 *   - another file is not touched by the held A
 *   - the movie opened again plays again
 * Last, with no hook: A from RECOMP_PAD_SCRIPT, which goes only into the USB
 * pad report the title reads, ends the movie too.
 *
 * Only a movie that is the show ends. Frames fed to the executor's draw ring
 * (nv2a_frame_draws_note) stand in for the picture: steady draws while A is
 * held (a cutscene) let the hold end the movie; draws that spread (a menu
 * redrawing over its background movie as A selects) drop the hold, and the
 * movie plays on. The notice (osd.h) shows "Hold A to skip" during a hold
 * and "Movie skipped" once it fires.
 */
#include "kernel.h"
#include "movie_skip.h"
#include "osd.h"
#include "platform/host_time.h"
#include "usb_gamepad.h"
#include "xbox_memory_layout.h"   /* RECOMP_TLS */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef void (*recomp_func_t)(void);

extern recomp_func_t recomp_lookup_kernel(uint32_t xbox_va);
extern RECOMP_TLS uint32_t g_eax, g_esp;
extern ptrdiff_t g_xbox_mem_offset;

recomp_func_t recomp_lookup(uint32_t xbox_va);
recomp_func_t recomp_lookup(uint32_t xbox_va) { (void)xbox_va; return NULL; }
recomp_func_t recomp_lookup_manual(uint32_t xbox_va);
recomp_func_t recomp_lookup_manual(uint32_t xbox_va) { (void)xbox_va; return NULL; }

static uint8_t *mem;
static int failures;
static int a_down;

static int fake_a(void) { return a_down; }

static void check(int ok, const char *what, const char *detail)
{
    printf("  %-62s %s", what, ok ? "PASS" : "FAIL");
    if (!ok && detail) printf(" -- %s", detail);
    putchar('\n');
    if (!ok) failures++;
}

/* ---- the rule, on a made-up clock ---------------------------------------- */

static void mode_cases(void)
{
    static const struct { const char *v; int mode; unsigned ms; const char *exts; } c[] = {
        { NULL, MOVIE_SKIP_OFF, MOVIE_HOLD_MS, MOVIE_SKIP_EXTS },
        { "", MOVIE_SKIP_OFF, MOVIE_HOLD_MS, MOVIE_SKIP_EXTS },
        { "0", MOVIE_SKIP_OFF, MOVIE_HOLD_MS, MOVIE_SKIP_EXTS },
        { "1", MOVIE_SKIP_MISSING, MOVIE_HOLD_MS, MOVIE_SKIP_EXTS },
        { ".xmv,.bik", MOVIE_SKIP_MISSING, MOVIE_HOLD_MS, ".xmv,.bik" },
        { "hold", MOVIE_SKIP_HOLD, 1000, MOVIE_SKIP_EXTS },
        { "HOLD", MOVIE_SKIP_HOLD, 1000, MOVIE_SKIP_EXTS },
        { "hold:2000", MOVIE_SKIP_HOLD, 2000, MOVIE_SKIP_EXTS },
        { "hold:5", MOVIE_SKIP_HOLD, MOVIE_HOLD_MS_MIN, MOVIE_SKIP_EXTS },
        { "hold:999999", MOVIE_SKIP_HOLD, MOVIE_HOLD_MS_MAX, MOVIE_SKIP_EXTS },
        { "holdx", MOVIE_SKIP_MISSING, MOVIE_HOLD_MS, MOVIE_SKIP_EXTS },
    };
    char what[96];
    size_t i;

    for (i = 0; i < sizeof c / sizeof c[0]; i++) {
        const char *exts;
        unsigned ms;
        int mode = movie_skip_mode(c[i].v, &exts, &ms);
        snprintf(what, sizeof what, "RECOMP_SKIP_MOVIES=%s", c[i].v ? c[i].v : "(unset)");
        check(mode == c[i].mode && (mode != MOVIE_SKIP_HOLD || ms == c[i].ms)
              && strcmp(exts, c[i].exts) == 0, what, NULL);
    }
}

static void hold_cases(void)
{
    MovieHold m;
    unsigned h = 1000;

    movie_hold_start(&m);
    check(!movie_hold_step(&m, 1, 0, h) && !movie_hold_step(&m, 1, 5000, h),
          "A down since the open (the press that started it): no skip", NULL);
    check(!movie_hold_step(&m, 0, 5100, h), "A let go: no skip", NULL);
    check(!movie_hold_step(&m, 1, 5200, h) && !movie_hold_step(&m, 1, 6199, h),
          "A held 999 ms: no skip yet", NULL);
    check(movie_hold_step(&m, 1, 6200, h), "A held 1000 ms: skip", NULL);
    check(movie_hold_step(&m, 0, 6300, h), "once skipped, the movie stays ended", NULL);

    movie_hold_start(&m);
    movie_hold_step(&m, 0, 0, h);
    movie_hold_step(&m, 1, 100, h);
    movie_hold_step(&m, 0, 900, h);     /* a tap, not a hold */
    movie_hold_step(&m, 1, 1000, h);
    check(!movie_hold_step(&m, 1, 1900, h),
          "a let-go starts the count again", NULL);
    check(movie_hold_step(&m, 1, 2000, h), "...and a full hold after it skips", NULL);
}

/* Draw counts a frame, as the executor saw them: does the rule call it a
 * picture that changed? */
static void reacted_cases(void)
{
    /* {draws fewest, most, vertices fewest, most} over the hold */
    static const struct { unsigned n; uint32_t lh[4]; int changed; const char *what; } r[] = {
        { 60, { 2, 2, 8, 8 }, 0, "full-screen movie, 2 draws and 8 vertices: steady" },
        { 60, { 15, 15, 900, 900 }, 0, "15 draws a frame, steady: steady" },
        { 60, { 17, 18, 2000, 2000 }, 0, "menu at rest, 17-18 draws: steady" },
        { 60, { 15, 22, 900, 900 }, 0, "15-22 draws (within 4 + a quarter): steady" },
        { 60, { 17, 26, 2000, 2000 }, 1, "menu as A selects, 17-26 draws: changed" },
        { 60, { 2, 7, 8, 8 }, 1, "2-7 draws: changed" },
        { 60, { 2, 6, 8, 8 }, 0, "2-6 draws: steady" },
        { 60, { 18, 108, 2000, 9000 }, 1, "18-108 draws: changed" },
        { 60, { 18, 18, 2000, 2400 }, 1,
          "same draws, another screen's text (2000-2400 vertices): changed" },
        { 60, { 18, 18, 2000, 2067 }, 1, "2000-2067 vertices (over 4 + 1/32): changed" },
        { 60, { 18, 18, 2000, 2066 }, 0, "2000-2066 vertices (4 + 1/32 = 66): steady" },
        { 60, { 2, 2, 8, 12 }, 0, "8-12 vertices (within 4): steady" },
        { 60, { 2, 2, 8, 13 }, 1, "8-13 vertices: changed" },
        { 1, { 2, 100, 8, 900 }, 0, "one frame is no answer" },
        { 0, { 0, 0, 0, 0 }, 0, "no frames (no executor) is no answer" },
    };
    size_t k;
    for (k = 0; k < sizeof r / sizeof r[0]; k++)
        check(movie_hold_reacted(r[k].n, r[k].lh) == r[k].changed, r[k].what, NULL);

    check(movie_notice_delay_ms(1000) == 333 && movie_notice_delay_ms(150) == 50
          && movie_notice_delay_ms(100) == 50 && movie_notice_delay_ms(60000) == 500,
          "the notice waits a third of the hold, 50-500 ms", NULL);
    {
        MovieHold m;
        movie_hold_start(&m);
        movie_hold_step(&m, 0, 0, 1000);
        check(!movie_notice_due(&m, 5000, 1000, 0), "A up: no notice", NULL);
        movie_hold_step(&m, 1, 100, 1000);
        check(!movie_notice_due(&m, 432, 1000, 0), "332 ms into a hold: not yet",
              NULL);
        check(movie_notice_due(&m, 433, 1000, 0), "333 ms, nothing drawing: due",
              NULL);
        check(!movie_notice_due(&m, 433, 1000, 1), "...one frame since the press: not yet",
              NULL);
        check(movie_notice_due(&m, 433, 1000, 2), "...two frames: due", NULL);
        movie_hold_step(&m, 1, 1100, 1000);
        check(!movie_notice_due(&m, 1100, 1000, 2), "ended: no hold notice", NULL);
    }
    {
        MovieHold m;
        movie_hold_start(&m);
        check(!movie_notice_due(&m, 5000, 1000, 0),
              "the A that started the movie (never let go): no notice", NULL);
        movie_hold_step(&m, 1, 0, 1000);
        check(!movie_notice_due(&m, 5000, 1000, 0), "...still no notice", NULL);
    }
    {
        MovieHold m;
        movie_hold_start(&m);
        movie_hold_step(&m, 0, 0, 1000);
        movie_hold_step(&m, 1, 100, 1000);
        movie_hold_cancel(&m);
        check(!movie_notice_due(&m, 5000, 1000, 0), "a dropped hold: no notice", NULL);
        check(!movie_hold_step(&m, 1, 5000, 1000),
              "a dropped hold does not fire while A stays down", NULL);
        movie_hold_step(&m, 0, 5100, 1000);
        movie_hold_step(&m, 1, 5200, 1000);
        check(movie_hold_step(&m, 1, 6200, 1000),
              "...let go and held again, it does", NULL);
    }
}

/* Frames finished now, n draws each. */
/* Frames finished now, `draws` draws each, with `verts` vertices (or 60 a
 * draw when 0). */
static void frames_v(int count, uint32_t draws, uint32_t verts)
{
    int i;
    for (i = 0; i < count; i++)
        nv2a_frame_draws_note(xbox_HostNowNs(), draws, verts ? verts : draws * 60);
}

static void frames(int count, uint32_t draws)
{
    frames_v(count, draws, 0);
}

static int notice_is(const char *want)
{
    char text[OSD_TEXT_MAX];
    if (!osd_active(xbox_OsdNowMs(), text, sizeof text))
        return want == NULL;
    return want && strcmp(text, want) == 0;
}

/* ---- the real path -------------------------------------------------------- */

enum {
    THUNK_VA = 0x10000,   /* NtOpenFile, NtReadFile, NtClose */
    STACK_VA = 0x20000,
    NAME_VA  = 0x30000,
    ANSI_VA  = 0x30100,
    OA_VA    = 0x30200,
    IOSB_VA  = 0x30300,
    HANDLE_VA = 0x30400,
    OFF_VA   = 0x30500,
    BUF_VA   = 0x31000,
};

static void call(int slot, const uint32_t *args, int n)
{
    uint32_t *sp = (uint32_t *)(mem + STACK_VA);
    int i;

    sp[0] = 0xBEEF0000u | (uint32_t)slot;
    for (i = 0; i < n; i++)
        sp[1 + i] = args[i];
    g_esp = STACK_VA;
    g_eax = 0xDEADBEEFu;
    recomp_lookup_kernel(*(uint32_t *)(mem + THUNK_VA + 4 * slot))();
}

static uint32_t open_file(const char *name)
{
    char path[128];
    uint32_t args[6] = { HANDLE_VA, 0x80100000u, OA_VA, IOSB_VA, 1, 0x20 };

    snprintf(path, sizeof path, "\\Device\\CdRom0\\%s", name);
    strcpy((char *)mem + NAME_VA, path);
    *(uint16_t *)(mem + ANSI_VA)     = (uint16_t)strlen(path);
    *(uint16_t *)(mem + ANSI_VA + 2) = (uint16_t)strlen(path) + 1;
    *(uint32_t *)(mem + ANSI_VA + 4) = NAME_VA;
    *(uint32_t *)(mem + OA_VA)     = 0;
    *(uint32_t *)(mem + OA_VA + 4) = ANSI_VA;
    *(uint32_t *)(mem + OA_VA + 8) = 0x40;
    call(0, args, 6);
    return g_eax == 0 ? *(uint32_t *)(mem + HANDLE_VA) : 0;
}

#define IOSB_UNTOUCHED 0xFFFFFFFFu     /* what read4 leaves in the block */

/* Reads 4 bytes at offset 0; returns the status, *got the byte count. */
static uint32_t read4(uint32_t h, uint32_t *got)
{
    uint32_t args[8] = { h, 0, 0, 0, IOSB_VA, BUF_VA, 4, OFF_VA };

    memset(mem + OFF_VA, 0, 8);
    memset(mem + BUF_VA, 0, 4);
    *(uint32_t *)(mem + IOSB_VA)     = IOSB_UNTOUCHED;
    *(uint32_t *)(mem + IOSB_VA + 4) = IOSB_UNTOUCHED;
    call(1, args, 8);
    *got = *(uint32_t *)(mem + IOSB_VA + 4);
    return g_eax;
}

/* Whether a read ended: the call returns end of file. NT leaves the status
 * block of a read that fails at once alone, and a runtime may also fill it in
 * ("end of file, 0 bytes"): both are an end, any other block is not. */
static int ended(uint32_t st, uint32_t got)
{
    uint32_t block = *(uint32_t *)(mem + IOSB_VA);
    return st == 0xC0000011u
        && ((block == 0xC0000011u && got == 0)
         || (block == IOSB_UNTOUCHED && got == IOSB_UNTOUCHED));
}

static void close_file(uint32_t h)
{
    uint32_t args[1] = { h };
    call(2, args, 1);
}

static void make(const char *dir, const char *name, const char *data)
{
    char file[MAX_PATH];
    FILE *f;
    snprintf(file, sizeof file, "%s/%s", dir, name);
    f = fopen(file, "wb");
    if (f) { fwrite(data, 1, 4, f); fclose(f); }
}

static void drop(const char *dir, const char *name)
{
    char file[MAX_PATH];
    snprintf(file, sizeof file, "%s/%s", dir, name);
    DeleteFileA(file);
}

static void path_cases(void)
{
    char dir[MAX_PATH], detail[96];
    uint32_t movie, data, st, got;

#ifdef _WIN32
    _putenv("RECOMP_SKIP_MOVIES=hold:150");
    _putenv("RECOMP_PAD_SCRIPT=400:a:600,1600:a:3000");
#else
    setenv("RECOMP_SKIP_MOVIES", "hold:150", 1);
    setenv("RECOMP_PAD_SCRIPT", "400:a:600,1600:a:3000", 1);
#endif
    mem = VirtualAlloc(NULL, 16 * 1024 * 1024, MEM_RESERVE | MEM_COMMIT,
                       PAGE_READWRITE);
    if (!mem) {
        check(0, "guest memory stand-in allocated", NULL);
        return;
    }
    g_xbox_mem_offset = (ptrdiff_t)mem;

    GetTempPathA(sizeof dir, dir);
    strcat(dir, "xr_skip_movies_hold");
    CreateDirectoryA(dir, NULL);
    make(dir, "train.xmv", "XMV!");
    make(dir, "data.bin", "DATA");

    *(uint32_t *)(mem + THUNK_VA)     = 0x80000000u | 202u;  /* NtOpenFile */
    *(uint32_t *)(mem + THUNK_VA + 4) = 0x80000000u | 219u;  /* NtReadFile */
    *(uint32_t *)(mem + THUNK_VA + 8) = 0x80000000u | 187u;  /* NtClose */
    xbox_kernel_set_thunk_address(THUNK_VA, 3);
    xbox_kernel_init();
    xbox_path_init(dir, dir);
    xbox_kernel_bridge_init();
    xbox_MovieSetPadHook(fake_a);

    a_down = 1;                         /* the A that started the race */
    movie = open_file("train.xmv");
    data = open_file("data.bin");
    check(movie && data, "with =hold the movie opens", NULL);
    if (!movie || !data)
        goto done;
    st = read4(movie, &got);
    check(st == 0 && got == 4 && memcmp(mem + BUF_VA, "XMV!", 4) == 0,
          "the movie reads like any file", NULL);
    Sleep(250);
    st = read4(movie, &got);
    snprintf(detail, sizeof detail, "status 0x%08X got %u", st, got);
    check(st == 0 && got == 4, "A down since the open, past the hold: plays on", detail);

    check(notice_is(NULL), "no notice while A has not been let go", NULL);

    a_down = 0;
    read4(movie, &got);
    a_down = 1;
    st = read4(movie, &got);
    check(st == 0 && got == 4, "A let go and pressed again: plays on", NULL);
    check(notice_is(NULL), "just pressed: no notice yet (a tap never shows it)",
          NULL);
    Sleep(70);                          /* a third of the 150 ms hold: 50 */
    read4(movie, &got);
    check(notice_is("Hold A to skip"),
          "a third of the hold in, nothing drawing: \"Hold A to skip\"", NULL);
    a_down = 0;
    read4(movie, &got);
    check(notice_is(NULL), "let go before the hold is up: the notice goes", NULL);
    a_down = 1;
    read4(movie, &got);
    Sleep(250);
    st = read4(movie, &got);
    snprintf(detail, sizeof detail, "status 0x%08X got %u", st, got);
    check(ended(st, got),
          "A held past the hold: the read is end of file", detail);
    check(notice_is("Movie skipped"), "the notice: \"Movie skipped\"", NULL);
    st = *(uint32_t *)(mem + IOSB_VA);
    check(st == 0xC0000011u, "...and the status block says so", NULL);
    a_down = 0;
    st = read4(movie, &got);
    check(ended(st, got), "the movie stays ended", NULL);

    a_down = 0;
    read4(data, &got);
    a_down = 1;
    read4(data, &got);
    Sleep(250);
    st = read4(data, &got);
    check(st == 0 && got == 4 && memcmp(mem + BUF_VA, "DATA", 4) == 0,
          "another file reads as usual with A held past the hold", NULL);

    close_file(movie);
    a_down = 0;
    movie = open_file("train.xmv");
    st = read4(movie, &got);
    check(movie && st == 0 && got == 4, "the movie opened again plays again", NULL);
    close_file(movie);

    /* More opens than the table holds: a closed movie gives its slot back,
     * so the twentieth still ends on a hold. */
    {
        int i;
        for (i = 0; i < 20; i++) {
            movie = open_file("train.xmv");
            if (i < 19)
                close_file(movie);
        }
        a_down = 0;
        read4(movie, &got);
        a_down = 1;
        read4(movie, &got);
        Sleep(250);
        st = read4(movie, &got);
        snprintf(detail, sizeof detail, "status 0x%08X got %u", st, got);
        check(ended(st, got),
              "after 20 opens and closes a hold still ends the movie", detail);
        close_file(movie);
    }

    /* The ended movie's handle, closed and handed out again for a data file:
     * the data file must not inherit "ended". */
    {
        uint32_t again = open_file("data.bin");
        snprintf(detail, sizeof detail, "handle 0x%08X was 0x%08X", again, movie);
        check(again == movie, "(the closed movie's handle is reused)", detail);
        st = read4(again, &got);
        check(st == 0 && got == 4 && memcmp(mem + BUF_VA, "DATA", 4) == 0,
              "a file that gets a closed movie's handle reads as usual", NULL);
        close_file(again);
    }

    /* The picture under the movie. A cutscene: the same draws every frame
     * while A is held, so the hold ends it. */
    xbox_OsdClear();
    movie = open_file("train.xmv");
    a_down = 0;
    frames(10, 15);
    read4(movie, &got);
    a_down = 1;
    read4(movie, &got);
    frames(1, 15);
    Sleep(70);
    read4(movie, &got);
    check(notice_is(NULL), "a cutscene, one frame since the press: no notice yet",
          NULL);
    frames(1, 15);
    read4(movie, &got);
    check(notice_is("Hold A to skip"), "...two steady frames: \"Hold A to skip\"",
          NULL);
    frames(20, 15);
    Sleep(250);
    frames(20, 15);
    st = read4(movie, &got);
    snprintf(detail, sizeof detail, "status 0x%08X got %u", st, got);
    check(st == 0xC0000011u && got == 0,
          "steady frames while A is held (a cutscene): the hold ends it", detail);
    close_file(movie);

    /* A menu over a background movie: A selects something and the frames'
     * draws jump, so the hold is dropped and the movie plays on. */
    xbox_OsdClear();
    movie = open_file("train.xmv");
    a_down = 0;
    frames(10, 18);
    read4(movie, &got);
    a_down = 1;
    read4(movie, &got);
    check(notice_is(NULL), "a press on the menu: no notice", NULL);
    frames(5, 18);
    frames(5, 60);                      /* the menu changes */
    frames(10, 18);
    Sleep(70);
    read4(movie, &got);
    check(notice_is(NULL), "the picture changed while A was held: no notice", NULL);
    Sleep(250);
    st = read4(movie, &got);
    snprintf(detail, sizeof detail, "status 0x%08X got %u", st, got);
    check(st == 0 && got == 4,
          "...and A held past the hold: the movie plays on", detail);
    check(notice_is(NULL), "...the hold does not start again while A stays down",
          NULL);
    read4(movie, &got);
    frames(130, 18);                    /* the change leaves the ring */
    Sleep(250);
    st = read4(movie, &got);
    check(st == 0 && got == 4,
          "...A still down long after, steady again: still playing", NULL);

    /* A screen A replaces with another that draws as many things: its text
     * differs, so its vertices do, and the hold is dropped all the same. */
    a_down = 0;
    read4(movie, &got);
    a_down = 1;
    read4(movie, &got);
    frames_v(5, 18, 1500);
    frames_v(5, 18, 1720);              /* the next screen */
    Sleep(250);
    st = read4(movie, &got);
    check(st == 0 && got == 4 && notice_is(NULL),
          "same draws, other text (other vertices): the movie plays on", NULL);

    /* Frames from before the press do not count: the menu settled, then A
     * let go and held over a steady picture ends the movie. */
    a_down = 0;
    read4(movie, &got);
    a_down = 1;
    read4(movie, &got);
    frames(20, 18);
    Sleep(250);
    frames(20, 18);
    st = read4(movie, &got);
    snprintf(detail, sizeof detail, "status 0x%08X got %u", st, got);
    check(st == 0xC0000011u && got == 0,
          "let go, then held over a steady picture: ends", detail);
    close_file(movie);

    /* The next movie opens under the same held A while the title loads and
     * its picture changes: that A has not been let go, so it is no hold, and
     * the skip's notice stays up. */
    movie = open_file("train.xmv");
    frames(5, 18);
    frames(5, 90);
    st = read4(movie, &got);
    check(st == 0 && got == 4 && notice_is("Movie skipped"),
          "next movie under the same A: plays, \"Movie skipped\" stays", NULL);
    /* ...and a press there that the menu answers leaves it up too. */
    a_down = 0;
    read4(movie, &got);
    a_down = 1;
    read4(movie, &got);
    frames(3, 18);
    frames(3, 70);
    read4(movie, &got);
    check(notice_is("Movie skipped"),
          "a dropped hold on the next movie: \"Movie skipped\" stays", NULL);
    close_file(movie);

    /* Closed while its notice is up (the title moved on): the notice goes. */
    xbox_OsdClear();
    movie = open_file("train.xmv");
    a_down = 0;
    read4(movie, &got);
    a_down = 1;
    read4(movie, &got);
    Sleep(70);
    read4(movie, &got);
    check(notice_is("Hold A to skip"), "(a hold's notice is up)", NULL);
    close_file(movie);
    check(notice_is(NULL), "the movie closed mid-hold: its notice goes", NULL);
    a_down = 0;

    close_file(data);

    /* No hook: A comes from the pad script, through the USB report. The
     * script's clock starts at the first report: A down 400-1000 ms and
     * again from 1600 ms. */
    {
        uint8_t report[20];
        unsigned long t0;

        xbox_MovieSetPadHook(NULL);
        movie = open_file("train.xmv");
        t0 = (unsigned long)GetTickCount();
        usb_gamepad_report(0, report, sizeof report);
        st = read4(movie, &got);
        check(st == 0 && got == 4 && !report[4],
              "no hook, script A not down yet: the movie plays", NULL);
        Sleep(500);
        usb_gamepad_report(0, report, sizeof report);
        read4(movie, &got);
        Sleep(250);
        usb_gamepad_report(0, report, sizeof report);
        st = read4(movie, &got);
        snprintf(detail, sizeof detail, "status 0x%08X got %u, A 0x%02X at %lu ms",
                 st, got, report[4], (unsigned long)GetTickCount() - t0);
        check(report[4] == 0xFF && ended(st, got),
              "script A held past the hold: the read is end of file", detail);
        close_file(movie);

        /* The last report goes stale when the title stops reading the pad:
         * the A it carried stops counting. */
        movie = open_file("train.xmv");
        Sleep(400);
        usb_gamepad_report(0, report, sizeof report);       /* ~1150 ms: up */
        read4(movie, &got);
        Sleep(600);
        usb_gamepad_report(0, report, sizeof report);       /* ~1750 ms: down */
        read4(movie, &got);
        Sleep(700);                                         /* no reports */
        st = read4(movie, &got);
        snprintf(detail, sizeof detail, "status 0x%08X got %u, A 0x%02X",
                 st, got, report[4]);
        check(report[4] == 0xFF && st == 0 && got == 4,
              "A in a report 700 ms old does not count: the movie plays", detail);
        close_file(movie);
    }

done:
    drop(dir, "train.xmv");
    drop(dir, "data.bin");
    RemoveDirectoryA(dir);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    mode_cases();
    hold_cases();
    reacted_cases();
    path_cases();
    printf("\n%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
