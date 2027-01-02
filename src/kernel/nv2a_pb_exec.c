/**
 * Execute the parts of the title's pushbuffer that produce visible pixels.
 *
 * The title builds NV2A commands in guest RAM and advances DMA_PUT; without
 * something consuming them the framebuffer stays whatever it was, which is how
 * a fully booted title renders a black screen. This walks the same command
 * stream nv2a_pb_scan.c surveys and carries out the subset that decides what is
 * on screen: which surface is being drawn into, and clearing it.
 *
 * It also rasterises geometry, but only the part that can be drawn honestly:
 * batches whose attribute 0 is already in screen space, flat-shaded, straight
 * into the same guest framebuffer the clear writes. Titles draw their UI, HUD
 * and 2D overlays that way, so it is the first geometry to appear. Batches that
 * need a vertex program executed are counted and skipped rather than drawn
 * somewhere wrong -- see raster_batch(). Texturing, depth and vertex programs
 * are still a renderer, not a command decoder; the upgrade path is the D3D11
 * translator in src/nv2a/nv2a_pgraph_d3d11.c.
 *
 * Everything this does not handle is counted and ranked by
 * nv2a_pb_exec_report(), so what remains is a list rather than a guess.
 *
 * Enabled with RECOMP_PB_EXEC. RECOMP_RASTER_TEST draws one known triangle
 * after every clear, which separates "the pixel path is broken" from "the title
 * has not given us any vertices". RECOMP_FB_DUMP=<prefix> writes the surface to
 * <prefix>NNN.bmp, so the result can be looked at without a display.
 */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "kernel.h"   /* XBOX_CONTIG_BASE / XBOX_CONTIG_SIZE */
#include "xbox_memory_layout.h"   /* xbox_Nv2aFrameCounterFlip */
#include "nv2a_flip_hold.h"
#include "platform/host_time.h"   /* xbox_HostNowNs */
#if !defined(_WIN32)
#include <pthread.h>              /* the raster worker pool */
#include <unistd.h>               /* sysconf(_SC_NPROCESSORS_ONLN) */
#endif
/* The swizzle decoder the D3D8 layer already uses -- one implementation of
 * Morton order, not a second one that can disagree with it. */
#include "../d3d/d3d8_swizzle.h"
#include "platform/env_switch.h"
#include "nv2a_vsh_interp.h"
#include "nv2a_line.h"
#include "nv2a_combiner.h"
#include "nv2a_backend.h"
#include "nv2a_wbuffer.h"
#if defined(_WIN32)
#include <windows.h>
#endif
#if defined(_MSC_VER)
#define NV_TLS __declspec(thread)
#else                   /* MinGW too: gcc ignores __declspec(thread) */
#define NV_TLS __thread
#endif

extern ptrdiff_t xbox_GetMemoryOffset(void);
extern void xbox_FramebufferWindowSet(uint32_t fb_va, uint32_t pitch);
extern void xbox_FramebufferWindowSetAA(uint32_t sy);
extern uint32_t xbox_Nv2aFenceWordVa(void);
extern uint32_t xbox_D3dSemaphoreVa(void);
extern int xbox_D3dCaughtUpFillEnabled(void);
extern int nv2a_pb_dma_walk(void);   /* nv2a_pb_scan.c: RECOMP_PB_WALK=dma */
extern void xbox_FramebufferWindowStart(void);
extern uint32_t g_xbox_image_lo, g_xbox_image_hi;

/* This file's stderr output, written off the executor thread.
 *
 * The title waits on this thread: D3D spins on GET, and GET moves only when
 * a walk ends. Where a write to stderr costs milliseconds -- a redirected log
 * the virus scanner watches, a console window -- each line printed here held
 * the executor that long. The periodic report is about a hundred lines, and
 * one report held it 250-400 ms, a frame that long every report (every 10 s
 * by default whenever RECOMP_PB_EXEC is on); a line every 200 draws was a
 * tenth of the thread in a race. So everything printed here goes to a writer
 * thread: fprintf, fputc and fflush to stderr are routed through report_*
 * by the defines below. A report is built whole between report_begin and
 * report_end and handed over in one piece; any other line is handed over as
 * it is printed, from whichever thread prints it.
 *
 * The build buffer belongs to the thread building a report (t_rep_building,
 * the executor); the pending text and the writer's state are under
 * s_rep.lock. If the writer cannot start, text is written to stderr on the
 * printing thread, as before. A line handed over just before a crash can be
 * lost; an exit drains the writer. */
#define REPORT_PENDING_MAX (1u << 20)
static struct {
    char    *buf;                   /* the report being built */
    size_t   len, cap;
    int      writer;                /* 0 not started, 1 running, -1 could not start */
    char    *pend;                  /* handed over, not yet written */
    size_t   pend_len, pend_cap;
    int      writing;               /* the writer holds a batch */
    unsigned long dropped;          /* bytes refused past REPORT_PENDING_MAX */
    int    (*sink)(const char *, size_t);   /* tests: instead of stderr */
#if defined(_WIN32)
    CRITICAL_SECTION   lock;
    CONDITION_VARIABLE cv;
#else
    pthread_mutex_t lock;
    pthread_cond_t  cv;
#endif
} s_rep;
static XBOX_THREAD_LOCAL int t_rep_building;    /* this thread builds a report */

#if defined(_WIN32)
#define REP_LOCK()    EnterCriticalSection(&s_rep.lock)
#define REP_UNLOCK()  LeaveCriticalSection(&s_rep.lock)
#define REP_WAKE()    WakeAllConditionVariable(&s_rep.cv)
#define REP_WAIT(ms)  SleepConditionVariableCS(&s_rep.cv, &s_rep.lock, (ms))
#else
#define REP_LOCK()    pthread_mutex_lock(&s_rep.lock)
#define REP_UNLOCK()  pthread_mutex_unlock(&s_rep.lock)
#define REP_WAKE()    pthread_cond_broadcast(&s_rep.cv)
static void rep_wait_ms(unsigned ms)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += ms / 1000u;
    ts.tv_nsec += (long)(ms % 1000u) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
    pthread_cond_timedwait(&s_rep.cv, &s_rep.lock, &ts);
}
#define REP_WAIT(ms)  rep_wait_ms(ms)
#endif

static void rep_write(const char *p, size_t n)
{
    if (s_rep.sink) {
        s_rep.sink(p, n);
        return;
    }
    fwrite(p, 1, n, stderr);
    fflush(stderr);
}

#if defined(_WIN32)
static DWORD WINAPI rep_writer(LPVOID unused)
#else
static void *rep_writer(void *unused)
#endif
{
    char *mine = NULL;
    size_t mine_cap = 0;

    (void)unused;
    for (;;) {
        size_t n;
        REP_LOCK();
        while (!s_rep.pend_len)
            REP_WAIT(1000);
        /* Swap buffers: the executor appends to the empty one meanwhile. */
        {
            char *t = s_rep.pend;
            size_t c = s_rep.pend_cap;
            n = s_rep.pend_len;
            s_rep.pend = mine;
            s_rep.pend_cap = mine_cap;
            s_rep.pend_len = 0;
            mine = t;
            mine_cap = c;
        }
        s_rep.writing = 1;
        REP_UNLOCK();
        rep_write(mine, n);
        REP_LOCK();
        s_rep.writing = 0;
        REP_WAKE();
        REP_UNLOCK();
    }
#if defined(_WIN32)
    return 0;
#else
    return NULL;
#endif
}

int nv2a_pb_exec_report_drain(unsigned ms, unsigned long *dropped);

static void rep_at_exit(void)
{
    nv2a_pb_exec_report_drain(2000, NULL);
}

static void rep_start_writer_once(void)
{
#if defined(_WIN32)
    HANDLE t;
    InitializeCriticalSection(&s_rep.lock);
    InitializeConditionVariable(&s_rep.cv);
    t = CreateThread(NULL, 0, rep_writer, NULL, 0, NULL);
    s_rep.writer = t ? 1 : -1;
    if (t)
        CloseHandle(t);
    if (t)
        atexit(rep_at_exit);
#else
    pthread_t t;
    pthread_mutex_init(&s_rep.lock, NULL);
    pthread_cond_init(&s_rep.cv, NULL);
    s_rep.writer = pthread_create(&t, NULL, rep_writer, NULL) == 0 ? 1 : -1;
    if (s_rep.writer > 0) {
        pthread_detach(t);
        atexit(rep_at_exit);
    }
#endif
}

/* Start the writer on first use, once, whichever thread prints first. */
#if defined(_WIN32)
static INIT_ONCE s_rep_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK rep_once_cb(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    (void)once; (void)param; (void)ctx;
    rep_start_writer_once();
    return TRUE;
}
static void rep_start_writer(void)
{
    InitOnceExecuteOnce(&s_rep_once, rep_once_cb, NULL, NULL);
}
#else
static pthread_once_t s_rep_once = PTHREAD_ONCE_INIT;
static void rep_start_writer(void)
{
    pthread_once(&s_rep_once, rep_start_writer_once);
}
#endif

/* Hand text to the writer; never waits for a write. Any thread. */
static void rep_hand_off(const char *p, size_t n)
{
    if (!n)
        return;
    rep_start_writer();
    if (s_rep.writer < 0) {
        rep_write(p, n);
        return;
    }
    REP_LOCK();
    if (s_rep.pend_len + n > REPORT_PENDING_MAX) {
        s_rep.dropped += (unsigned long)n;
    } else {
        if (s_rep.pend_len + n > s_rep.pend_cap) {
            size_t cap = s_rep.pend_cap ? s_rep.pend_cap : 16384;
            char *b;
            while (cap < s_rep.pend_len + n)
                cap *= 2;
            b = (char *)realloc(s_rep.pend, cap);
            if (b) {
                s_rep.pend = b;
                s_rep.pend_cap = cap;
            }
        }
        if (s_rep.pend_len + n <= s_rep.pend_cap) {
            memcpy(s_rep.pend + s_rep.pend_len, p, n);
            s_rep.pend_len += n;
        } else {
            s_rep.dropped += (unsigned long)n;
        }
    }
    REP_WAKE();
    REP_UNLOCK();
}

static void rep_append(const char *p, size_t n)
{
    if (s_rep.len + n + 1 > s_rep.cap) {
        size_t cap = s_rep.cap ? s_rep.cap : 16384;
        char *b;
        while (cap < s_rep.len + n + 1)
            cap *= 2;
        b = (char *)realloc(s_rep.buf, cap);
        if (!b)
            return;
        s_rep.buf = b;
        s_rep.cap = cap;
    }
    memcpy(s_rep.buf + s_rep.len, p, n);
    s_rep.len += n;
}

static void report_begin(void)
{
    rep_start_writer();
    s_rep.len = 0;
    t_rep_building = 1;
}

/* Hand the report to the writer in one piece; never waits for a write. */
static void report_end(void)
{
    t_rep_building = 0;
    rep_hand_off(s_rep.buf, s_rep.len);
    s_rep.len = 0;
}

static int report_vfprintf(FILE *f, const char *fmt, va_list ap)
{
    char line[1024];
    va_list again;
    int n;

    if (f != stderr)
        return vfprintf(f, fmt, ap);
    va_copy(again, ap);
    n = vsnprintf(line, sizeof line, fmt, ap);
    if (n > 0 && (size_t)n < sizeof line) {
        if (t_rep_building)
            rep_append(line, (size_t)n);
        else
            rep_hand_off(line, (size_t)n);
    } else if (n > 0) {
        char *big = (char *)malloc((size_t)n + 1);
        if (big) {
            vsnprintf(big, (size_t)n + 1, fmt, again);
            if (t_rep_building)
                rep_append(big, (size_t)n);
            else
                rep_hand_off(big, (size_t)n);
            free(big);
        }
    }
    va_end(again);
    return n;
}

#if defined(__GNUC__)
__attribute__((format(printf, 2, 3)))
#endif
static int report_fprintf(FILE *f, const char *fmt, ...)
{
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = report_vfprintf(f, fmt, ap);
    va_end(ap);
    return n;
}

static int report_fputc(int c, FILE *f)
{
    char ch = (char)c;
    if (f != stderr)
        return fputc(c, f);
    if (t_rep_building)
        rep_append(&ch, 1);
    else
        rep_hand_off(&ch, 1);
    return (unsigned char)c;
}

/* The writer flushes after every batch it writes. */
static int report_fflush(FILE *f)
{
    if (f == stderr && s_rep.writer > 0)
        return 0;
    return fflush(f);
}

#define fprintf report_fprintf
#define fputc   report_fputc
#define fflush  report_fflush

/* Tests: write through fn instead of stderr (NULL: stderr). */
void nv2a_pb_exec_report_sink(int (*fn)(const char *, size_t))
{
    s_rep.sink = fn;
}

/* Wait up to ms for everything handed over to be written; 1 when it has
 * been. Also run at exit, so the last lines are not lost. Bytes a full
 * hand-off refused are counted in *dropped when it is not NULL. */
int nv2a_pb_exec_report_drain(unsigned ms, unsigned long *dropped)
{
    int done = 1;
    if (s_rep.writer > 0) {
        unsigned waited = 0;
        REP_LOCK();
        while ((s_rep.pend_len || s_rep.writing) && waited < ms) {
            REP_WAIT(10);
            waited += 10;
        }
        done = !s_rep.pend_len && !s_rep.writing;
        REP_UNLOCK();
    }
    if (dropped)
        *dropped = s_rep.dropped;
    return done;
}

/* A line another part of the GPU path prints now and then (a back end's
 * periodic counts): handed to the writer like this file's own lines, so it
 * does not wait on stderr either. Any thread. */
void nv2a_pb_exec_log(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    report_vfprintf(stderr, fmt, ap);
    va_end(ap);
}

/* Would writing this surface land on the title's own image?
 *
 * NV097_SET_SURFACE_COLOR_OFFSET is an offset within the colour DMA object,
 * not a guest virtual address, and this executor has always used it as one.
 * That is harmless while the two happen to agree and catastrophic when they do
 * not: the Xbox Dashboard names surface 0x00088000 at 1280x960x4, so clearing
 * it wrote 4.9 MB of opaque black from 0x00088000 to 0x00538000 -- straight
 * over its own code, its D3D context at 0x000BBFC0 and the register-block
 * pointer at 0x000BE2C4. The symptom was a title that submitted one perfect
 * frame and then spun forever in a pushbuffer-full loop, three layers away,
 * with every D3D global reading 0xFF000000: the clear colour.
 *
 * So refuse, and say so. Getting the address right needs the DMA object base
 * this ignores (NV097_SET_CONTEXT_DMA_COLOR); until that exists, writing
 * nothing is strictly better than writing over the guest, and a title that
 * cannot draw is easier to debug than one that has been overwritten.
 */
static int guest_span_ok(uint64_t addr, uint32_t bytes);

static int surface_hits_image(uint32_t base, uint32_t bytes)
{
    if (!bytes)
        return 0;
    /* The thread stacks sit just above the image. No surface lives there, so
     * a DMA offset that reads as a VA in that range is just as wrong as one
     * that lands on the image. */
    if (base < XBOX_HEAP_BASE && (uint64_t)base + bytes > XBOX_STACK_BASE)
        return 1;
    /* And anything that is not guest memory at all: a clear wrote to
     * 0xC532311B, an offset that names no memory the guest owns. */
    if (!guest_span_ok(base, bytes))
        return 1;
    if (!g_xbox_image_hi)
        return 0;
    return base < g_xbox_image_hi && base + bytes > g_xbox_image_lo;
}

/* Where a DMA-object offset actually lives.
 *
 * NV097_SET_SURFACE_COLOR_OFFSET is an offset inside the colour DMA object,
 * and for a framebuffer that object covers physical memory -- so the offset
 * is a physical address, not a guest VA. Those are the same number in this
 * runtime, which is why treating it as a VA works until it does not: on
 * hardware the image is mapped at VA 0x00010000 from arbitrary physical
 * pages, so a framebuffer at physical 0x84000 does not overlap it. Here it
 * would.
 *
 * The title tells us which it is by where it allocated. Half-Life 2's
 * framebuffer comes from MmAllocateContiguousMemory, which this runtime
 * serves from the window at XBOX_CONTIG_BASE, so physical P is visible at
 * XBOX_CONTIG_BASE + P -- clear of the image, and the same bytes the title's
 * own writes and the framebuffer window reach.
 *
 * So: use the offset as a VA when that is credible, and fall back to the
 * physical mirror exactly when it is not. Titles whose surfaces already sit
 * in ordinary RAM (Wreckless renders to the tiled alias of physical
 * 0x01954000) keep the first path and are unaffected.
 */
static uint32_t dma_resolve(uint32_t offset)
{
    extern uint32_t xbox_ContiguousAllocatedBytes(void);

    /* Did this runtime hand the offset out as contiguous memory? Then the
     * bytes live in the window, and that is not a guess: the arena is a bump
     * allocator from XBOX_CONTIG_BASE, so everything below its high-water
     * mark is memory some MmAllocateContiguousMemory call returned. The
     * title's own writes go through the window, so the executor's must too.
     *
     * Checking this BEFORE the image test is the whole point. The image test
     * only catches an offset that would land on the title's code, and whether
     * it does is an accident of where the image happens to end: Half-Life 2's
     * colour surface is physical 0x00A6C000, which clears the image by 700 KB.
     * So it looked like an ordinary VA, and the executor cleared 1.2 MB of
     * black straight through the guest heap -- which faulted the title three
     * frames later on a pointer that had been overwritten, while the real
     * framebuffer at 0x80A6C000 stayed untouched and the screen stayed black. */
    if (offset < xbox_ContiguousAllocatedBytes())
        return XBOX_CONTIG_BASE + offset;
    if (!surface_hits_image(offset, 1))
        return offset;
    if ((uint64_t)offset < XBOX_CONTIG_SIZE)
        return XBOX_CONTIG_BASE + offset;
    return offset;                         /* nothing better to offer */
}

static int surface_write_refused(uint32_t base, uint32_t bytes, const char *what)
{
    static int said;

    if (!surface_hits_image(base, bytes))
        return 0;
    if (!said) {
        said = 1;
        fprintf(stderr,
                "  [GPU] REFUSING to %s surface 0x%08X..0x%08X: that overlaps "
                "the loaded image (0x%08X..0x%08X), a thread stack, or is "
                "outside guest memory.\n"
                "  [GPU]   SET_SURFACE_COLOR_OFFSET is a DMA-object offset, not "
                "a guest VA, and this executor treats it as one. Writing here "
                "would destroy the title's own code and globals.\n",
                what, base, base + bytes, g_xbox_image_lo, g_xbox_image_hi);
        fflush(stderr);
    }
    return 1;
}

/* NV097 methods this executor acts on. */
/* Blending. The pair this title programs, read from its own pushbuffer
 * rather than guessed: BLEND_ENABLE written 1168 times and left on,
 * SFACTOR 0x0302 (SRC_ALPHA) and DFACTOR 0x0303 (ONE_MINUS_SRC_ALPHA).
 * ALPHA_TEST_ENABLE is written 390 times and left at zero, so this is
 * blending and not an alpha test. */
#define NV097_SET_BLEND_ENABLE            0x0304
#define NV097_SET_BLEND_FUNC_SFACTOR      0x0344
#define NV097_SET_BLEND_FUNC_DFACTOR      0x0348
#define NV_BLEND_SRC_ALPHA                0x0302
#define NV_BLEND_ONE_MINUS_SRC_ALPHA      0x0303
#define NV097_SET_BLEND_COLOR             0x034C
#define NV097_SET_BLEND_EQUATION          0x0350

#define NV097_SET_SURFACE_CLIP_HORIZONTAL 0x0200
#define NV097_SET_SURFACE_CLIP_VERTICAL   0x0204
#define NV097_SET_SURFACE_FORMAT          0x0208
#define NV097_SET_SURFACE_PITCH           0x020C
#define NV097_SET_SURFACE_COLOR_OFFSET    0x0210
#define NV097_SET_COLOR_CLEAR_VALUE       0x1D90
#define NV097_CLEAR_SURFACE               0x1D94
#define NV097_SET_VERTEX_DATA_ARRAY_OFFSET 0x1720   /* +i*4, 16 attributes */
#define NV097_SET_VERTEX_DATA_ARRAY_FORMAT 0x1760   /* +i*4 */
#define NV097_SET_BEGIN_END               0x17FC
#define NV097_SET_TEXTURE_OFFSET          0x1B00   /* +i*0x40 */
#define NV097_SET_TEXTURE_FORMAT          0x1B04
#define NV097_SET_TEXTURE_PALETTE         0x1B20   /* offset | size<<2 | dma */
#define NV097_SET_TEXTURE_ADDRESS         0x1B08
#define NV097_SET_TEXTURE_CONTROL1        0x1B10
#define NV097_SET_TEXTURE_IMAGE_RECT      0x1B1C
/* The buffer flip. A title double-buffers by telling the GPU which buffer
 * the CRTC reads and which it draws into, advancing the write index and
 * then stalling until the flip has happened. Ignoring these means the
 * stall never clears: Half-Life 2's loader submits its initialisation,
 * asks for a flip, and waits for it in a loop that makes no kernel calls
 * and burns no dispatch, which reads as a hang with no cause.
 *
 * The flip completes here at once, because there is no scanout to be in the
 * middle of; what the console's stall did to the title (wait for the vblank
 * the swap asked for) is the flip hold's job: FLIP_STALL arms it, and the
 * ack loop holds the next walk until the guest's vblank count allows the
 * flip (nv2a_flip_hold.h). The swap's interval comes from the NO_OPERATION
 * D3D pushes before it, software method 1. */
#define NV097_NO_OPERATION                0x0100
#define NV097_SET_FLIP_READ               0x0120
#define NV097_SET_FLIP_WRITE              0x0124
#define NV097_SET_FLIP_MODULO             0x0128
#define NV097_FLIP_INCREMENT_WRITE        0x012C
#define NV097_FLIP_STALL                  0x0130
#define NV097_ARRAY_ELEMENT16             0x1800
/* Draw a run of vertices straight out of the arrays, with no index list:
 * bits 0..23 are the first vertex, bits 24..31 the count minus one. It may
 * appear several times inside one BEGIN_END to draw a longer run. */
#define NV097_DRAW_ARRAYS                 0x1810
#define NV097_INLINE_ARRAY                0x1818
/* Immediate-mode vertices. SET_VERTEX3F/4F carry the position, and writing
 * its last component completes a vertex using whatever the SET_VERTEX_DATA*
 * registers currently hold for the other attributes. This is how Half-Life
 * 2's Xbox loader and the game's own 2D drawing submit every quad -- neither
 * uses INLINE_ARRAY -- so without these the executor saw SET_BEGIN_END pairs
 * with nothing attached and reported `draws 0` while a million and a half
 * textured quads a minute went past it. */
#define NV097_SET_VERTEX3F                0x1500   /* +0..0x08, 3 floats */
#define NV097_SET_VERTEX4F                0x1518   /* +0..0x0C, 4 floats */
#define NV097_SET_VERTEX_DATA2F_M         0x1880   /* + attr*8,  2 floats */
#define NV097_SET_VERTEX_DATA4F_M         0x1A00   /* + attr*16, 4 floats */
#define NV097_SET_VERTEX_DATA4UB          0x1940   /* + attr*4,  4 x u8 */
#define NV097_SET_VERTEX_DATA2S           0x1900   /* + attr*4,  2 x s16 */
#define NV097_SET_VERTEX_DATA4S_M         0x1980   /* + attr*8,  4 x s16 */

/* One immediate vertex, as this file packs it for the shared draw path:
 * position float4, diffuse D3DCOLOR, texcoord0 float2. */
/* An immediate-mode vertex: all 16 attributes as float4. */
#define IMM_VERTEX_DWORDS (NV_VERTEX_ATTRS * 4)

#define NV097_CLEAR_COLOR_MASK            0xF0   /* R,G,B,A bits */

/* One vertex attribute stream, as the title describes it. Attribute 0 is
 * position; the rest are colours, texture coordinates and so on. */
typedef struct {
    uint32_t offset;      /* guest address of element 0 */
    uint32_t type;        /* NV097 data type nibble */
    uint32_t size;        /* components per element */
    uint32_t stride;      /* bytes between elements */
} VertexAttr;

#define NV_VERTEX_ATTRS 16
#define NV_MAX_INDICES  65536
#define NV_MAX_INLINE   65536           /* dwords of INLINE_ARRAY per batch */

/* Texture stage 0, decoded from what the title programmed.
 *
 * Only stage 0: it is the only one the dashboard configures, and a stage
 * nothing writes to is a stage nothing can be sampled from. The rest arrive
 * as unhandled methods and are counted as such, which is how the next title
 * that needs them will say so. */
typedef struct {
    uint32_t offset;                    /* guest address of texel (0,0)  */
    uint32_t width, height;             /* from IMAGE_RECT               */
    uint32_t depth, addr_w;             /* volume: slices (else 0), wrap */
    uint32_t pitch;                     /* bytes per row, from CONTROL1  */
    uint32_t color;                     /* NV097 colour-format code      */
    uint32_t addr_u, addr_v;            /* wrap mode per axis            */
    uint32_t palette;                   /* guest address of the CLUT, P8 */
    uint32_t palette_len;               /* CLUT entries, from SET_TEXTURE_PALETTE */
    uint32_t levels;                    /* mip levels, from FORMAT       */
    uint32_t filter;                    /* SET_TEXTURE_FILTER            */
    uint32_t border;                    /* SET_TEXTURE_BORDER_COLOR      */
    int      border_color;              /* FORMAT: BORDER reads `border` */
    int      cube;                      /* FORMAT: six faces, not one    */
    float    bump[6];                   /* SET_TEXTURE_SET_BUMP_ENV_MAT
                                         * m00 m01 m10 m11, _SCALE, _OFFSET */
    int      valid;
} Texture;

static struct {
    VertexAttr attr[NV_VERTEX_ATTRS];
    uint32_t   prim;                    /* SET_BEGIN_END parameter, 0 = ended */
    uint32_t   idx[NV_MAX_INDICES];     /* DRAW_ARRAYS starts are 24-bit */
    uint32_t   idx_count;
    /* INLINE_ARRAY payload: vertices written straight into the pushbuffer
     * instead of into a buffer the title points at. Same vertex format, a
     * different place to read them from. */
    uint32_t   inline_buf[NV_MAX_INLINE];
    uint32_t   inline_count;
    /* Current values of the immediate-mode attributes, and how many complete
     * vertices they have produced in this batch. */
    /* Immediate mode: every attribute's current value, as the SET_VERTEX
     * methods leave it. Writing attribute 0 (position) emits a vertex. */
    float      imm_attr[NV_VERTEX_ATTRS][4];
    uint16_t   imm_used;                /* attributes written since BEGIN */
    uint32_t   imm_count;
    int        inline_active;
    uint32_t   draws, verts, nonzero_draws;
    float      min_x, max_x, min_y, max_y;
    uint32_t color_offset, color_base, pitch, format;
    /* The surface the last batch actually drew into. A double-buffered title
     * has already pointed color_offset at the next buffer and cleared it by
     * the time the flip arrives, so dumping the current one dumps the frame
     * that has not been drawn yet -- which is how a correctly rendered
     * sequence came out as 12 black BMPs. */
    uint32_t drawn_offset;
    /* ...and the shape of that surface. A title also draws into small
     * render targets (Burnout 3: 128x128 shadow/reflection maps, pitch 512),
     * often after the main scene, so "last surface drawn" alone picked one of
     * those and read it with the framebuffer's pitch: horizontal noise. The
     * biggest surface drawn since the last flip is the one being presented. */
    uint32_t drawn_pitch, drawn_x, drawn_y, drawn_w, drawn_h, drawn_bpp;
    int drawn_stale;      /* set at a flip: the next draw starts a new frame */
    uint64_t pixels;
    uint32_t pixel_max;   /* brightest value any pixel write carried */
    uint32_t clip_x, clip_w, clip_y, clip_h;       /* real (anti-aliased) pixels */
    uint32_t clip_raw_h, clip_raw_v;    /* SET_SURFACE_CLIP_* as sent: logical */
    float    aa_sx, aa_sy;              /* anti-aliasing scale of the surface */
    uint32_t clear_color;
    uint32_t clears, unhandled_total;
    uint32_t flip_read, flip_write, flip_modulo, flips;
    uint32_t tris_drawn, tris_skipped_offscreen, batches_untransformed;
    /* Why a batch came out flat. "Untextured" has two causes that look
     * identical on screen and want opposite fixes: the batch carried no
     * texture coordinates, or it did and the stage was not usable. */
    uint32_t batches_textured, batches_no_uv, batches_no_tex;
    uint32_t blend_enable, blend_sfactor, blend_dfactor;
    uint32_t blend_equation, blend_color;
    uint32_t color_mask;        /* SET_COLOR_MASK: A<<24 R<<16 G<<8 B */
    /* Visibility tests (D3D's Begin/EndVisibilityTest): pixels that pass the
     * depth test while counting is on, reported by GET_REPORT. */
    uint32_t zpass_enable, zpass_count, reports;
    uint32_t blend_pairs[16];   /* sfactor<<16 | dfactor seen, for the report */
    int blend_npairs;
    Texture  texs[4];                   /* one per texture stage */
    /* Register combiners and the per-pixel state around them. rc_seen: the
     * title has programmed the combiners, so they decide every pixel's
     * colour; until then the old "stage 0 texel * diffuse" stands in. */
    Nv2aCombiner rc;
    int      rc_seen;
    uint32_t alpha_test, alpha_func, alpha_ref;
    uint32_t fog_enable, fog_mode, fog_color;
    float    fog_param[2];
    /* Vertex programs (nv2a_vsh_interp.c) and the depth buffer, which
     * together are what a 3D scene needs and a 2D one never used. */
    uint32_t xf_mode;                   /* TRANSFORM_EXECUTION_MODE: 2 = program */
    uint32_t batches_program, verts_program, tris_behind;
    /* Where program-path triangles go, so "nothing drew" has a reason. */
    uint32_t xf_degenerate, xf_offscreen, xf_drawn;
    uint64_t xf_depth_fail, xf_pixels;
    float xf_min[3], xf_max[3];
    uint32_t xf_fmt[16];  /* attribute formats seen: type | size<<4 | slot<<8 */
    int xf_nfmt, xf_seeded;
    uint32_t depth_test, depth_func, depth_mask;
    uint32_t zeta_offset, zstencil_clear;
    /* SET_CLEAR_RECT_HORIZONTAL / _VERTICAL (x0 | x1 << 16, inclusive):
     * the area CLEAR_SURFACE covers on a swizzled surface (clear_surface).
     * clear_rect_set: bit 0 horizontal, bit 1 vertical sent; the rect
     * applies once both have been. */
    uint32_t clear_rect_h, clear_rect_v;
    int clear_rect_set;
    /* Fixed-function transform: the composite matrix (world * view *
     * projection * viewport, as D3D uploads it) and whether the title has
     * sent one. The viewport offset is the constant-file entry c[59]. */
    float    composite[16];
    int      composite_set;
    uint32_t batches_ffp;
} s_gpu;

/* Where the executor's time went since the last periodic report, in host
 * nanoseconds: draws, and inside them the vertex transform and the pixel runs
 * (on the executor alone, or shared with the raster workers); clears; flips
 * (from FLIP_STALL through the window's copy and a back end's flip). The
 * thread that drives the executor adds how long its walks took and how long
 * the last report took (nv2a_pb_exec_walk_time): the walks less draws,
 * clears and flips are the methods themselves, and the wall time outside
 * walks and reports is waiting for the title to submit. A clock read per
 * batch stage, never per pixel. */
static struct {
    uint64_t draw, vertex, px_serial, px_pooled, clear, flip, walk, report, since;
    uint32_t serial_runs, pooled_runs;
} s_gpu_time;

/* The last value written to every Kelvin method, as the GPU's register file
 * would hold it. State the executor does not model explicitly (lights,
 * material colours, cull and clip state handed to a back end) is read from
 * here. */
static uint32_t s_reg[0x2000 / 4];
static float reg_f(uint32_t method)
{
    float f;
    memcpy(&f, &s_reg[method / 4], 4);
    return f;
}

/* RECOMP_WBUFFER=1: obey SET_CONTROL0's Z_PERSPECTIVE_ENABLE. Off, the
 * default, depth is the window z for every title. */
static int w_buffer_on(void)
{
    static int on = -1;

    if (on < 0) {
        const char *e = getenv("RECOMP_WBUFFER");
        on = e && *e && *e != '0';
    }
    return on && (s_reg[0x0290 / 4] >> 16 & 1);
}

/* Where BACK_END_WRITE_SEMAPHORE_RELEASE lands; see nv2a_backend.h. */
static uint32_t s_sem_va;
void nv2a_pb_set_semaphore_target(uint32_t guest_va) { s_sem_va = guest_va; }

/* The same word as RECOMP_D3D_DEVICE finds it, and whether
 * RECOMP_D3D_CAUGHT_UP_FILL is on; see nv2a_backend.h. */
static uint32_t (*s_d3d_sem)(void);
static int s_d3d_fill;
void nv2a_pb_set_d3d_semaphore(uint32_t (*va)(void), int fill)
{
    s_d3d_sem = va;
    s_d3d_fill = fill;
}
static uint32_t d3d_sem_va(void) { return s_d3d_sem ? s_d3d_sem() : 0; }

/* Unhandled methods, ranked. The interesting output is not that something was
 * skipped but which things dominate, because that is the order to implement
 * them in. */
#define PB_EXEC_MAX_UNHANDLED 2048
typedef struct { uint32_t method, count, last_param; } PbUnhandled;
static PbUnhandled s_unhandled[PB_EXEC_MAX_UNHANDLED];
static int s_unhandled_count;

/* Every texture-stage register, as the title last set it.
 * Texturing is not implemented yet; knowing which formats and sizes a title
 * actually programs is what decides which ones are worth implementing. */
#define NV_TEX_FIRST 0x1B00
#define NV_TEX_LAST  0x1BFC
static uint32_t s_tex_reg[(NV_TEX_LAST - NV_TEX_FIRST) / 4 + 1];
static uint8_t  s_tex_set[(NV_TEX_LAST - NV_TEX_FIRST) / 4 + 1];

/* Formats whose dimensions come from the format word and whose coordinates
 * arrive normalised, rather than from a pitch and SET_TEXTURE_IMAGE_RECT with
 * coordinates in texels. Swizzled and block-compressed are both in this group,
 * and every place that used to test only for swizzled needs the pair. So are
 * the swizzled depth textures (D24S8, F24S8, D16, F16), which
 * d3d8_format_is_swizzled() leaves out: it answers for D3D8's depth surfaces. */
static int tex_swizzled_depth(uint32_t fmt)
{
    return fmt >= 0x2A && fmt <= 0x2D;
}

static int tex_size_from_format(uint32_t fmt)
{
    return d3d8_format_is_swizzled(fmt) || d3d8_format_dxt_block_bytes(fmt)
        || tex_swizzled_depth(fmt);
}

/* The row pitch a back end is handed: CONTROL1's, for a texel-addressed
 * format only. The register keeps whatever the last linear texture on the
 * stage wrote, and a swizzled or DXT texture bound after it ignores it here
 * as the sampler does; handed on, it made a back end read the texture as one
 * linear level, pitch x height bytes long. */
static uint32_t tex_backend_pitch(const Texture *t)
{
    return tex_size_from_format(t->color) ? 0u : t->pitch;
}

static void tex_update_valid(Texture *t)
{
    t->valid = t->offset && t->width && t->height
            && (tex_size_from_format(t->color) || t->pitch);
}

static void record_tex_reg(uint32_t method, uint32_t param)
{
    s_tex_reg[(method - NV_TEX_FIRST) / 4] = param;
    s_tex_set[(method - NV_TEX_FIRST) / 4] = 1;
    /* A pitch is a linear texture's property. A swizzled one has no rows and
     * so no pitch, and requiring one here refused every swizzled texture --
     * which is nearly all of them, since swizzled is the Xbox default. That
     * left the title's own textures unsampled and every textured quad drawn in
     * flat vertex colour. */
    tex_update_valid(&s_gpu.texs[0]);
}

/* Every distinct texture a batch was drawn with, and how many batches used it.
 *
 * The per-draw verbose print shows the first few draws of the first frame,
 * which is enough to see that texturing works at all and not enough to answer
 * "is a font page ever bound". This is the same shape as the unhandled-method
 * table below it: a small set, ranked, printed with the rest of the report. */
#define PB_EXEC_MAX_TEXTURES 64
typedef struct {
    uint32_t offset, color, width, height, batches;
} PbTexUse;
static PbTexUse s_tex_use[PB_EXEC_MAX_TEXTURES];
static int s_tex_use_count;

/* Defined below, next to the sampler it goes through. */
static void dump_texture_bmp(uint32_t seq);

/* Repeat dumps are numbered from well past the first-use sequence, so a
 * listing sorts them after the textures they came from and no first-use file
 * is ever overwritten by one. */
#define TEX_DUMP_SEQ_BASE 1000u
#define TEX_DUMP_SEQ_MAX  40u

static void note_texture_use(void)
{
    int i;

    if (!s_gpu.texs[0].valid)
        return;
    for (i = 0; i < s_tex_use_count; i++) {
        if (s_tex_use[i].offset == s_gpu.texs[0].offset
         && s_tex_use[i].color  == s_gpu.texs[0].color) {
            s_tex_use[i].batches++;
            /* Dump a surface that is redrawn, every Nth time it is bound.
             *
             * First use alone cannot tell a decode error that is wrong in
             * every frame from one that accumulates across them. A block
             * transform that is wrong is wrong on its own, in the keyframe
             * as much as anywhere; motion compensation that is wrong starts
             * from a clean keyframe and smears further with each predicted
             * frame after it. In a single frame the two look identical, and
             * in a sequence they look nothing alike -- so the sequence is
             * what has to be captured.
             *
             * It belongs on this side of the return: a video surface keeps
             * one address for the whole film, so after the first frame it is
             * only ever found here, and the first-use dump below never fires
             * for it again. RECOMP_TEX_DUMP_EVERY=<n> sets the interval, and
             * RECOMP_TEX_DUMP still names the files. */
            {
                static int every = -1;
                static unsigned binds, seq;
                if (every < 0) {
                    const char *e = getenv("RECOMP_TEX_DUMP_EVERY");
                    every = e ? atoi(e) : 0;
                }
                if (every > 0 && ++binds % (unsigned)every == 0
                    && seq < TEX_DUMP_SEQ_MAX)
                    dump_texture_bmp(TEX_DUMP_SEQ_BASE + seq++);
            }
            return;
        }
    }
    if (s_tex_use_count < PB_EXEC_MAX_TEXTURES) {
        s_tex_use[s_tex_use_count].offset  = s_gpu.texs[0].offset;
        s_tex_use[s_tex_use_count].color   = s_gpu.texs[0].color;
        s_tex_use[s_tex_use_count].width   = s_gpu.texs[0].width;
        s_tex_use[s_tex_use_count].height  = s_gpu.texs[0].height;
        s_tex_use[s_tex_use_count].batches = 1;
        s_tex_use_count++;
        dump_texture_bmp((uint32_t)s_tex_use_count - 1);
    }
}

/* Slot + 1 of each method in s_unhandled: this runs for every method the
 * executor does not model, millions of times a second, so no search. The
 * report sorts s_unhandled and rebuilds the slots afterwards. */
static uint16_t s_unhandled_slot[0x2000 / 4];

static void note_unhandled(uint32_t method, uint32_t param)
{
    uint16_t *slot = &s_unhandled_slot[(method & 0x1FFC) / 4];

    s_gpu.unhandled_total++;
    if (*slot) {
        s_unhandled[*slot - 1].count++;
        s_unhandled[*slot - 1].last_param = param;
        return;
    }
    if (s_unhandled_count < PB_EXEC_MAX_UNHANDLED) {
        s_unhandled[s_unhandled_count].method = method;
        s_unhandled[s_unhandled_count].count = 1;
        s_unhandled[s_unhandled_count].last_param = param;
        s_unhandled_count++;
        *slot = (uint16_t)s_unhandled_count;
    }
}

/* Is [addr, addr + bytes) inside memory the guest owns? That is ordinary RAM
 * from 0, and the contiguous window at XBOX_CONTIG_BASE. The index of a vertex
 * comes from the title's pushbuffer, 32 bits of it, so after a desync it can
 * be anything; this is the one place every vertex read passes through. */
static int guest_span_ok(uint64_t addr, uint32_t bytes)
{
    uint64_t end = addr + bytes;

    if (end <= (uint64_t)XBOX_CONTIG_SIZE)
        return 1;
    return addr >= XBOX_CONTIG_BASE
        && end <= (uint64_t)XBOX_CONTIG_BASE + XBOX_CONTIG_SIZE;
}

/* Bytes one element of attribute `a` occupies, as fetch_attr reads it. */
static uint32_t attr_elem_bytes(const VertexAttr *a)
{
    uint32_t n = a->size < 4 ? a->size : 4;

    switch (a->type) {
    case 0: case 6: return 4;
    case 1: case 5: return 2u * n;
    case 4:         return n;
    default:        return 4u * n;
    }
}

/* Read attribute `a` of vertex `index` as floats. Only the float and the
 * normalised-byte types appear in practice; anything else returns 0 so a
 * caller sees a degenerate vertex rather than reading past the array. */
static int fetch_attr(const VertexAttr *a, uint32_t index, float out[4])
{
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    const uint8_t *p;
    uint32_t i;

    out[0] = out[1] = out[2] = 0.0f;
    out[3] = 1.0f;
    if (!a->size || !a->stride)
        return 0;
    if (s_gpu.inline_active) {
        /* The batch arrived as INLINE_ARRAY, so `offset` is a byte offset into
         * the buffered payload rather than a guest address -- and 0 is a legal
         * one there, which is why the offset test is on the other side of this
         * branch. */
        size_t at = (size_t)a->offset + (size_t)index * a->stride;
        if (at + 4 > (size_t)s_gpu.inline_count * 4)
            return 0;
        p = (const uint8_t *)s_gpu.inline_buf + at;
    } else {
        uint64_t at = (uint64_t)a->offset + (uint64_t)index * a->stride;

        if (!a->offset || !guest_span_ok(at, attr_elem_bytes(a)))
            return 0;
        p = mem + at;
    }

    switch (a->type) {
    case 0:                                  /* D3DCOLOR */
        /* A DWORD 0xAARRGGBB, so little-endian bytes are B,G,R,A -- not the
         * component order of every other format here. Returned as R,G,B,A so
         * callers need not know which format the title chose. */
        out[0] = (float)p[2] / 255.0f;
        out[1] = (float)p[1] / 255.0f;
        out[2] = (float)p[0] / 255.0f;
        out[3] = (float)p[3] / 255.0f;
        return 1;
    case 2:                                  /* float */
        for (i = 0; i < a->size && i < 4; i++)
            out[i] = ((const float *)p)[i];
        return 1;
    case 4:                                  /* unsigned byte, normalised */
        for (i = 0; i < a->size && i < 4; i++)
            out[i] = (float)p[i] / 255.0f;
        return 1;
    /* The formats 3D geometry uses and screen-space quads never did. */
    case 1:                                  /* signed short, normalised */
        for (i = 0; i < a->size && i < 4; i++)
            out[i] = (float)((const int16_t *)p)[i] / 32767.0f;
        return 1;
    case 5:                                  /* signed short, as is */
        for (i = 0; i < a->size && i < 4; i++)
            out[i] = (float)((const int16_t *)p)[i];
        return 1;
    case 6: {                                /* packed 11:11:10 normal */
        uint32_t v = *(const uint32_t *)p;
        out[0] = (float)((int32_t)(v << 21) >> 21) / 1023.0f;
        out[1] = (float)((int32_t)(v << 10) >> 21) / 1023.0f;
        out[2] = (float)((int32_t)v >> 22) / 511.0f;
        return 1;
    }
    default:
        return 0;
    }
}

/* Attribute `a` of vertex `index` as the vertex unit sees it. One with no array
 * (size 0) reads its current value, the one the SET_VERTEX_DATA* methods left
 * -- as the hardware does -- not a fixed 0,0,0,1. A sprite program may take its
 * 4x4 transforms in v8..v15 this way, set per batch with SET_VERTEX_DATA4F;
 * reading 0,0,0,1 there sent every vertex to the viewport offset. imm_attr starts
 * at 0,0,0,1, so an attribute nobody set still reads the old default. Returns 0
 * for an array that cannot be read. */
static int vertex_input(uint32_t a, uint32_t index, float out[4])
{
    if (s_gpu.attr[a].size)
        return fetch_attr(&s_gpu.attr[a], index, out);
    memcpy(out, s_gpu.imm_attr[a], sizeof s_gpu.imm_attr[a]);
    return 1;
}

static uint32_t surface_bpp(void);

static void note_drawn(void)
{
    if (!s_gpu.color_offset)
        return;                            /* a depth-only pass is nothing to show */
    if (!s_gpu.drawn_stale && s_gpu.drawn_offset
        && s_gpu.clip_w * s_gpu.clip_h < s_gpu.drawn_w * s_gpu.drawn_h)
        return;
    s_gpu.drawn_stale = 0;
    s_gpu.drawn_offset = s_gpu.color_offset;
    s_gpu.drawn_pitch = s_gpu.pitch;
    s_gpu.drawn_bpp = surface_bpp();
    s_gpu.drawn_x = s_gpu.clip_x; s_gpu.drawn_y = s_gpu.clip_y;
    s_gpu.drawn_w = s_gpu.clip_w; s_gpu.drawn_h = s_gpu.clip_h;
}

static uint32_t surface_bpp(void)
{
    /* The surface format says it outright (NV097_SET_SURFACE_FORMAT_COLOR).
     * Deriving it from pitch / clip width -- the only way before -- is right
     * only while the clip spans the whole surface: Burnout 3 narrows the clip
     * to a 250-pixel window to draw its option values, 2560 / 250 came out as
     * 10 bytes a pixel, and every such text quad was refused. */
    switch (s_gpu.format & 0xF) {
    case 0x1: case 0x2: case 0x3: case 0xA:
        return 2;
    case 0x4: case 0x5: case 0x6: case 0x7: case 0x8:
        return 4;
    case 0x9:
        return 1;
    default:
        break;
    }
    /* The pitch and the clip width together give the pixel size, which is more
     * reliable than decoding the format field: the format's colour code is
     * only meaningful alongside a type the title also sets, while the pitch is
     * always exactly how many bytes a row occupies. */
    if (!s_gpu.clip_w)
        return 0;
    return s_gpu.pitch / s_gpu.clip_w;
}


/* Write the current surface out as a 24-bit BMP.
 *
 * A framebuffer window needs someone watching it. A file does not, which makes
 * this the only way to check what a title actually rendered on a machine you
 * are not sitting at -- and the only way to put a picture in a bug report.
 *
 * ponytail: bottom-up 24bpp BMP, no palette, no compression. That is the one
 * format every viewer reads and it is 30 lines; PNG would need a dependency.
 */
/* Set while RECOMP_FB_DUMP_FLIPS is dumping every flip: the report and
 * after-draw dumps stand down then, or they would put duplicate frames into
 * the sequence. */
static int s_flip_dumping;

static void dump_surface_bmp(void)
{
    const char *prefix = getenv("RECOMP_FB_DUMP");
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    int drawn = s_gpu.drawn_offset != 0;
    uint32_t offset = drawn ? s_gpu.drawn_offset : s_gpu.color_offset;
    uint32_t pitch = drawn ? s_gpu.drawn_pitch : s_gpu.pitch;
    uint32_t cx = drawn ? s_gpu.drawn_x : s_gpu.clip_x;
    uint32_t cy = drawn ? s_gpu.drawn_y : s_gpu.clip_y;
    static int seq;
    char path[512];
    uint32_t w = drawn ? s_gpu.drawn_w : s_gpu.clip_w;
    uint32_t h = drawn ? s_gpu.drawn_h : s_gpu.clip_h, y, x;
    uint32_t bpp = drawn ? s_gpu.drawn_bpp : surface_bpp();
    uint32_t row_bytes, pad, filesz;
    uint8_t hdr[54];
    FILE *f;

    if (!prefix || !w || !h || (bpp != 2 && bpp != 4) || !offset)
        return;

    row_bytes = w * 3;
    pad = (4 - (row_bytes & 3)) & 3;
    filesz = 54 + (row_bytes + pad) * h;

    snprintf(path, sizeof path, "%s%05d.bmp", prefix, seq++);
    f = fopen(path, "wb");
    if (!f)
        return;

    memset(hdr, 0, sizeof hdr);
    hdr[0] = 'B'; hdr[1] = 'M';
    memcpy(hdr + 2, &filesz, 4);
    hdr[10] = 54;
    hdr[14] = 40;
    memcpy(hdr + 18, &w, 4);
    memcpy(hdr + 22, &h, 4);
    hdr[26] = 1;
    hdr[28] = 24;
    fwrite(hdr, 1, sizeof hdr, f);

    /* BMP rows run bottom-up. */
    for (y = h; y-- > 0; ) {
        const uint8_t *row = mem + dma_resolve(offset)
                           + (size_t)(cy + y) * pitch;
        for (x = 0; x < w; x++) {
            uint8_t bgr[3];
            if (bpp == 4) {
                uint32_t v = ((const uint32_t *)row)[cx + x];
                bgr[0] = (uint8_t)(v);
                bgr[1] = (uint8_t)(v >> 8);
                bgr[2] = (uint8_t)(v >> 16);
            } else {
                uint16_t v = ((const uint16_t *)row)[cx + x];
                bgr[0] = (uint8_t)(( v        & 0x1F) << 3);
                bgr[1] = (uint8_t)(((v >>  5) & 0x3F) << 2);
                bgr[2] = (uint8_t)(((v >> 11) & 0x1F) << 3);
            }
            fwrite(bgr, 1, 3, f);
        }
        if (pad) {
            static const uint8_t zero[3] = {0, 0, 0};
            fwrite(zero, 1, pad, f);
        }
    }
    fclose(f);
    if (seq == 1)
        fprintf(stderr, "  [GPU] framebuffer dump: %s (%ux%u from 0x%08X %ubpp)\n",
                path, w, h, s_gpu.color_offset, bpp);
}

/* Defined below, next to the rest of the rasteriser; the clear path uses it
 * for RECOMP_RASTER_TEST. */
static void raster_triangle(const float a[2], const float b[2],
                            const float c[2], uint32_t argb,
                            const float uv[3][2]);

/* The surface rectangle in real pixels.
 *
 * SET_SURFACE_CLIP_* is in logical pixels; with anti-aliasing on, the surface
 * is larger by the AA factor in SET_SURFACE_FORMAT bits 12-15 (0 = 1x1,
 * 1 = 2x1 "center corner 2", 2 = 2x2 "square offset 4"), and so are the
 * coordinates a vertex program or the composite matrix produces. X-Men
 * Legends renders its 640x480 menu into a 1280x960 surface (pitch 5120),
 * which read as an 8-bytes-per-pixel surface and drew nothing until this was
 * applied. */
static void surface_apply_clip(void)
{
    uint32_t aa = (s_gpu.format >> 12) & 0xF;
    uint32_t sx = aa ? 2 : 1, sy = aa == 2 ? 2 : 1;

    s_gpu.aa_sx = (float)sx;
    s_gpu.aa_sy = (float)sy;

    s_gpu.clip_x = (s_gpu.clip_raw_h & 0xFFFF) * sx;
    s_gpu.clip_w = ((s_gpu.clip_raw_h >> 16) & 0xFFFF) * sx;
    s_gpu.clip_y = (s_gpu.clip_raw_v & 0xFFFF) * sy;
    s_gpu.clip_h = ((s_gpu.clip_raw_v >> 16) & 0xFFFF) * sy;
}

/* ---- Render back end (nv2a_backend.h) ------------------------------- */

/* No colour surface, only a depth one: a shadow map being drawn. */
static int depth_only(void)
{
    return !s_gpu.color_offset && s_gpu.zeta_offset;
}

static const Nv2aBackend *s_backend;
static void (*s_backend_present_sync)(void);

/* Visibility tests a back end counts (nv2a_backend_set_zpass_result). What the
 * title asked is kept in order -- a count the back end runs, a
 * CLEAR_REPORT_VALUE, a GET_REPORT -- and worked through in one go before the
 * title can miss an answer: at the end of a walk, before a semaphore release
 * and at a flip. Until then its slot says "not done yet", as D3D left it. */
enum { ZP_COUNT, ZP_CLEAR, ZP_REPORT };
#define ZP_MAX 512
static uint32_t (*s_zpass_result)(uint32_t id);
static struct { uint32_t kind, arg; uint64_t stamp; } s_zp[ZP_MAX];
static uint32_t s_zp_n, s_zp_reports;
static uint32_t s_zp_open, s_zp_last;       /* the count draws add to now, 0 none */

static void zpass_write(uint32_t at, uint64_t stamp)
{
    uint8_t *mem = (uint8_t *)xbox_GetMemoryOffset();

    memcpy(mem + at, &stamp, 8);
    memcpy(mem + at + 8, &s_gpu.zpass_count, 4);
#if defined(_WIN32)
    MemoryBarrier();
#else
    __atomic_thread_fence(__ATOMIC_RELEASE);
#endif
    memset(mem + at + 12, 0, 4);            /* "done" last: the title polls it */
}

static void zpass_settle(void)
{
    uint32_t i;

    for (i = 0; i < s_zp_n; i++) {
        if (s_zp[i].kind == ZP_COUNT)
            s_gpu.zpass_count += s_zpass_result ? s_zpass_result(s_zp[i].arg) : 0;
        else if (s_zp[i].kind == ZP_CLEAR)
            s_gpu.zpass_count = 0;
        else
            zpass_write(s_zp[i].arg, s_zp[i].stamp);
    }
    s_zp_n = s_zp_reports = s_zp_open = 0;
}

static void zpass_push(uint32_t kind, uint32_t arg, uint64_t stamp)
{
    if (s_zp_n == ZP_MAX)
        zpass_settle();
    s_zp[s_zp_n].kind = kind;
    s_zp[s_zp_n].arg = arg;
    s_zp[s_zp_n++].stamp = stamp;
    s_zp_reports += kind == ZP_REPORT;
    s_zp_open = 0;
}

/* The count a draw handed to the back end now adds to. */
static uint32_t zpass_draw_id(void)
{
    if (!s_gpu.zpass_enable || !s_zpass_result)
        return 0;
    if (!s_zp_open) {
        uint32_t id = s_zp_last + 1 ? s_zp_last + 1 : 1;
        zpass_push(ZP_COUNT, id, 0);
        s_zp_open = s_zp_last = id;
    }
    return s_zp_open;
}

/* The end of a stretch of pushbuffer, from the thread that drives the executor:
 * the title may look at its reports next. */
void nv2a_pb_exec_walk_end(void)
{
    if (s_zp_reports)
        zpass_settle();
}

void nv2a_backend_register_with_present_sync(const Nv2aBackend *backend,
                                             void (*present_sync)(void))
{
    zpass_settle();                         /* what the one before still counts */
    s_backend = backend;
    s_backend_present_sync = backend ? present_sync : NULL;
    s_zpass_result = NULL;
}

void nv2a_backend_set_zpass_result(uint32_t (*result)(uint32_t id))
{
    zpass_settle();
    s_zpass_result = s_backend ? result : NULL;
}

void nv2a_backend_register(const Nv2aBackend *backend)
{
    nv2a_backend_register_with_present_sync(backend, NULL);
}

static int backend_draws(void)
{
    return s_backend && s_backend->draw;
}

/* The rectangle CLEAR_SURFACE fills, x0 .. x1 and y0 .. y1 exclusive: the
 * clip; for a swizzled surface CLEAR_RECT instead when the title sent both
 * halves, cut to the surface. The clear covers CLEAR_RECT, not the surface
 * clip: SSX 3 clears its 128x128 shadow maps whole but draws them through a
 * 124x124 clip, and samples them clamped -- the ring the clip leaves must be
 * the clear colour, or everything outside a shadow is dark. */
static void clear_rect(int swizzled, uint32_t *x0, uint32_t *y0, uint32_t *x1, uint32_t *y1)
{
    *x0 = s_gpu.clip_x; *x1 = s_gpu.clip_x + s_gpu.clip_w;
    *y0 = s_gpu.clip_y; *y1 = s_gpu.clip_y + s_gpu.clip_h;
    if (!swizzled)
        return;
    if ((s_gpu.clear_rect_set & 3) == 3) {
        *x0 = s_gpu.clear_rect_h & 0xFFFF; *x1 = (s_gpu.clear_rect_h >> 16) + 1;
        *y0 = s_gpu.clear_rect_v & 0xFFFF; *y1 = (s_gpu.clear_rect_v >> 16) + 1;
    }
    {
        uint32_t sw = 1u << ((s_gpu.format >> 16) & 0xF);
        uint32_t sh = 1u << ((s_gpu.format >> 24) & 0xF);
        if (*x1 > sw) *x1 = sw;
        if (*y1 > sh) *y1 = sh;
    }
}

static void current_surface(Nv2aSurface *out)
{
    out->color_va        = s_gpu.color_offset ? dma_resolve(s_gpu.color_offset) : 0;
    out->zeta_pitch      = s_reg[NV097_SET_SURFACE_PITCH / 4] >> 16;
    out->width           = s_gpu.clip_w;
    out->height          = s_gpu.clip_h;
    /* Without a colour surface, the depth surface's pitch. */
    out->pitch           = s_gpu.color_offset ? s_gpu.pitch : s_reg[NV097_SET_SURFACE_PITCH / 4] >> 16;
    out->bytes_per_pixel = s_gpu.color_offset ? surface_bpp() : 0;
    out->aa_sx           = s_gpu.aa_sx > 1.5f ? 2 : 1;
    out->aa_sy           = s_gpu.aa_sy > 1.5f ? 2 : 1;
    out->format          = s_gpu.format;
    out->clip_x          = s_gpu.clip_x;
    out->clip_y          = s_gpu.clip_y;
    clear_rect(((s_gpu.format >> 8) & 0xF) == 2, &out->clear_x0, &out->clear_y0,
               &out->clear_x1, &out->clear_y1);
}

/* ---- Window clip (RECOMP_WINDOW_CLIP=1) ----------------------------------
 *
 * Eight rectangles, SET_WINDOW_CLIP_HORIZONTAL and _VERTICAL, the smallest and
 * the largest pixel of each axis; SET_WINDOW_CLIP_TYPE 0 draws only in them and
 * 1 only outside. Direct3D's scissors are made of it. The largest pixel belongs
 * to the rectangle: 0 to 128 is 129 wide in pictures of a console
 * (nxdk_pgraph_tests, "Window clip"). In the title's pixels, as the surface clip
 * is. Clears do not go by it. All registers 0 is a title that never set one. */
static struct { int on, outside, box[8][4]; } s_wclip;    /* x0 y0 x1 y1, far sides excluded */

/* Before a batch: the registers cannot change inside one. */
static void window_clip_begin(void)
{
    static int on = -1;

    if (on < 0) {
        const char *e = getenv("RECOMP_WINDOW_CLIP");
        on = e && *e && *e != '0';
    }
    memset(&s_wclip, 0, sizeof s_wclip);
    if (on) {
        int sx = s_gpu.aa_sx > 1.5f ? 2 : 1, sy = s_gpu.aa_sy > 1.5f ? 2 : 1, i;
        uint32_t any = 0;
        for (i = 0; i < 8; i++) {
            uint32_t h = s_reg[(0x02C0 + 4 * i) / 4], v = s_reg[(0x02E0 + 4 * i) / 4];
            any |= h | v;
            s_wclip.box[i][0] = (int)(h & 0xFFF) * sx;
            s_wclip.box[i][1] = (int)(v & 0xFFF) * sy;
            s_wclip.box[i][2] = ((int)(h >> 16 & 0xFFF) + 1) * sx;
            s_wclip.box[i][3] = ((int)(v >> 16 & 0xFFF) + 1) * sy;
        }
        s_wclip.outside = s_reg[0x02B4 / 4] & 1;
        s_wclip.on = any != 0;
    }
}

static int window_clipped(int x, int y)
{
    int i;

    for (i = 0; i < 8; i++) {
        const int *b = s_wclip.box[i];
        if (x >= b[0] && y >= b[1] && x < b[2] && y < b[3])
            return s_wclip.outside;
    }
    return !s_wclip.outside;
}

/* Render state in the NV2A's own values, gathered from what the executor
 * tracks and from the register mirror for what it does not (culling, the
 * depth range). */
static int batch_has_lines(void);
static uint32_t logic_op(void);
static int depth_replacing_stage(void);

/* RECOMP_POINTS=0 leaves points out. On by default here, as they were before
 * the switch. */
static int draws_points(void)
{
    static int on = -1;

    if (on < 0) {
        const char *e = getenv("RECOMP_POINTS");
        on = !(e && e[0] == '0');
    }
    return on;
}

static void current_render_state(Nv2aRenderState *r)
{
    r->blend_enable      = s_gpu.blend_enable;
    r->blend_src         = s_gpu.blend_sfactor;
    r->blend_dst         = s_gpu.blend_dfactor;
    r->blend_eq          = s_gpu.blend_equation;
    r->blend_color       = s_gpu.blend_color;
    r->alpha_test_enable = s_gpu.alpha_test;
    r->alpha_func        = s_gpu.alpha_func;
    r->alpha_ref         = s_gpu.alpha_ref;
    r->depth_test_enable = s_gpu.depth_test;
    r->depth_func        = s_gpu.depth_func;
    r->depth_write       = s_gpu.depth_mask;
    r->color_mask        = s_gpu.color_mask;
    r->cull_enable       = s_gpu.prim != 1 || !draws_points()   /* a point has no back */
                         ? s_reg[0x0308 / 4] : 0;    /* SET_CULL_FACE_ENABLE */
    r->cull_face         = s_reg[0x039C / 4];        /* SET_CULL_FACE */
    r->front_face        = s_reg[0x03A0 / 4];        /* SET_FRONT_FACE */
    r->zeta_va           = s_gpu.zeta_offset ? dma_resolve(s_gpu.zeta_offset) : 0;
    r->w_buffer          = w_buffer_on();
    r->depth_min         = reg_f(0x0394);            /* SET_CLIP_MIN */
    r->depth_max         = reg_f(0x0398);            /* SET_CLIP_MAX */
    r->stencil_enable    = s_reg[0x032C / 4];        /* SET_STENCIL_TEST_ENABLE */
    r->stencil_write_mask = s_reg[0x0360 / 4];       /* SET_STENCIL_MASK */
    r->stencil_func      = s_reg[0x0364 / 4];        /* SET_STENCIL_FUNC */
    r->stencil_ref       = s_reg[0x0368 / 4];        /* SET_STENCIL_FUNC_REF */
    r->stencil_func_mask = s_reg[0x036C / 4];        /* SET_STENCIL_FUNC_MASK */
    r->stencil_fail      = s_reg[0x0370 / 4];        /* SET_STENCIL_OP_FAIL */
    r->stencil_zfail     = s_reg[0x0374 / 4];        /* SET_STENCIL_OP_ZFAIL */
    r->stencil_zpass     = s_reg[0x0378 / 4];        /* SET_STENCIL_OP_ZPASS */
    r->poly_offset_scale = r->poly_offset_bias = 0.0f;
    /* SET_POLY_OFFSET_*_ENABLE: points, lines, filled */
    if (s_reg[(s_gpu.prim == 1 ? 0x0330 : batch_has_lines() ? 0x0334 : 0x0338) / 4] & 1) {
        r->poly_offset_scale = reg_f(0x0384);        /* SET_POLYGON_OFFSET_SCALE_FACTOR */
        r->poly_offset_bias  = reg_f(0x0388);        /* SET_POLYGON_OFFSET_BIAS */
    }
    r->zpass_id          = 0;                        /* a draw sets its own */
    r->logic_op          = logic_op();
    r->depth_replace_stage = (uint32_t)depth_replacing_stage();
    window_clip_begin();
    r->window_clip       = s_wclip.on ? 1u + (uint32_t)s_wclip.outside : 0u;
    memcpy(r->window_clip_rects, s_wclip.box, sizeof r->window_clip_rects);
}

static int sample_texture(uint32_t u, uint32_t v, uint32_t *argb);
static int volume_texel(const Texture *t, int32_t u, int32_t v, int32_t s, uint32_t *argb);

int nv2a_backend_decode_texture(const Nv2aTexture *tex, uint32_t *argb_out)
{
    Texture saved = s_gpu.texs[0];
    uint32_t x, y, z;
    int ok = 1;

    s_gpu.texs[0].offset = tex->offset;
    s_gpu.texs[0].width  = tex->width;
    s_gpu.texs[0].height = tex->height;
    s_gpu.texs[0].pitch  = tex->pitch;
    s_gpu.texs[0].color  = tex->color;
    s_gpu.texs[0].addr_u = 3;
    s_gpu.texs[0].addr_v = 3;
    s_gpu.texs[0].palette = tex->palette;       /* 0 unless the caller passes a P8 palette */
    s_gpu.texs[0].palette_len = tex->palette_len;
    s_gpu.texs[0].levels = 1;
    s_gpu.texs[0].filter = 0;
    s_gpu.texs[0].cube   = 0;
    s_gpu.texs[0].valid  = 1;
    s_gpu.texs[0].depth  = tex->depth;
    s_gpu.texs[0].addr_w = 3;
    for (z = 0; z < tex->depth && ok; z++)       /* a volume: slice after slice */
        for (y = 0; y < tex->height && ok; y++)
            for (x = 0; x < tex->width && ok; x++)
                ok = volume_texel(&s_gpu.texs[0], (int32_t)x, (int32_t)y, (int32_t)z, argb_out++);
    for (y = 0; !tex->depth && y < tex->height && ok; y++)
        for (x = 0; x < tex->width; x++)
            if (!sample_texture(x, y, &argb_out[(size_t)y * tex->width + x])) {
                ok = 0;
                break;
            }
    s_gpu.texs[0] = saved;
    return ok;
}

/* Swizzled colour surfaces (SURFACE_FORMAT type 2, log2 width/height in bits
 * 16-19/24-27): render-to-texture. The pixel at (x, y) lives at the same
 * Morton offset a swizzled texture of that size uses, so the texture sampler
 * reads back what was drawn. Written row-major instead, every render target a
 * title samples later comes back scrambled -- SSX 3 draws six 128x128 rider
 * shadow maps per frame and projects them onto the snow. s_swz_* are set with
 * the surface, before the batch's pixels. RECOMP_SWIZZLED_RT=0 writes
 * row-major. */
static int s_swz_on;
static uint32_t s_swz_mx, s_swz_my;

static void surface_swizzle_update(void)
{
    static int enabled = -1;
    if (enabled < 0) {
        const char *e = getenv("RECOMP_SWIZZLED_RT");
        enabled = !(e && e[0] == '0');
    }
    s_swz_on = enabled && ((s_gpu.format >> 8) & 0xF) == 2;
    if (s_swz_on)
        xbox_swizzle_masks(1u << ((s_gpu.format >> 16) & 0xF),
                           1u << ((s_gpu.format >> 24) & 0xF),
                           &s_swz_mx, &s_swz_my);
}

void nv2a_backend_draw_rect(Nv2aRect *out)
{
    out->x0 = s_gpu.clip_x;
    out->y0 = s_gpu.clip_y;
    out->x1 = s_gpu.clip_x + s_gpu.clip_w;
    out->y1 = s_gpu.clip_y + s_gpu.clip_h;
}

/* The pixels clear_surface fills below. */
void nv2a_backend_clear_rect(Nv2aRect *out)
{
    uint32_t sw, sh;

    nv2a_backend_draw_rect(out);
    surface_swizzle_update();
    if (!s_swz_on)
        return;
    if ((s_gpu.clear_rect_set & 3) == 3) {
        out->x0 = s_gpu.clear_rect_h & 0xFFFF;
        out->x1 = (s_gpu.clear_rect_h >> 16) + 1;
        out->y0 = s_gpu.clear_rect_v & 0xFFFF;
        out->y1 = (s_gpu.clear_rect_v >> 16) + 1;
    }
    sw = 1u << ((s_gpu.format >> 16) & 0xF);
    sh = 1u << ((s_gpu.format >> 24) & 0xF);
    if (out->x1 > sw) out->x1 = sw;
    if (out->y1 > sh) out->y1 = sh;
    if (out->x0 > out->x1) out->x0 = out->x1;
    if (out->y0 > out->y1) out->y0 = out->y1;
}

static void clear_surface(uint32_t param)
{
    uint8_t *mem = (uint8_t *)xbox_GetMemoryOffset();
    uint32_t bpp = surface_bpp();
    uint32_t y, x;

    /* A back end clears colour and/or depth/stencil itself (flags are the
     * CLEAR_SURFACE bits: Z 0x1, stencil 0x2, colour 0xF0). */
    if (s_backend && s_backend->clear) {
        Nv2aSurface surf;
        Nv2aRenderState rs;

        if (depth_only()) {
            param &= ~NV097_CLEAR_COLOR_MASK;
            if (!param || !s_gpu.clip_h)
                return;
        } else if (!s_gpu.color_offset || !s_gpu.pitch || !s_gpu.clip_h || bpp == 0) {
            return;
        }
        current_surface(&surf);
        current_render_state(&rs);
        s_backend->clear(&surf, &rs, param, s_gpu.clear_color,
                         s_gpu.zstencil_clear);
        s_gpu.clears++;
        return;
    }
    if (!(param & NV097_CLEAR_COLOR_MASK))
        return;                            /* depth/stencil only */
    if (!s_gpu.color_offset || !s_gpu.pitch || !s_gpu.clip_h || bpp == 0)
        return;
    {
        uint32_t base = dma_resolve(s_gpu.color_offset);
        if (surface_write_refused(base,
                                  (s_gpu.clip_y + s_gpu.clip_h) * s_gpu.pitch,
                                  "clear"))
            return;
        s_gpu.color_base = base;
    }

    surface_swizzle_update();
    if (s_swz_on) {
        uint8_t *base = mem + s_gpu.color_base;
        uint32_t x0, x1, y0, y1;
        uint16_t v16 = (uint16_t)(((s_gpu.clear_color >> 8) & 0xF800)
                                | ((s_gpu.clear_color >> 5) & 0x07E0)
                                | ((s_gpu.clear_color >> 3) & 0x001F));
        clear_rect(1, &x0, &y0, &x1, &y1);
        for (y = y0; y < y1; y++)
            for (x = x0; x < x1; x++) {
                size_t i = swizzle_deposit(x, s_swz_mx) | swizzle_deposit(y, s_swz_my);
                if (bpp == 4)
                    ((uint32_t *)base)[i] = s_gpu.clear_color;
                else if (bpp == 2)
                    ((uint16_t *)base)[i] = v16;
            }
    } else
    for (y = 0; y < s_gpu.clip_h; y++) {
        uint8_t *row = mem + s_gpu.color_base
                     + (size_t)(s_gpu.clip_y + y) * s_gpu.pitch;
        if (bpp == 4) {
            uint32_t *p = (uint32_t *)row + s_gpu.clip_x;
            for (x = 0; x < s_gpu.clip_w; x++)
                p[x] = s_gpu.clear_color;
        } else if (bpp == 2) {
            /* The clear value is always given as A8R8G8B8; a 16-bit surface
             * takes the same colour reduced to 5:6:5. */
            uint16_t v = (uint16_t)(((s_gpu.clear_color >> 8) & 0xF800)
                                  | ((s_gpu.clear_color >> 5) & 0x07E0)
                                  | ((s_gpu.clear_color >> 3) & 0x001F));
            uint16_t *p = (uint16_t *)row + s_gpu.clip_x;
            for (x = 0; x < s_gpu.clip_w; x++)
                p[x] = v;
        }
    }
    /* A colour clear makes this the drawn surface: a frame that only clears
     * and CPU-blits (a Bink video) otherwise flips a stale buffer. Swizzled
     * targets are textures and stay out. */
    if (!s_swz_on)
        note_drawn();
    s_gpu.clears++;
    /* Progress markers, interleaved with everything else in the log. The
     * summary says drawing stopped; only a marker next to the surrounding
     * activity says what the title was doing when it stopped. */
    if ((s_gpu.clears % 100) == 0)
        fprintf(stderr, "  [GPU] clear #%u\n", s_gpu.clears);
    /* Distinct clear colours actually used. "Cleared to black" and "the clear
     * never ran" look identical in the framebuffer, and only one of them is a
     * bug -- so record what was asked for, not just how often. */
    {
        static uint32_t seen[8];
        static int n;
        int i;
        for (i = 0; i < n; i++)
            if (seen[i] == s_gpu.clear_color) break;
        if (i == n && n < 8) {
            seen[n++] = s_gpu.clear_color;
            fprintf(stderr, "  [GPU] clear colour 0x%08X -> surface 0x%08X"
                            " (%ubpp)\n",
                    s_gpu.clear_color, s_gpu.color_offset, surface_bpp());
        }
    }

    /* Prove the pixel path end to end, independent of whether the title has
     * given us any geometry yet.
     *
     * "Nothing on screen" has three very different causes -- the surface
     * address or pitch is wrong, the rasteriser is broken, or the title's
     * vertex buffers are empty -- and they are indistinguishable from a black
     * window. RECOMP_RASTER_TEST draws one known triangle into the surface
     * just cleared, so a visible triangle rules out the first two and leaves
     * only the third. On Wreckless it is the third: attribute 0 decodes
     * correctly (float, size 2, stride 16) and the buffer it points at stays
     * zero.
     *
     * ponytail: bring-up aid, not a feature. It costs one branch per clear. */
    static int raster_test = -1;
    if (raster_test < 0)
        raster_test = xbox_EnvOn("RECOMP_RASTER_TEST");
    if (raster_test) {
        static int announced;
        /* Every clear, not once: the title clears each frame and double-buffers,
         * so a triangle drawn a single time is erased before anyone sees it. */
        if (s_gpu.clip_w && s_gpu.clip_h) {
            float a[2], b[2], c[2];
            a[0] = s_gpu.clip_w * 0.5f; a[1] = s_gpu.clip_h * 0.15f;
            b[0] = s_gpu.clip_w * 0.85f; b[1] = s_gpu.clip_h * 0.85f;
            c[0] = s_gpu.clip_w * 0.15f; c[1] = s_gpu.clip_h * 0.85f;
            raster_triangle(a, b, c, 0xFFFF00FFu, NULL);  /* magenta: never a clear colour */
            if (announced++ == 0)
            fprintf(stderr, "  [GPU] raster self-test: triangle (%.0f,%.0f)"
                            " (%.0f,%.0f) (%.0f,%.0f) into 0x%08X %ubpp\n",
                    a[0], a[1], b[0], b[1], c[0], c[1],
                    s_gpu.color_offset, surface_bpp());
        }
    }

    /* Show the surface actually being drawn into. A title that double-buffers
     * renders into the back buffer, so following AvSetDisplayMode's address
     * would show the one nothing is writing. */
    /* The window has to read where the pixels actually are, which is the
     * resolved address rather than the DMA-object offset. */
    /* Only until the title flips. Following the draw surface on every scan
     * shows the buffer being written right now, half a frame at a time; past
     * the first flip the window is repointed at the finished one instead. */
    if (s_gpu.flips == 0) {
        xbox_FramebufferWindowSet(dma_resolve(s_gpu.color_offset), s_gpu.pitch);
        xbox_FramebufferWindowSetAA(s_gpu.aa_sy > 1.5f ? 2 : 1);
    }

    /* And open the window, rather than waiting for AvSetDisplayMode to do it.
     *
     * That was the only caller, so a title which draws before setting a display
     * mode -- or never sets one at all -- got no window however much it
     * rendered. The Xbox Dashboard clears a 1280x960 surface at 0x00088000 on
     * its first frame and had not called AvSetDisplayMode by then, so
     * RECOMP_FB_WINDOW=1 was set, the executor knew the address and the pitch,
     * and nothing appeared.
     *
     * Here is the better trigger anyway: this runs when a surface address is
     * known to be real, because a clear just used it. Idempotent and gated on
     * RECOMP_FB_WINDOW, so the cost is one interlocked compare per clear. */
    xbox_FramebufferWindowStart();
}


/* ── Rasteriser ──────────────────────────────────────────────────────────
 *
 * Fills triangles straight into the guest framebuffer, the same memory
 * clear_surface() writes and the framebuffer window already shows. That is the
 * whole reason it is done on the CPU rather than through D3D: nothing new has
 * to be plumbed for the result to be visible.
 *
 * ponytail: flat-shaded, no depth buffer, no texturing, no perspective
 * correction, and only batches whose attribute 0 is already in screen space.
 * A title running a vertex program hands over object-space positions that mean
 * nothing without executing the program, so those batches are counted and
 * skipped rather than drawn somewhere wrong. Upgrade path is the D3D11
 * translator in src/nv2a/nv2a_pgraph_d3d11.c once vertex programs are
 * translated; this exists to get the first geometry on screen for every title,
 * which in practice is UI, HUD and 2D overlays -- all pre-transformed.
 */

/* One texel, in the title's own format.
 *
 * The codes are the NV097 colour field, which is the Xbox D3DFMT_ enum --
 * src/d3d/d3d8_xbox.h is the table, and it is the table to check against
 * rather than recollection: 0x1E is LIN_X8R8G8B8 and not, as this first read
 * it, a byte-reversed BGRA. Getting that one wrong turned an opaque black
 * render target into a screen of pure blue, which is the kind of wrong that
 * looks like content.
 *
 * Only the linear (LIN_) formats are read. A swizzled texture stores its
 * texels in Morton order rather than in rows, so reading one as if it had a
 * pitch does not give a slightly wrong colour, it gives a different image --
 * and inventing that image is exactly what this is not for. An unsupported
 * format samples nothing and the caller keeps the vertex colour, which is
 * visibly wrong rather than quietly wrong.
 *
 * Nearest texel, whatever SET_TEXTURE_FILTER asked for, unless the title opts
 * in to RECOMP_TEX_BILINEAR or RECOMP_TEX_ANISO (tex_filter_config below).
 */
/* Off the edge of the texture, the way the title asked for.
 *
 * Refusing to sample instead is not neutral: it hands the caller back the
 * vertex colour, so a pass whose coordinates reach the last texel by half a
 * texel gets a bright line down the edge of the screen. The dashboard's
 * resolve does exactly that -- its last column and last row, 1119 pixels of
 * white on a black frame, from a rounding step at the boundary.
 */
static uint32_t wrap_coord(uint32_t c, uint32_t size, uint32_t mode)
{
    /* Coordinates are signed: a bilinear tap one texel left of or above
     * texel 0 is -1, which must wrap to the far edge or clamp to 0 -- as an
     * unsigned value it clamped to the far edge instead. */
    int32_t sc = (int32_t)c, n = (int32_t)size;
    if (!size)
        return 0;
    /* A power-of-two size (every swizzled and DXT texture) wraps and
     * mirrors with a mask: for two's complement, sc & (n - 1) is the same
     * non-negative remainder as ((sc % n) + n) % n, without the divisions.
     * Four bilinear taps take eight of these per texel. */
    if ((size & (size - 1)) == 0 && (mode == 1 || mode == 2)) {
        if (mode == 1)
            return c & (size - 1);
        {
            uint32_t m = c & (2 * size - 1);
            return m < size ? m : 2 * size - 1 - m;
        }
    }
    if (mode == 1)                         /* wrap */
        return (uint32_t)(((sc % n) + n) % n);
    if (mode == 2) {                       /* mirror */
        int32_t m = ((sc % (2 * n)) + 2 * n) % (2 * n);
        return (uint32_t)(m < n ? m : 2 * n - 1 - m);
    }
    return sc < 0 ? 0u : (sc >= n ? size - 1 : c);   /* clamp, and the rest */
}

static uint32_t expand(uint32_t v, uint32_t bits)
{
    return d3d8_expand_channel(v, bits);
}

/* The linear format that decodes the same texels as a swizzled one.
 *
 * Swizzling changes where a texel lives, not what it says: A8R8G8B8 (0x06) and
 * LIN_A8R8G8B8 (0x12) are the same four bytes in the same order. So the whole
 * difference is the address calculation, and one of those lets every format
 * below serve both. Pairs read off the table in d3d8_xbox.h rather than
 * recalled -- the comment above this one is about getting exactly that wrong. */
static uint32_t linear_twin(uint32_t fmt)
{
    switch (fmt) {
    case 0x00: return 0x13;                /* L8        -> LIN_L8        */
    case 0x01: return 0x1B;                /* AY8       -> LIN_AY8       */
    case 0x02: return 0x10;                /* A1R5G5B5  -> LIN_A1R5G5B5  */
    case 0x03: return 0x1C;                /* X1R5G5B5  -> LIN_X1R5G5B5  */
    case 0x04: return 0x1D;                /* A4R4G4B4  -> LIN_A4R4G4B4  */
    case 0x05: return 0x11;                /* R5G6B5    -> LIN_R5G6B5    */
    case 0x06: return 0x12;                /* A8R8G8B8  -> LIN_A8R8G8B8  */
    case 0x07: return 0x1E;                /* X8R8G8B8  -> LIN_X8R8G8B8  */
    case 0x19: return 0x1F;                /* A8        -> LIN_A8        */
    /* Signed bump formats: the bytes of the colour format they share a
     * layout with, read as two's complement by the bump stage. */
    case 0x08: return 0x1E;                /* X8L8V8U8  -> X8R8G8B8 bytes */
    case 0x0D: return 0x12;                /* Q8W8V8U8  -> A8R8G8B8 bytes */
    case 0x09: return 0x18;                /* L6V5U5    -> LIN_L6V5U5    */
    case 0x0A: return 0x15;                /* V8U8      -> LIN_V8U8      */
    case 0x28: return 0x15;                /* G8B8      -> LIN_V8U8      */
    case 0x17: return 0x15;                /* LIN_G8B8  -> LIN_V8U8      */
    default:   return fmt;                 /* already linear, or unhandled */
    }
}

static int zbuf_word(uint32_t addr, uint32_t x, uint32_t y, uint32_t *word);

/* The sixteen decoded texels of DXT block (bx, by) of the image at `img`.
 *
 * Decoded blocks, direct-mapped by address. Every texel of a DXT texture
 * decodes its whole 4x4 block, and bilinear reads four neighbours that nearly
 * always share one -- this was a tenth of the executor's time. Keyed on the
 * block's bytes as well as its address, so a texture rewritten in place (a
 * render target reused, a streamed mip) never returns stale texels. The table
 * is per thread, so the pointer stays good until this thread's next call.
 */
static const uint32_t *dxt_block(const uint8_t *img, uint32_t fmt, uint32_t bx,
                                 uint32_t by, uint32_t width)
{
    static NV_TLS struct { uintptr_t key; uint32_t fmt; uint64_t raw[2];
                    uint32_t px[16]; } cache[4096];
    uint32_t bb = d3d8_format_dxt_block_bytes(fmt), bw = (width + 3) >> 2;
    const uint8_t *blk = img + ((size_t)by * bw + bx) * bb;
    uintptr_t key = (uintptr_t)blk;
    size_t slot = ((key / bb) ^ (key >> 16)) & 4095;
    uint64_t raw[2] = {0, 0};
    memcpy(raw, blk, bb);
    if (cache[slot].key != key || cache[slot].fmt != fmt
        || cache[slot].raw[0] != raw[0] || cache[slot].raw[1] != raw[1]) {
        d3d8_dxt_decode_block(blk, fmt, cache[slot].px);
        cache[slot].key = key;
        cache[slot].fmt = fmt;
        cache[slot].raw[0] = raw[0];
        cache[slot].raw[1] = raw[1];
    }
    return cache[slot].px;
}

/* Sample texel (u, v) of stage texture `t`; `face` offsets a cube map. */
static int sample_tex(const Texture *t, uint32_t face_offset,
                      uint32_t u, uint32_t v, uint32_t *argb)
{
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    const uint8_t *p;
    uint32_t fmt, base = t->offset + face_offset;

    if (!t->valid)
        return 0;
    /* BORDER (4) with FORMAT's border source set to "colour": texels outside
     * the image read SET_TEXTURE_BORDER_COLOR. Projected shadow maps rely on
     * it -- clamped instead, everything outside the projection takes the
     * edge texel and the shadow's frustum is drawn as a dark wedge.
     * (Coordinates are signed in unsigned: a negative one is >= the size.) */
    if (t->border_color
        && ((t->addr_u == 4 && u >= t->width) || (t->addr_v == 4 && v >= t->height))) {
        *argb = t->border;
        return 1;
    }
    u = wrap_coord(u, t->width,  t->addr_u);
    v = wrap_coord(v, t->height, t->addr_v);

    fmt = t->color;
    /* A D24S8 depth buffer read as a linear 32-bit colour texture, as a title
     * copies its shadow map: its depths are on the host, not in guest memory. */
    if ((fmt == 0x12 || fmt == 0x1E) && !face_offset && zbuf_word(base, u, v, argb)) {
        if (fmt == 0x1E)                            /* LIN_X8R8G8B8 */
            *argb |= 0xFF000000u;
        return 1;
    }
    if (d3d8_format_dxt_block_bytes(fmt)) {
        *argb = dxt_block(mem + base, fmt, u >> 2, v >> 2, t->width)[(v & 3) * 4 + (u & 3)];
        return 1;
    }
    if (d3d8_format_is_swizzled(fmt)) {
        /* Morton order: a texel's index is interleaved from x and y instead of
         * v*pitch + u, so index from the base of the image. The switch below
         * casts to each format's own width, which makes that index a texel
         * index for every one of them. */
        fmt = linear_twin(fmt);
        p = mem + base;
        u = swizzle_offset(u, v, t->width, t->height);
    } else {
        p = mem + base + (size_t)v * t->pitch;
    }

    switch (fmt) {

    /* 32-bit, alpha-red-green-blue in the dword. */
    case 0x12:                                      /* LIN_A8R8G8B8 */
        *argb = ((const uint32_t *)p)[u];
        return 1;
    case 0x1E:                                      /* LIN_X8R8G8B8 */
    case 0x14:                                      /* LIN_X8L8V8U8: L, V, U in R, G, B */
        *argb = ((const uint32_t *)p)[u] | 0xFF000000u;
        return 1;

    /* Signed bump maps, as the bump stage reads them: U in blue, V in green,
     * L in red, the signed fields left as raw bits (two's complement bytes). */
    case 0x15: {                                    /* LIN_V8U8 (= G8B8 bytes) */
        uint32_t t = ((const uint16_t *)p)[u];
        *argb = 0xFF000000u | (t & 0xFFFFu);
        return 1;
    }
    case 0x18: {                                    /* LIN_L6V5U5 */
        /* bit 15-11 U, 10-5 L, 4-0 V (d3d8_resources.c); each signed field
         * is a byte whose top bit is its sign, as the D3D11 upload makes it. */
        uint32_t t = ((const uint16_t *)p)[u];
        uint32_t uu = ((t >> 11) & 0x1Fu) << 3, vv = (t & 0x1Fu) << 3;
        uint32_t ll = expand((t >> 5) & 0x3Fu, 6);
        *argb = 0xFF000000u | (ll << 16) | (vv << 8) | uu;
        return 1;
    }

    /* 8-bit palette index, swizzled. Burnout 3 draws its logo and frontend
     * header art this way; without a case every such quad came out as the
     * unsupported-format fill, a white box where the logo should be. */
    case 0x0B:                                      /* SZ_I8_A8R8G8B8 */
        if (!t->palette)
            return 0;
        *argb = ((const uint32_t *)(mem + t->palette))[p[u]];
        return 1;

    /* 32-bit, other channel orders. The name gives the byte order from the
     * top of the dword down, so each is a permutation of the same four. */
    case 0x3F: {                                    /* LIN_A8B8G8R8 */
        uint32_t t = ((const uint32_t *)p)[u];
        *argb = (t & 0xFF00FF00u) | ((t & 0xFF) << 16) | ((t >> 16) & 0xFF);
        return 1;
    }
    case 0x40: {                                    /* LIN_B8G8R8A8 */
        uint32_t t = ((const uint32_t *)p)[u];
        *argb = ((t & 0xFFu) << 24)                 /* A, from the bottom */
              | (((t >>  8) & 0xFFu) << 16)         /* R */
              | (((t >> 16) & 0xFFu) <<  8)         /* G */
              |  ((t >> 24) & 0xFFu);               /* B, from the top */
        return 1;
    }
    case 0x41: {                                    /* LIN_R8G8B8A8 */
        uint32_t t = ((const uint32_t *)p)[u];
        *argb = ((t & 0xFFu) << 24) | (t >> 8);
        return 1;
    }

    /* 16-bit. */
    case 0x10: {                                    /* LIN_A1R5G5B5 */
        uint32_t t = ((const uint16_t *)p)[u];
        *argb = ((t & 0x8000u) ? 0xFF000000u : 0u)
              | (expand((t >> 10) & 0x1F, 5) << 16)
              | (expand((t >>  5) & 0x1F, 5) <<  8)
              |  expand( t        & 0x1F, 5);
        return 1;
    }
    case 0x1C: {                                    /* LIN_X1R5G5B5 */
        uint32_t t = ((const uint16_t *)p)[u];
        *argb = 0xFF000000u
              | (expand((t >> 10) & 0x1F, 5) << 16)
              | (expand((t >>  5) & 0x1F, 5) <<  8)
              |  expand( t        & 0x1F, 5);
        return 1;
    }
    case 0x11: {                                    /* LIN_R5G6B5 */
        uint32_t t = ((const uint16_t *)p)[u];
        *argb = 0xFF000000u
              | (expand((t >> 11) & 0x1F, 5) << 16)
              | (expand((t >>  5) & 0x3F, 6) <<  8)
              |  expand( t        & 0x1F, 5);
        return 1;
    }
    case 0x1D: {                                    /* LIN_A4R4G4B4 */
        uint32_t t = ((const uint16_t *)p)[u];
        *argb = (expand((t >> 12) & 0x0F, 4) << 24)
              | (expand((t >>  8) & 0x0F, 4) << 16)
              | (expand((t >>  4) & 0x0F, 4) <<  8)
              |  expand( t        & 0x0F, 4);
        return 1;
    }

    /* 8-bit. */
    case 0x13: {                                    /* LIN_L8 */
        uint32_t t = p[u];
        *argb = 0xFF000000u | (t << 16) | (t << 8) | t;
        return 1;
    }
    case 0x1F:                                      /* LIN_A8 */
        *argb = ((uint32_t)p[u] << 24) | 0x00FFFFFFu;
        return 1;
    case 0x1B:                                      /* LIN_AY8: one byte, all four */
        *argb = (uint32_t)p[u] * 0x01010101u;
        return 1;

    /* 4:2:2 packed YUV, two texels per four bytes.
     *
     * This is how a title hands over a decoded video frame, and without it
     * the frame falls through to `default` -- which returns 0, so the caller
     * paints the quad's vertex colour and the movie is a flat rectangle.
     *
     * The chroma pair is shared between an even texel and the one after it,
     * so the group is found by masking the bottom bit of the index. BT.601,
     * the same coefficients the D3D8 upload path converts with, so the two
     * paths agree rather than each having its own idea of the colour. */
    case 0x24:                                      /* LC_CR8YB8CB8YA8, YUY2 */
    case 0x25: {                                    /* LC_YB8CR8YA8CB8, UYVY */
        uint32_t yoff = (fmt == 0x24) ? 0u : 1u;
        const uint8_t *g = p + (size_t)(u & ~1u) * 2;
        int c  = (int)g[(u & 1u) ? 2 + yoff : yoff] - 16;
        int cu = (int)g[1 - yoff] - 128;
        int cv = (int)g[3 - yoff] - 128;
        int r = (298 * c + 409 * cv + 128) >> 8;
        int gg = (298 * c - 100 * cu - 208 * cv + 128) >> 8;
        int b = (298 * c + 516 * cu + 128) >> 8;
        if (r < 0) r = 0;
        if (r > 255) r = 255;
        if (gg < 0) gg = 0;
        if (gg > 255) gg = 255;
        if (b < 0) b = 0;
        if (b > 255) b = 255;
        *argb = 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)gg << 8)
              | (uint32_t)b;
        return 1;
    }

    default:
        return 0;
    }
}

static int sample_texture(uint32_t u, uint32_t v, uint32_t *argb)
{
    return sample_tex(&s_gpu.texs[0], 0, u, v, argb);
}

/* Write a bound texture out as a BMP, through the sampler rather than around it.
 *
 * "Which texture is this" is not answerable from an address and a format, and
 * it is the question behind most of the ones that matter -- is that a font
 * page or an icon atlas, did the swizzle decode, is the alpha inverted. Going
 * through sample_texture means the file shows exactly what the rasteriser
 * sees, so a decode bug appears here rather than only as a wrong-looking
 * triangle.
 *
 * ponytail: RGB only, alpha dropped. A glyph page is alpha and would come out
 * black, so alpha is composited onto mid-grey to stay legible; that is a
 * viewing choice, not a decode. One file per distinct texture, first use only.
 */
static void dump_texture_bmp(uint32_t seq)
{
    const char *prefix = getenv("RECOMP_TEX_DUMP");
    uint32_t w = s_gpu.texs[0].width, h = s_gpu.texs[0].height, x, y;
    uint32_t row_bytes, pad, filesz;
    uint8_t hdr[54];
    char path[512];
    FILE *f;

    if (!prefix || !w || !h || w > 4096 || h > 4096)
        return;
    row_bytes = w * 3;
    pad = (4 - (row_bytes & 3)) & 3;
    filesz = 54 + (row_bytes + pad) * h;

    snprintf(path, sizeof path, "%s%02u_%08X_fmt%02X.bmp",
             prefix, seq, s_gpu.texs[0].offset, s_gpu.texs[0].color);
    f = fopen(path, "wb");
    if (!f)
        return;
    memset(hdr, 0, sizeof hdr);
    hdr[0] = 'B'; hdr[1] = 'M';
    memcpy(hdr + 2, &filesz, 4);
    hdr[10] = 54; hdr[14] = 40;
    memcpy(hdr + 18, &w, 4);
    memcpy(hdr + 22, &h, 4);
    hdr[26] = 1; hdr[28] = 24;
    fwrite(hdr, 1, sizeof hdr, f);

    for (y = 0; y < h; y++) {
        for (x = 0; x < w; x++) {
            uint32_t argb = 0, a;
            uint8_t px[3];
            if (!sample_texture(x, h - 1 - y, &argb))
                argb = 0;
            a = (argb >> 24) & 0xFFu;
            /* over mid-grey, so an alpha-only page is visible either way */
            px[0] = (uint8_t)(((argb & 0xFFu) * a + 128u * (255u - a)) / 255u);
            px[1] = (uint8_t)((((argb >> 8) & 0xFFu) * a + 128u * (255u - a)) / 255u);
            px[2] = (uint8_t)((((argb >> 16) & 0xFFu) * a + 128u * (255u - a)) / 255u);
            fwrite(px, 1, 3, f);
        }
        if (pad) {
            static const uint8_t zero[3] = {0, 0, 0};
            fwrite(zero, 1, pad, f);
        }
    }
    fclose(f);
    fprintf(stderr, "  [TEXDUMP] %s (%ux%u fmt 0x%02X)\n",
            path, w, h, s_gpu.texs[0].color);
    fflush(stderr);
}

/* The surface, resolved once per batch.
 *
 * dma_resolve consults the contiguous arena's high-water mark and
 * surface_hits_image walks the image range; both were being done per pixel
 * -- dma_resolve twice -- which cost more than the rasterisation they
 * guarded. Neither answer can change inside a batch, because the colour
 * offset arrives as a method and a method cannot arrive mid-triangle.
 *
 * This is not a micro-optimisation for its own sake: the loader's video
 * paces on frames actually presented, so the rasteriser's throughput is the
 * playback rate. */
static uint8_t *s_surface;          /* host address of surface row 0 */

/* Element index of pixel (x, y) in the current colour surface, relative to
 * the `row` it sets: the row itself, or the surface base for a swizzled one. */
static inline size_t surface_index(int x, int y, uint8_t **row)
{
    if (s_swz_on) {
        *row = s_surface;
        return swizzle_deposit((uint32_t)x, s_swz_mx)
             | swizzle_deposit((uint32_t)y, s_swz_my);
    }
    *row = s_surface + (size_t)y * s_gpu.pitch;
    return (size_t)x;
}

static int surface_begin_batch(const uint8_t *mem)
{
    uint32_t base = dma_resolve(s_gpu.color_offset);

    surface_swizzle_update();

    if (surface_hits_image(base, (s_gpu.clip_y + s_gpu.clip_h) * s_gpu.pitch))
        return 0;
    s_surface = (uint8_t *)mem + base;
    return 1;
}

static uint32_t pack_color(const float c[4]);

/* The logic op in force, 0x1500 (CLEAR) .. 0x150F (SET), or 0 for none.
 * RECOMP_LOGIC_OP=1 turns them on; off, the default, they are ignored. */
static uint32_t logic_op(void)
{
    static int on = -1;

    if (on < 0) {
        const char *e = getenv("RECOMP_LOGIC_OP");
        on = e && *e && *e != '0';
    }
    if (!on || !(s_reg[0x17BC / 4] & 1)                  /* SET_LOGIC_OP_ENABLE */
        || (s_reg[0x17C0 / 4] & ~0xFu) != 0x1500)       /* SET_LOGIC_OP */
        return 0;
    return s_reg[0x17C0 / 4];
}

/* src and dst combined bit by bit. The GL enums count through the operations in
 * an order of their own, so each is its truth table: bit 3 says what becomes of
 * src 1 over dst 1, bit 2 of 1 over 0, bit 1 of 0 over 1, bit 0 of 0 over 0. */
static uint32_t logic_result(uint32_t op, uint32_t src, uint32_t dst)
{
    static const uint8_t table[16] = {
        0x0, 0x8, 0x4, 0xC, 0x2, 0xA, 0x6, 0xE,     /* CLEAR AND AND_REVERSE COPY AND_INVERTED NOOP XOR OR */
        0x1, 0x9, 0x5, 0xD, 0x3, 0xB, 0x7, 0xF,     /* NOR EQUIV INVERT OR_REVERSE COPY_INVERTED OR_INVERTED NAND SET */
    };
    uint32_t t = table[op & 0xF];

    return (t & 8 ? src & dst : 0) | (t & 4 ? src & ~dst : 0)
         | (t & 2 ? ~src & dst : 0) | (t & 1 ? ~src & ~dst : 0);
}

/* One GL blend factor, per channel (r g b a). */
static void blend_factor(uint32_t f, const float s[4], const float d[4],
                         float out[4])
{
    int k;
    for (k = 0; k < 4; k++) {
        float c = (float)((s_gpu.blend_color >> (k == 3 ? 24 : 16 - 8 * k))
                          & 0xFF) / 255.0f;
        switch (f) {
        case 0x0000: out[k] = 0.0f;            break;   /* ZERO                */
        case 0x0001: out[k] = 1.0f;            break;   /* ONE                 */
        case 0x0300: out[k] = s[k];            break;   /* SRC_COLOR           */
        case 0x0301: out[k] = 1.0f - s[k];     break;
        case 0x0302: out[k] = s[3];            break;   /* SRC_ALPHA           */
        case 0x0303: out[k] = 1.0f - s[3];     break;
        case 0x0304: out[k] = d[3];            break;   /* DST_ALPHA           */
        case 0x0305: out[k] = 1.0f - d[3];     break;
        case 0x0306: out[k] = d[k];            break;   /* DST_COLOR           */
        case 0x0307: out[k] = 1.0f - d[k];     break;
        case 0x0308: out[k] = k == 3 ? 1.0f : fminf(s[3], 1.0f - d[3]); break;
        case 0x8001: out[k] = c;               break;   /* CONSTANT_COLOR      */
        case 0x8002: out[k] = 1.0f - c;        break;
        case 0x8003: out[k] = (float)(s_gpu.blend_color >> 24) / 255.0f; break;
        case 0x8004: out[k] = 1.0f - (float)(s_gpu.blend_color >> 24) / 255.0f; break;
        default:     out[k] = f ? 1.0f : 0.0f; break;
        }
    }
}

/* Writes one pixel; 0 when it lies outside the surface and nothing was
 * written. The caller counts it: the rasteriser's workers count in their own
 * XfCount, because a counter that every worker bumps for every pixel keeps
 * its cache line, and the GPU state beside it, moving between cores. */
static int put_pixel_at(uint32_t bpp, int x, int y, uint32_t argb)
{
    uint8_t *row;
    size_t xi;

    if (x < (int)s_gpu.clip_x || x >= (int)(s_gpu.clip_x + s_gpu.clip_w))
        return 0;
    if (y < (int)s_gpu.clip_y || y >= (int)(s_gpu.clip_y + s_gpu.clip_h))
        return 0;
    /* A swizzled target is 1<<log on a side, whatever the clip says: past
     * it the swizzle index wraps onto other texels (xemu bounds it too). */
    if (s_swz_on && ((uint32_t)x >> ((s_gpu.format >> 16) & 0xF)
                     || (uint32_t)y >> ((s_gpu.format >> 24) & 0xF)))
        return 0;
    xi = surface_index(x, y, &row);
    uint32_t logic = logic_op(), src = argb;

    /* Blending, with the GL factor set and equations the NV2A takes.
     *
     * Only SRC_ALPHA / ONE_MINUS_SRC_ALPHA used to be honoured and every other
     * pair was written opaque. Menus never noticed; a race does: Burnout 3
     * finishes its 3D frame with screen-space passes that modulate or add
     * over the scene, and written opaque they paint the whole view over. */
    if (s_gpu.blend_enable
        && !(s_gpu.blend_sfactor == 1 && s_gpu.blend_dfactor == 0)) {
        uint32_t dst = 0xFF000000u;
        float sc[4], dc[4], sf[4], df[4], out[4];
        int k;
        if (bpp == 4) {
            dst = ((const uint32_t *)row)[xi];
        } else if (bpp == 2) {
            uint32_t t = ((const uint16_t *)row)[xi];
            dst = 0xFF000000u | ((t & 0xF800u) << 8) | ((t & 0x07E0u) << 5)
                | ((t & 0x001Fu) << 3);
        }
        for (k = 0; k < 4; k++) {           /* r g b a, 0..1 */
            int sh = k == 3 ? 24 : 16 - 8 * k;
            sc[k] = (float)((argb >> sh) & 0xFF) / 255.0f;
            dc[k] = (float)((dst  >> sh) & 0xFF) / 255.0f;
        }
        blend_factor(s_gpu.blend_sfactor, sc, dc, sf);
        blend_factor(s_gpu.blend_dfactor, sc, dc, df);
        for (k = 0; k < 4; k++) {
            float a = sc[k] * sf[k], b = dc[k] * df[k];
            switch (s_gpu.blend_equation) {
            case 0x800A: out[k] = a - b; break;               /* SUBTRACT     */
            case 0x800B: out[k] = b - a; break;               /* REV_SUBTRACT */
            case 0x8007: out[k] = fminf(sc[k], dc[k]); break; /* MIN          */
            case 0x8008: out[k] = fmaxf(sc[k], dc[k]); break; /* MAX          */
            default:     out[k] = a + b; break;               /* ADD          */
            }
        }
        argb = pack_color(out);
    }
    if (logic) {                            /* it takes the place of blending */
        uint32_t t = bpp == 4 ? ((const uint32_t *)row)[xi] : ((const uint16_t *)row)[xi];
        if (bpp != 4)
            t = ((t & 0xF800u) << 8) | ((t & 0x07E0u) << 5) | ((t & 0x001Fu) << 3);
        argb = logic_result(logic, src, t);
    }

    if (s_gpu.color_mask != 0x01010101u) {
        uint32_t keep = 0, old;
        if (!(s_gpu.color_mask & 0x01000000u)) keep |= 0xFF000000u;
        if (!(s_gpu.color_mask & 0x00010000u)) keep |= 0x00FF0000u;
        if (!(s_gpu.color_mask & 0x00000100u)) keep |= 0x0000FF00u;
        if (!(s_gpu.color_mask & 0x00000001u)) keep |= 0x000000FFu;
        if (keep == 0xFFFFFFFFu)
            return 1;
        if (bpp == 4) {
            old = ((const uint32_t *)row)[xi];
        } else {
            uint32_t t = ((const uint16_t *)row)[xi];
            old = ((t & 0xF800u) << 8) | ((t & 0x07E0u) << 5) | ((t & 0x001Fu) << 3);
        }
        argb = (argb & ~keep) | (old & keep);
    }
    if (bpp == 4) {
        ((uint32_t *)row)[xi] = argb;
    } else if (bpp == 2) {
        ((uint16_t *)row)[xi] = (uint16_t)(((argb >> 8) & 0xF800)
                                        | ((argb >> 5) & 0x07E0)
                                        | ((argb >> 3) & 0x001F));
    }
    return 1;
}

/* The brightest colour written so far, as the report prints it. */
static void note_pixel_max(uint32_t *max, uint32_t argb)
{
    if ((argb & 0x00FFFFFFu) > (*max & 0x00FFFFFFu))
        *max = argb;
}

/* put_pixel_at, counted straight into the executor's totals: for the paths
 * that only ever draw on the executor thread. */
static void put_pixel(uint8_t *mem, uint32_t bpp, int x, int y, uint32_t argb)
{
    (void)mem;
    if (put_pixel_at(bpp, x, y, argb)) {
        s_gpu.pixels++;
        note_pixel_max(&s_gpu.pixel_max, argb);
    }
}

/* Texture filtering for the CPU rasteriser. Both switches are per-title
 * opt-ins: off, the default, keeps the nearest texel for every title.
 *
 *   RECOMP_TEX_BILINEAR=1    four taps, blended
 *   RECOMP_TEX_ANISO=8|16    up to that many bilinear taps along the longer
 *                            texel gradient of the triangle; implies bilinear.
 *                            Any other value leaves it off.
 *
 * ponytail: no mip levels, so a minified texture is not blurred by level, only
 * averaged along its stretched axis. Add the level choice when a title needs it. */
static void tex_filter_config(int *bilinear, int *aniso)
{
    static int b = -1, n = -1;

    if (b < 0) {
        const char *e = getenv("RECOMP_TEX_BILINEAR");
        b = e && strcmp(e, "0") != 0;
    }
    if (n < 0) {
        const char *e = getenv("RECOMP_TEX_ANISO");
        int v = e ? atoi(e) : 0;
        n = v >= 16 ? 16 : v >= 8 ? 8 : 0;
    }
    *aniso = n;
    *bilinear = b || n;
}

/* Adds the bilinear blend around (su, sv), texel units, to acc[] (one sum per
 * ARGB channel, 65536 per tap). 0: a tap sampled nothing, so the caller keeps
 * the vertex colour. A tap off the edge goes through sample_tex, which wraps,
 * mirrors, clamps or reads the border colour as the title asked. */
static int bilinear_accum(float su, float sv, uint32_t acc[4])
{
    const Texture *t = &s_gpu.texs[0];
    float fx = su - 0.5f, fy = sv - 0.5f;
    int32_t x0 = (int32_t)floorf(fx), y0 = (int32_t)floorf(fy);
    uint32_t wx = (uint32_t)((fx - (float)x0) * 256.0f);
    uint32_t wy = (uint32_t)((fy - (float)y0) * 256.0f);
    uint32_t c[4], w[4], i, ch;

    if (wx > 255) wx = 255;
    if (wy > 255) wy = 255;
    if (!sample_tex(t, 0, (uint32_t)x0,       (uint32_t)y0,       &c[0])
     || !sample_tex(t, 0, (uint32_t)(x0 + 1), (uint32_t)y0,       &c[1])
     || !sample_tex(t, 0, (uint32_t)x0,       (uint32_t)(y0 + 1), &c[2])
     || !sample_tex(t, 0, (uint32_t)(x0 + 1), (uint32_t)(y0 + 1), &c[3]))
        return 0;
    w[0] = (256 - wx) * (256 - wy);
    w[1] = wx * (256 - wy);
    w[2] = (256 - wx) * wy;
    w[3] = wx * wy;
    for (ch = 0; ch < 4; ch++)
        for (i = 0; i < 4; i++)
            acc[ch] += ((c[i] >> (8 * ch)) & 0xFFu) * w[i];
    return 1;
}

/* The average of `taps` bilinear blends gathered in acc[]. */
static uint32_t filter_result(const uint32_t acc[4], uint32_t taps)
{
    uint32_t total = taps << 16, out = 0, ch;

    for (ch = 0; ch < 4; ch++)
        out |= ((acc[ch] + total / 2) / total) << (8 * ch);
    return out;
}

/* Taps for one pixel, from its texel gradients gx = (du, dv) per screen x and
 * gy per screen y. The longer one is the major axis and the shorter one sets
 * how stretched the footprint is. The taps spread over the major gradient,
 * centred on the pixel: start + i * step for i < the returned count. */
static uint32_t aniso_footprint(const float gx[2], const float gy[2],
                                uint32_t max_taps, float start[2], float step[2])
{
    float lx = sqrtf(gx[0] * gx[0] + gx[1] * gx[1]);
    float ly = sqrtf(gy[0] * gy[0] + gy[1] * gy[1]);
    const float *major = lx >= ly ? gx : gy;
    float longer = lx >= ly ? lx : ly, shorter = lx >= ly ? ly : lx;
    uint32_t n = 1;

    if (longer > 1e-6f) {
        float ratio = shorter > 1e-6f ? longer / shorter : (float)max_taps;
        n = ratio >= (float)max_taps ? max_taps : (uint32_t)ceilf(ratio);
        if (n < 1) n = 1;
    }
    step[0] = major[0] / (float)n;
    step[1] = major[1] / (float)n;
    start[0] = -0.5f * major[0] + 0.5f * step[0];
    start[1] = -0.5f * major[1] + 0.5f * step[1];
    return n;
}

/* The same for a triangle whose screen-to-texel mapping is affine: the
 * footprint is then the same everywhere in it, so it is worked out once.
 * `area` is the triangle's signed edge-function area. */
static uint32_t aniso_taps(const float a[2], const float b[2], const float c[2],
                           const float uv[3][2], float area, uint32_t max_taps,
                           float start[2], float step[2])
{
    float e1x = b[0] - a[0], e1y = b[1] - a[1];
    float e2x = c[0] - a[0], e2y = c[1] - a[1];
    float du1 = uv[1][0] - uv[0][0], du2 = uv[2][0] - uv[0][0];
    float dv1 = uv[1][1] - uv[0][1], dv2 = uv[2][1] - uv[0][1];
    float gx[2] = { (du1 * e2y - du2 * e1y) / area, (dv1 * e2y - dv2 * e1y) / area };
    float gy[2] = { (du2 * e1x - du1 * e2x) / area, (dv2 * e1x - dv1 * e2x) / area };

    return aniso_footprint(gx, gy, max_taps, start, step);
}

/* The host's depth and stencil buffers, see s_zbufs. */
#define NV_ZBUF_W 1280   /* 640x480 at 2x2 anti-aliasing */
#define NV_ZBUF_H 1024

/* The stencil test and its three operations. They run after the alpha test:
 * a pixel that is cut away leaves the stencil alone, whatever its depth. */
#define NV_STENCIL_KEEP 0x1E00u
typedef struct {
    uint32_t func, ref, func_mask, write_mask;
    uint32_t op[3];                  /* by XF_PASSES, XF_ZFAIL, XF_SFAIL */
} StencilState;
enum { XF_PASSES, XF_ZFAIL, XF_SFAIL };

static float *zbuf_current(uint8_t **stencil);

/* RECOMP_STENCIL, off by default: without it the CPU rasteriser has no stencil
 * test, as before. */
static int cpu_stencil(void)
{
    static int on = -1;

    if (on < 0) {
        const char *e = getenv("RECOMP_STENCIL");
        on = e && e[0] && e[0] != '0';
    }
    return on;
}

/* The bound surface's stencil bytes and the test's registers, or NULL with
 * SET_STENCIL_TEST_ENABLE off; a Z16 surface has no stencil. */
static uint8_t *stencil_begin(StencilState *st)
{
    uint8_t *s;

    if (!cpu_stencil() || !(s_reg[0x032C / 4] & 1) || ((s_gpu.format >> 4) & 0xF) == 1 || !zbuf_current(&s))
        return NULL;
    st->func = s_reg[0x0364 / 4];                    /* SET_STENCIL_FUNC */
    st->ref = s_reg[0x0368 / 4] & 0xFF;              /* SET_STENCIL_FUNC_REF */
    st->func_mask = s_reg[0x036C / 4] & 0xFF;        /* SET_STENCIL_FUNC_MASK */
    st->write_mask = s_reg[0x0360 / 4] & 0xFF;       /* SET_STENCIL_MASK */
    st->op[XF_SFAIL] = s_reg[0x0370 / 4];            /* SET_STENCIL_OP_FAIL */
    st->op[XF_ZFAIL] = s_reg[0x0374 / 4];            /* SET_STENCIL_OP_ZFAIL */
    st->op[XF_PASSES] = s_reg[0x0378 / 4];           /* SET_STENCIL_OP_ZPASS */
    return s;
}

static int stencil_pass(const StencilState *st, uint8_t stored)
{
    uint32_t r = st->ref & st->func_mask, v = stored & st->func_mask;

    switch (st->func) {
    case 0x200: return 0;                         /* NEVER    */
    case 0x201: return r <  v;                    /* LESS     */
    case 0x202: return r == v;                    /* EQUAL    */
    case 0x203: return r <= v;                    /* LEQUAL   */
    case 0x204: return r >  v;                    /* GREATER  */
    case 0x205: return r != v;                    /* NOTEQUAL */
    case 0x206: return r >= v;                    /* GEQUAL   */
    default:    return 1;                         /* ALWAYS   */
    }
}

static uint8_t stencil_result(const StencilState *st, int fate, uint8_t old)
{
    uint32_t v = old;

    switch (st->op[fate]) {
    case 0:      v = 0; break;                    /* ZERO      */
    case 0x1E01: v = st->ref; break;              /* REPLACE   */
    case 0x1E02: v += v < 0xFF; break;            /* INCR      */
    case 0x1E03: v -= v > 0; break;               /* DECR      */
    case 0x150A: v = ~v; break;                   /* INVERT    */
    case 0x8507: v++; break;                      /* INCR_WRAP */
    case 0x8508: v--; break;                      /* DECR_WRAP */
    default:     break;                           /* KEEP      */
    }
    return (uint8_t)((old & ~st->write_mask) | (v & st->write_mask));
}

/* Is p to q a top or left edge of a triangle with this signed area? */
static int xf_top_left(const float *p, const float *q, float area)
{
    float dx = q[0] - p[0], dy = q[1] - p[1];

    if (area < 0.0f) {
        dx = -dx;
        dy = -dy;
    }
    return dy < 0.0f || (dy == 0.0f && dx > 0.0f);
}

/* The three edges of (a, b, c), in the order of the edge functions w0..w2. A
 * pixel on an edge two triangles share is drawn by both, which a stencil that
 * counts must not see: there it belongs to the one whose top or left edge it
 * is. */
static void xf_own_edges(const float *a, const float *b, const float *c, float area, int own[3])
{
    own[0] = xf_top_left(a, b, area);
    own[1] = xf_top_left(b, c, area);
    own[2] = xf_top_left(c, a, area);
}

static int xf_not_owned(const int own[3], float w0, float w1, float w2)
{
    return (w0 == 0 && !own[0]) || (w1 == 0 && !own[1]) || (w2 == 0 && !own[2]);
}

/* Half-space fill. Barycentric edge functions rather than scanline slopes:
 * the same test decides both windings, so a title that emits clockwise
 * triangles does not silently render nothing. */
static void raster_triangle(const float a[2], const float b[2],
                            const float c[2], uint32_t argb,
                            const float uv[3][2])
{
    uint8_t *mem = (uint8_t *)xbox_GetMemoryOffset();
    uint32_t bpp = surface_bpp();
    float area;
    int minx, maxx, miny, maxy, x, y;
    int textured = uv && s_gpu.texs[0].valid;
    int bilinear = 0, aniso = 0;
    uint32_t taps = 1;
    float tap_start[2] = {0.0f, 0.0f}, tap_step[2] = {0.0f, 0.0f};
    StencilState st;
    uint8_t *sb;
    int own[3];

    if (bpp != 4 && bpp != 2)
        return;

    area = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
    if (area == 0.0f)
        return;                            /* degenerate */

    if (textured) {
        tex_filter_config(&bilinear, &aniso);
        if (aniso)
            taps = aniso_taps(a, b, c, uv, area, (uint32_t)aniso, tap_start, tap_step);
    }

    /* Where this batch writes. The same check the per-pixel path made, made
     * once: a surface address landing on the title's own image is no safer
     * one pixel at a time than 4.9 MB at once. */
    if (!surface_begin_batch(mem))
        return;

    minx = (int)floorf(fminf(a[0], fminf(b[0], c[0])));
    maxx = (int)ceilf (fmaxf(a[0], fmaxf(b[0], c[0])));
    miny = (int)floorf(fminf(a[1], fminf(b[1], c[1])));
    maxy = (int)ceilf (fmaxf(a[1], fmaxf(b[1], c[1])));

    if (minx < (int)s_gpu.clip_x) minx = (int)s_gpu.clip_x;
    if (miny < (int)s_gpu.clip_y) miny = (int)s_gpu.clip_y;
    if (maxx > (int)(s_gpu.clip_x + s_gpu.clip_w)) maxx = (int)(s_gpu.clip_x + s_gpu.clip_w);
    if (maxy > (int)(s_gpu.clip_y + s_gpu.clip_h)) maxy = (int)(s_gpu.clip_y + s_gpu.clip_h);
    if ((sb = stencil_begin(&st)) != NULL) {
        xf_own_edges(a, b, c, area, own);
        if (maxx > NV_ZBUF_W) maxx = NV_ZBUF_W;
        if (maxy > NV_ZBUF_H) maxy = NV_ZBUF_H;
    }
    if (minx >= maxx || miny >= maxy) {
        s_gpu.tris_skipped_offscreen++;
        return;
    }

    for (y = miny; y < maxy; y++) {
        for (x = minx; x < maxx; x++) {
            float px = (float)x + 0.5f, py = (float)y + 0.5f;
            float w0 = (b[0] - a[0]) * (py - a[1]) - (b[1] - a[1]) * (px - a[0]);
            float w1 = (c[0] - b[0]) * (py - b[1]) - (c[1] - b[1]) * (px - b[0]);
            float w2 = (a[0] - c[0]) * (py - c[1]) - (a[1] - c[1]) * (px - c[0]);
            if (!((w0 >= 0 && w1 >= 0 && w2 >= 0)
               || (w0 <= 0 && w1 <= 0 && w2 <= 0)))
                continue;
            if (s_wclip.on && window_clipped(x, y))
                continue;
            if (sb) {                      /* this path has no depth or alpha test */
                uint8_t *sp = &sb[(size_t)y * NV_ZBUF_W + x];
                int fate;

                if (xf_not_owned(own, w0, w1, w2))
                    continue;
                fate = stencil_pass(&st, *sp) ? XF_PASSES : XF_SFAIL;
                *sp = stencil_result(&st, fate, *sp);
                if (fate != XF_PASSES)
                    continue;
            }
            if (textured) {
                /* Barycentric, straight from the edge functions already
                 * computed: w1 is the area opposite a, w2 opposite b, w0
                 * opposite c, and the three sum to the whole triangle.
                 *
                 * No perspective divide. These are screen-space vertices with
                 * no w to divide by -- which is exactly the case a full-screen
                 * pass is, and the only case that reaches here. */
                uint32_t texel;
                float su = (w1 * uv[0][0] + w2 * uv[1][0] + w0 * uv[2][0]) / area;
                float sv = (w1 * uv[0][1] + w2 * uv[1][1] + w0 * uv[2][1]) / area;
                if (bilinear) {
                    /* Filtered: a negative coordinate is a tap off the edge
                     * and must reach sample_tex's addressing, not be clamped. */
                    uint32_t acc[4] = {0, 0, 0, 0}, i;
                    for (i = 0; i < taps; i++)
                        if (!bilinear_accum(su + tap_start[0] + (float)i * tap_step[0],
                                            sv + tap_start[1] + (float)i * tap_step[1], acc))
                            break;
                    if (i == taps) {
                        put_pixel(mem, bpp, x, y, filter_result(acc, taps));
                        continue;
                    }
                    put_pixel(mem, bpp, x, y, argb);
                    continue;
                }
                if (su < 0.0f) su = 0.0f;
                if (sv < 0.0f) sv = 0.0f;
                if (sample_texture((uint32_t)su, (uint32_t)sv, &texel)) {
                    put_pixel(mem, bpp, x, y, texel);
                    continue;
                }
            }
            put_pixel(mem, bpp, x, y, argb);
        }
    }
    s_gpu.tris_drawn++;
    note_drawn();
}

/* Attribute 3 is diffuse colour in every NV2A layout that sets one. Absent it,
 * white -- a visible wrong colour beats an invisible correct one during
 * bring-up. */
/* Which attribute carries the colour.
 *
 * Slot 3 is diffuse by convention and titles that follow it are read straight
 * from there. Half-Life 2 does not: its vertex is position, colour, texcoord
 * at stride 24, and the colour arrives in slot 5. So fall back to the format
 * rather than the slot number -- D3DCOLOR is the one attribute type that is
 * only ever a colour, which makes it a stronger signal than the convention. */
static const VertexAttr *color_attr(void)
{
    uint32_t a;

    if (s_gpu.attr[3].offset && s_gpu.attr[3].stride)
        return &s_gpu.attr[3];
    for (a = 0; a < NV_VERTEX_ATTRS; a++)
        if (s_gpu.attr[a].type == 0 && s_gpu.attr[a].size == 4
                && s_gpu.attr[a].offset && s_gpu.attr[a].stride)
            return &s_gpu.attr[a];
    return &s_gpu.attr[3];
}

/* Attribute 9 is texture coordinate 0 in the NV2A vertex layout, the same way
 * 0 is position and 3 is diffuse -- for a title that follows the convention.
 *
 * Half-Life 2 does not, in either place. Its menu and HUD vertex is position,
 * colour, texcoord at stride 24, with the colour in slot 5 and the texcoords
 * in slot 7, so reading slot 9 found nothing and every batch drew untextured.
 * That is invisible rather than wrong-looking: the menu paints a full-screen
 * quad and then draws its text over it, and with no sampling both come out
 * white, so the screen is blank white and nothing suggests the text was ever
 * drawn.
 *
 * Falling back to the format works because the three attributes of such a
 * vertex are distinguishable: position is float3, colour is D3DCOLOR, and a
 * float2 is a texture coordinate and nothing else.
 *
 * ponytail: takes the first float2 it finds, so a title with two texcoord sets
 * gets stage 0's -- which is what this single-texture rasteriser samples
 * anyway. Multi-texture wants the D3D11 translator, not another heuristic. */
static const VertexAttr *texcoord_attr(void)
{
    uint32_t a;

    if (s_gpu.attr[9].offset && s_gpu.attr[9].stride)
        return &s_gpu.attr[9];
    for (a = 0; a < NV_VERTEX_ATTRS; a++)
        if (s_gpu.attr[a].type == 2 && s_gpu.attr[a].size == 2
                && s_gpu.attr[a].offset && s_gpu.attr[a].stride)
            return &s_gpu.attr[a];
    return &s_gpu.attr[9];
}

/* Texel coordinates, whichever convention the title used.
 *
 * The two are not interchangeable and the format decides which is in force: a
 * swizzled texture is addressed in [0,1], a linear one in texels. Both are
 * scaled to texels here so that everything downstream -- the barycentric
 * interpolation and the sampler -- works in one unit.
 *
 * This mattered the moment swizzled formats became samplable. Normalised
 * coordinates truncated to a texel index land on texel 0 for any coordinate
 * below 1.0, so a whole quad sampled a single texel and came out flat: the
 * background painted one near-black colour, which looks like a texture that
 * decoded wrong rather than one that was never indexed. */
static int fetch_texcoord(uint32_t index, float out[2])
{
    float t[4];

    if (!fetch_attr(texcoord_attr(), index, t))
        return 0;
    out[0] = t[0];
    out[1] = t[1];
    if (tex_size_from_format(s_gpu.texs[0].color)) {
        out[0] *= (float)s_gpu.texs[0].width;
        out[1] *= (float)s_gpu.texs[0].height;
    }
    return 1;
}

static uint32_t vertex_color(uint32_t index)
{
    float c[4];

    if (!fetch_attr(color_attr(), index, c))
        return 0xFFFFFFFFu;
    return ((uint32_t)(c[3] * 255.0f) << 24)
         | ((uint32_t)(c[0] * 255.0f) << 16)
         | ((uint32_t)(c[1] * 255.0f) <<  8)
         |  (uint32_t)(c[2] * 255.0f);
}

/* ---- Fixed-function transform and lighting --------------------------------
 *
 * With TRANSFORM_EXECUTION_MODE on "fixed" (not "program") and a composite
 * matrix uploaded, attribute 0 is an object-space position and the hardware
 * computes
 *     clip[i] = sum_j M[4i+j] * pos[j]
 * with the 16 floats in the order the methods deliver them (translation in
 * M[3], M[7], M[11]; X-Men Legends' menu matrix ends in the row 0 0 0 1), then
 *     screen = clip.xyz / clip.w + viewport offset (c[59]).
 * The composite matrix carries the viewport scale for the *logical* surface;
 * with anti-aliasing the result is scaled up to the real surface.
 *
 * The result is handed on in the same shape a vertex program produces
 * (Nv2aVshOutput, position already in screen space, w the clip w), so a
 * fixed-function batch shares the program path's near-plane clipping,
 * texturing, combiners and depth buffer.
 *
 * Texture generation's linear modes, fog, the rest of the lighting and skinning
 * each have their own switch (RECOMP_FFP_TEXGEN, _FOG, _LIGHTING, _SKINNING).
 * Points are drawn by raster_xf_point(). */

/* Is this batch transformed by the fixed-function unit? Where its vertices
 * come from (arrays, INLINE_ARRAY, SET_VERTEX) makes no difference. */
static int batch_is_ffp(void)
{
    return s_gpu.composite_set && (s_gpu.xf_mode & 3) != 2;
}

/* Fixed-function vertex lighting (SET_LIGHTING_ENABLE).
 *
 * With lighting on, the diffuse colour the combiners see is computed per
 * vertex from the normal and up to eight lights; the vertex's own colour
 * stream is ignored unless SET_COLOR_MATERIAL routes it in. Using the colour
 * stream anyway is what drew every lit mesh -- characters, streets -- black.
 *
 * XDK D3D pre-multiplies material into the light colours and folds
 * emission + material ambient * global ambient into SCENE_AMBIENT_COLOR, so
 * the hardware sum is simply
 *   colour = scene_ambient + sum_i atten_i * (ambient_i + diffuse_i * max(0, N.L_i)
 *                                             + specular_i * curve(N.H_i))
 * with alpha from SET_MATERIAL_ALPHA. With emission or ambient taken from the
 * vertex, D3D puts what its colour is multiplied by into SET_MATERIAL_EMISSION
 * instead: 1, or the global ambient. Everything is in eye space.
 * Skinned vertices come from ffp_skinned_vertex(). */
#define NV_LIGHTS 8

/* RECOMP_STRIP_ALT_WINDING, off by default: emit every odd triangle of a
 * triangle strip with its first two vertices swapped, so all of a strip's
 * triangles wind the same way, as a strip does on hardware. Left alone the
 * executor emits (i, i+1, i+2) for every i, so a back end that culls or lights
 * two-sided from the winding drops or back-lights every second triangle. */
static int strip_alt_winding(void)
{
    static int on = -1;

    if (on < 0) {
        const char *e = getenv("RECOMP_STRIP_ALT_WINDING");
        on = e && strcmp(e, "0") != 0;
    }
    return on;
}

/* RECOMP_FFP_FLIP_NORMALS: a compatibility option, off by default. See
 * ffp_eye(). */
static int ffp_flip_normals(void)
{
    static int on = -1;

    if (on < 0)
        on = xbox_EnvOn("RECOMP_FFP_FLIP_NORMALS");
    return on;
}

/* RECOMP_FFP_LIGHTING, off by default: the rest of the lighting unit, and back colours.
 * Without it lit_color() lights a vertex, as before. */
static int ffp_lighting(void)
{
    static int on = -1;

    if (on < 0) {
        const char *e = getenv("RECOMP_FFP_LIGHTING");
        on = e && e[0] && e[0] != '0';
    }
    return on;
}

/* The lighting without the switch: ambient and diffuse terms alone, normals
 * through the model-view matrix. */
static int lit_color(uint32_t index, float out[4])
{
    const float *mv = (const float *)&s_reg[0x0480 / 4];
    float pos[4], nrm[4], vc[4], e[3], n[3], len;
    uint32_t mask = s_reg[0x03BC / 4], colmat = s_reg[0x0298 / 4], from;
    int i, have_vc;

    if (!s_reg[0x0314 / 4] || !s_gpu.attr[2].size)
        return 0;
    if (!fetch_attr(&s_gpu.attr[0], index, pos)
     || !fetch_attr(&s_gpu.attr[2], index, nrm))
        return 0;
    have_vc = fetch_attr(color_attr(), index, vc);

    for (i = 0; i < 3; i++) {
        e[i] = mv[4 * i] * pos[0] + mv[4 * i + 1] * pos[1]
             + mv[4 * i + 2] * pos[2] + mv[4 * i + 3];
        n[i] = mv[4 * i] * nrm[0] + mv[4 * i + 1] * nrm[1]
             + mv[4 * i + 2] * nrm[2];
    }
    len = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (len > 1e-8f) { n[0] /= len; n[1] /= len; n[2] /= len; }
    /* Optional (RECOMP_FFP_FLIP_NORMALS): light the side the viewer sees.
     * Some meshes carry normals that face away from the camera (X-Men
     * Legends' streets and sidewalks: authentic file data, drawn with culling
     * off), and lighting them as stored leaves only the light's ambient term
     * -- black ground. Flipping a normal that points away from the eye is
     * two-sided lighting with the back material equal to the front one.
     * This is NOT hardware behaviour: it applies even when the title left
     * two-sided lighting off (NV097_SET_TWO_SIDE_LIGHT_EN, method 0x17C4,
     * which X-Men Legends writes as 0), and how the hardware makes such a mesh
     * look right is not established. So it is a compatibility option a game
     * project turns on for meshes it has seen need it, and off otherwise, so
     * it cannot change how any other title is lit.
     * ponytail: per vertex, not per face; exact for flat ground, a vertex on
     * a silhouette may pick the other side. */
    if (ffp_flip_normals() && n[0] * e[0] + n[1] * e[1] + n[2] * e[2] > 0.0f) {
        n[0] = -n[0]; n[1] = -n[1]; n[2] = -n[2];
    }

    out[0] = reg_f(0x0A10); out[1] = reg_f(0x0A14); out[2] = reg_f(0x0A18);
    /* COLOR_MATERIAL, emission (bits 0-1) and ambient (2-3): 1 is the vertex's
     * diffuse colour, 2 its specular one. */
    from = (colmat >> 2) & 3 ? (colmat >> 2) & 3 : colmat & 3;
    if (from) {
        float c[4];

        if (from == 1 ? have_vc : fetch_attr(&s_gpu.attr[4], index, c))
            for (i = 0; i < 3; i++)
                out[i] += reg_f(0x03A8u + 4 * (uint32_t)i) * (from == 1 ? vc[i] : c[i]);
    }
    for (i = 0; i < NV_LIGHTS; i++) {
        uint32_t kind = (mask >> (2 * i)) & 3, b = 0x1000 + (uint32_t)i * 0x80;
        float l[3], att = 1.0f, ndl, amb[3], dif[3];
        int k;

        if (!kind)
            continue;
        if (kind == 1) {                                    /* infinite */
            l[0] = reg_f(b + 0x34); l[1] = reg_f(b + 0x38); l[2] = reg_f(b + 0x3C);
        } else {                                            /* local / spot */
            float d;
            l[0] = reg_f(b + 0x5C) - e[0];
            l[1] = reg_f(b + 0x60) - e[1];
            l[2] = reg_f(b + 0x64) - e[2];
            d = sqrtf(l[0] * l[0] + l[1] * l[1] + l[2] * l[2]);
            if (d > reg_f(b + 0x24) && reg_f(b + 0x24) > 0.0f)
                continue;                                   /* out of range */
            if (d > 1e-8f) { l[0] /= d; l[1] /= d; l[2] /= d; }
            att = reg_f(b + 0x68) + reg_f(b + 0x6C) * d + reg_f(b + 0x70) * d * d;
            att = att > 1e-8f ? 1.0f / att : 1.0f;
        }
        ndl = n[0] * l[0] + n[1] * l[1] + n[2] * l[2];
        if (ndl < 0.0f) ndl = 0.0f;
        for (k = 0; k < 3; k++) {
            amb[k] = reg_f(b + 0x00 + 4 * k);
            dif[k] = reg_f(b + 0x0C + 4 * k);
            /* COLOR_MATERIAL: 1 in the ambient (bits 2-3) or diffuse (bits
             * 4-5) field takes that material colour from the vertex. */
            if (have_vc && ((colmat >> 2) & 3) == 1) amb[k] *= vc[k];
            if (have_vc && ((colmat >> 4) & 3) == 1) dif[k] *= vc[k];
            out[k] += att * (amb[k] + dif[k] * ndl);
        }
    }
    out[3] = (have_vc && ((colmat >> 4) & 3) == 1) ? vc[3] : reg_f(0x03B4);
    for (i = 0; i < 4; i++)
        out[i] = out[i] < 0.0f ? 0.0f : out[i] > 1.0f ? 1.0f : out[i];
    return 1;
}

static float dot3(const float *a, const float *b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static void normalize3(float v[3])
{
    float len = sqrtf(dot3(v, v));

    if (len > 1e-8f) { v[0] /= len; v[1] /= len; v[2] /= len; }
}

static void reg_vec3(uint32_t method, float v[3])
{
    v[0] = reg_f(method); v[1] = reg_f(method + 4); v[2] = reg_f(method + 8);
}

/* The unit's stand-in for a power: (x + L) / (M x + N), which the driver fits
 * to the exponent it wants. `at` is the method of L; M and N follow it. */
static float ffp_curve(uint32_t at, float x, float top)
{
    float l = reg_f(at), d = reg_f(at + 4) * x + reg_f(at + 8);

    if (!(x > -l) || d < 0.0f)
        return 0.0f;
    if (x + l > top * d)                             /* d may be 0 */
        return top;
    return (x + l) / d;
}

/* SET_LIGHT_CONTROL (0x0294) */
#define LIGHT_CONTROL_SEPARATE_SPECULAR   0x00000001u
#define LIGHT_CONTROL_LOCAL_EYE           0x00010000u
#define LIGHT_CONTROL_ALPHA_FROM_SPECULAR 0x00020000u

/* Where one side's state sits. A light's ambient, diffuse and specular colours
 * are 12 bytes each from `light`, one light every `stride`. */
typedef struct {
    uint32_t light, stride, scene, emission, alpha, power, source_shift;
    float    sign;                                   /* of the normal */
} FfpSide;
static const FfpSide ffp_front = { 0x1000, 0x80, 0x0A10, 0x03A8, 0x03B4, 0x09E0, 0,  1.0f };
static const FfpSide ffp_back  = { 0x0C00, 0x40, 0x17A0, 0x17B0, 0x17AC, 0x1E28, 8, -1.0f };

/* Light one side of a vertex at `e` with the normal `nor`, both in eye space:
 * `diffuse` is the sum with its alpha, `specular` the highlights alone. vc[1]
 * and vc[2] are the vertex's own diffuse and specular colours, which
 * SET_COLOR_MATERIAL may multiply into any term. */
static void ffp_light_side(const FfpSide *side, const float e[3], const float nor[3],
                           const float vc[3][4], float diffuse[4], float specular[3])
{
    uint32_t mask = s_reg[0x03BC / 4], control = s_reg[0x0294 / 4];
    uint32_t src = s_reg[0x0298 / 4] >> side->source_shift;
    const float *emission, *ambient, *dif_by, *spc_by;
    float n[3], to_eye[3] = { 0 }, by[3];
    uint32_t from[4];
    int i, k;

    for (i = 0; i < 4; i++) {               /* emission, ambient, diffuse, specular */
        from[i] = (src >> (2 * i)) & 3u;
        if (from[i] == 3)
            from[i] = 0;
    }
    emission = vc[from[0]]; ambient = vc[from[1]];
    dif_by = vc[from[2]]; spc_by = vc[from[3]];
    for (k = 0; k < 3; k++)
        n[k] = side->sign * nor[k];
    if (control & LIGHT_CONTROL_LOCAL_EYE) {
        float w = reg_f(0x0A5C);                     /* SET_EYE_POSITION */

        reg_vec3(0x0A50, to_eye);
        for (k = 0; k < 3; k++)
            to_eye[k] = to_eye[k] / (w != 0.0f ? w : 1.0f) - e[k];
        normalize3(to_eye);
    }

    /* The driver folds emission and ambient into the scene's ambient, unless
     * the vertex supplies one: then the emission register holds what that
     * colour is multiplied by. With both from the vertex nothing is left for
     * the scene's register, and the emission colour comes in as it is. */
    reg_vec3(side->scene, diffuse);
    reg_vec3(side->emission, by);
    for (k = 0; k < 3; k++) {
        if (from[0] && from[1])
            diffuse[k] = emission[k] + ambient[k] * by[k];
        else if (from[0] || from[1])
            diffuse[k] += (from[0] ? emission[k] : ambient[k]) * by[k];
        specular[k] = 0.0f;
    }
    diffuse[3] = from[2] ? dif_by[3] : reg_f(side->alpha);

    for (i = 0; i < NV_LIGHTS; i++) {
        uint32_t kind = (mask >> (2 * i)) & 3, b = 0x1000 + (uint32_t)i * 0x80;
        uint32_t colour = side->light + (uint32_t)i * side->stride;
        float l[3], half[3], amb[3], dif[3], spc[3], att = 1.0f, ndl, ndh, pf = 0.0f;

        if (!kind)
            continue;
        if (kind == 1) {                                    /* infinite */
            reg_vec3(b + 0x34, l);
            reg_vec3(b + 0x28, half);
            normalize3(l);
            if (control & LIGHT_CONTROL_LOCAL_EYE) {
                for (k = 0; k < 3; k++)
                    half[k] = l[k] + to_eye[k];
                normalize3(half);
            }
        } else {                                            /* local, spot */
            float d;

            reg_vec3(b + 0x5C, l);
            for (k = 0; k < 3; k++)
                l[k] -= e[k];
            d = sqrtf(dot3(l, l));
            if (d > reg_f(b + 0x24) && reg_f(b + 0x24) > 0.0f)
                continue;                                   /* out of range */
            normalize3(l);
            att = reg_f(b + 0x68) + reg_f(b + 0x6C) * d + reg_f(b + 0x70) * d * d;
            att = att > 1e-8f ? 1.0f / att : 1.0f;
            for (k = 0; k < 3; k++)
                half[k] = l[k] + to_eye[k];
            normalize3(half);
            if (kind == 3) {                                /* the cone */
                float dir[3], in;

                reg_vec3(b + 0x4C, dir);
                in = dot3(dir, l) + reg_f(b + 0x58);
                att *= in <= 0.0f ? 0.0f : in >= 1.0f ? 1.0f : ffp_curve(b + 0x40, in, 1.0f);
            }
        }
        ndl = dot3(n, l);
        ndh = dot3(n, half);
        if (ndl < 0.0f) ndl = 0.0f;
        if (ndh < 0.0f) ndh = 0.0f;
        if (ndl > 0.0f && s_reg[0x03B8 / 4])                /* SET_SPECULAR_ENABLE */
            pf = ffp_curve(side->power, ndh, 10000.0f);
        reg_vec3(colour, amb);
        reg_vec3(colour + 0x0C, dif);
        reg_vec3(colour + 0x18, spc);
        for (k = 0; k < 3; k++) {
            diffuse[k] += att * (amb[k] * ambient[k] + dif[k] * dif_by[k] * ndl);
            specular[k] += att * spc[k] * spc_by[k] * pf;
        }
    }
}

/* The vertex in eye space: its position, and its normal, 0 without one. */
static int ffp_eye(uint32_t index, float e[3], float n[3])
{
    const float *mv = (const float *)&s_reg[0x0480 / 4];
    const float *inv = (const float *)&s_reg[0x0580 / 4];
    float pos[4], nrm[4], w;
    int i;

    if (!s_gpu.attr[2].size || !fetch_attr(&s_gpu.attr[0], index, pos)
     || !fetch_attr(&s_gpu.attr[2], index, nrm))
        return 0;
    /* The normals' matrix is the inverse model-view, whose rows arrive ready to
     * use. A title that never sent one gets the model-view matrix itself, which
     * is the same thing for a rotation. */
    for (i = 0; i < 12 && inv[i] == 0.0f; i++)
        ;
    if (i == 12)
        inv = mv;
    w = mv[12] * pos[0] + mv[13] * pos[1] + mv[14] * pos[2] + mv[15] * pos[3];
    if (fabsf(w) <= 1e-8f)
        w = 1.0f;
    for (i = 0; i < 3; i++) {
        e[i] = (mv[4 * i] * pos[0] + mv[4 * i + 1] * pos[1]
              + mv[4 * i + 2] * pos[2] + mv[4 * i + 3] * pos[3]) / w;
        n[i] = dot3(&inv[4 * i], nrm);
    }
    if (s_reg[0x03A4 / 4])                           /* SET_NORMALIZATION_ENABLE */
        normalize3(n);
    /* Optional (RECOMP_FFP_FLIP_NORMALS): light the side the viewer sees.
     * Some meshes carry normals that face away from the camera (X-Men
     * Legends' streets and sidewalks: authentic file data, drawn with culling
     * off), and lighting them as stored leaves only the light's ambient term
     * -- black ground. Flipping a normal that points away from the eye is
     * two-sided lighting with the back material equal to the front one.
     * This is NOT hardware behaviour: it applies even when the title left
     * two-sided lighting off (NV097_SET_TWO_SIDE_LIGHT_EN, method 0x17C4,
     * which X-Men Legends writes as 0), and how the hardware makes such a mesh
     * look right is not established. So it is a compatibility option a game
     * project turns on for meshes it has seen need it, and off otherwise, so
     * it cannot change how any other title is lit.
     * ponytail: per vertex, not per face; exact for flat ground, a vertex on
     * a silhouette may pick the other side. */
    if (ffp_flip_normals() && dot3(n, e) > 0.0f)
        for (i = 0; i < 3; i++)
            n[i] = -n[i];
    return 1;
}

/* The colours a fixed-function vertex leaves with: diffuse and specular (which
 * the note above batch_is_ffp() still calls missing), and those of its back side
 * with two-sided lighting. */
static void ffp_colors(uint32_t index, Nv2aVshOutput *out)
{
    const uint32_t control = s_reg[0x0294 / 4];
    const int highlights = s_reg[0x03B8 / 4] != 0;   /* SET_SPECULAR_ENABLE */
    float vc[3][4] = { { 1, 1, 1, 1 } }, e[3], n[3], spec[3];
    int lit = s_reg[0x0314 / 4] && ffp_eye(index, e, n), side, k;

    if (!fetch_attr(color_attr(), index, vc[1]))
        vc[1][0] = vc[1][1] = vc[1][2] = vc[1][3] = 1.0f;
    if (s_gpu.attr[4].size)
        fetch_attr(&s_gpu.attr[4], index, vc[2]);
    else                                             /* no array: its current value */
        memcpy(vc[2], s_gpu.imm_attr[4], sizeof vc[2]);

    for (side = 0; side < (s_reg[0x17C4 / 4] ? 2 : 1); side++) {
        float *d0 = side ? out->b0 : out->d0, *d1 = side ? out->b1 : out->d1;

        spec[0] = spec[1] = spec[2] = 0.0f;
        d1[0] = d1[1] = d1[2] = 0.0f;
        d1[3] = 1.0f;
        if (!lit && side) {                          /* black without lighting */
            memcpy(d0, d1, sizeof out->b0);
            continue;
        }
        if (lit)
            ffp_light_side(side ? &ffp_back : &ffp_front, e, n,
                           (const float (*)[4])vc, d0, spec);
        else
            memcpy(d0, vc[1], sizeof vc[1]);
        if (highlights) {
            const float *from = lit && (control & LIGHT_CONTROL_SEPARATE_SPECULAR) ? spec : vc[2];

            for (k = 0; k < 3; k++) {
                d1[k] = from[k];
                if (from != spec)
                    d0[k] += spec[k];
            }
            if (control & LIGHT_CONTROL_ALPHA_FROM_SPECULAR)
                d1[3] = vc[2][3];
        }
        for (k = 0; k < 4; k++) {
            d0[k] = d0[k] < 0.0f ? 0.0f : d0[k] > 1.0f ? 1.0f : d0[k];
            d1[k] = d1[k] < 0.0f ? 0.0f : d1[k] > 1.0f ? 1.0f : d1[k];
        }
    }
}

#define TEXGEN_SPHERE      0x2402u
#define TEXGEN_NORMAL      0x8511u
#define TEXGEN_REFLECTION  0x8512u
#define TEXGEN_EYE_LINEAR     0x2400u
#define TEXGEN_OBJECT_LINEAR  0x2401u

/* RECOMP_FFP_TEXGEN, off by default: the linear modes, Q and the infinite viewer.
 * Without it those coordinates stay the stream's and the viewer is local. */
static int ffp_texgen(void)
{
    static int on = -1;

    if (on < 0) {
        const char *e = getenv("RECOMP_FFP_TEXGEN");
        on = e && e[0] && e[0] != '0';
    }
    return on;
}

/* A linear mode's coordinate: the vertex's position, in eye space or its own,
 * against SET_TEXGEN_PLANE_S, T, R or Q, four floats each. The stream's
 * coordinate stays for a vertex that cannot be read. */
static void texgen_linear(uint32_t index, uint32_t st, uint32_t i, int eye, float *out)
{
    const float *mv = (const float *)&s_reg[0x0480 / 4];
    const float *pl = (const float *)&s_reg[(0x0840 + 64 * st + 16 * i) / 4];
    float pos[4], p[4];
    int k;

    if (!fetch_attr(&s_gpu.attr[0], index, pos))
        return;
    for (k = 0; k < 4; k++)
        p[k] = !eye ? pos[k] : mv[4 * k] * pos[0] + mv[4 * k + 1] * pos[1]
                             + mv[4 * k + 2] * pos[2] + mv[4 * k + 3] * pos[3];
    *out = pl[0] * p[0] + pl[1] * p[1] + pl[2] * p[2] + pl[3] * p[3];
}

/* SET_TEXGEN_S, T, R and Q, which take OpenGL's values: what the position, or
 * the normal and the view direction in eye space, make of a coordinate in place
 * of the stream's. Q has the linear modes alone, and R no sphere map. */
static void texture_generation(uint32_t index, Nv2aVshOutput *out)
{
    const float *mv = (const float *)&s_reg[0x0480 / 4];
    const float *inv = (const float *)&s_reg[0x0580 / 4];    /* the normals' matrix */
    float n[3] = { 0 }, r[3] = { 0 }, s[3] = { 0 };
    uint32_t st, i;
    int known = 0;                         /* -1: this vertex has no normal */

    for (st = 0; st < 4; st++) {
        const uint32_t *mode = &s_reg[(0x03C0 + 16 * st) / 4];

        for (i = 0; i < 4; i++) {
            if (mode[i] == TEXGEN_EYE_LINEAR || mode[i] == TEXGEN_OBJECT_LINEAR) {
                if (ffp_texgen())
                    texgen_linear(index, st, i, mode[i] == TEXGEN_EYE_LINEAR, &out->tex[st][i]);
                continue;
            }
            if (i == 3 || known < 0
                || (mode[i] != TEXGEN_NORMAL && mode[i] != TEXGEN_REFLECTION
                    && (mode[i] != TEXGEN_SPHERE || i == 2)))
                continue;
            if (!known) {
                float pos[4], nrm[4], u[3], len, d;
                int k;

                if (!fetch_attr(&s_gpu.attr[0], index, pos)
                    || !fetch_attr(&s_gpu.attr[2], index, nrm)) {
                    known = -1;
                    continue;
                }
                for (k = 0; k < 3; k++) {
                    u[k] = mv[4 * k] * pos[0] + mv[4 * k + 1] * pos[1]
                         + mv[4 * k + 2] * pos[2] + mv[4 * k + 3] * pos[3];
                    n[k] = inv[4 * k] * nrm[0] + inv[4 * k + 1] * nrm[1]
                         + inv[4 * k + 2] * nrm[2];
                }
                len = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                if (s_reg[0x03A4 / 4] && len > 1e-8f)    /* SET_NORMALIZATION_ENABLE */
                    for (k = 0; k < 3; k++)
                        n[k] /= len;
                if (s_reg[0x09CC / 4] == 1 && ffp_texgen()) {   /* SET_TEXGEN_VIEW_MODEL: */
                    u[0] = u[1] = 0.0f;                  /* an infinite viewer looks */
                    u[2] = 1.0f;                         /* along z everywhere */
                }
                len = sqrtf(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
                if (len > 1e-8f)
                    for (k = 0; k < 3; k++)
                        u[k] /= len;
                d = 2.0f * (n[0] * u[0] + n[1] * u[1] + n[2] * u[2]);
                for (k = 0; k < 3; k++)
                    r[k] = u[k] - d * n[k];
                len = 2.0f * sqrtf(r[0] * r[0] + r[1] * r[1] + (r[2] + 1.0f) * (r[2] + 1.0f));
                for (k = 0; k < 2; k++)
                    s[k] = (len > 1e-8f ? r[k] / len : 0.0f) + 0.5f;
                known = 1;
            }
            out->tex[st][i] = mode[i] == TEXGEN_NORMAL ? n[i]
                            : mode[i] == TEXGEN_REFLECTION ? r[i] : s[i];
        }
    }
}

/* RECOMP_FFP_FOG, off by default: fog for fixed-function batches. Without it
 * every such vertex is at distance 0, which most titles' parameters turn into
 * no fog; with it, a title that fogs its scenery that way gets its fog. */
static int ffp_fog(void)
{
    static int on = -1;

    if (on < 0) {
        const char *e = getenv("RECOMP_FFP_FOG");
        on = e && e[0] && strcmp(e, "0") != 0;
    }
    return on;
}

/* Attribute `a`, or its current value where it has no array. */
static void ffp_fog_input(uint32_t a, uint32_t index, float v[4])
{
    if (s_gpu.attr[a].size)
        fetch_attr(&s_gpu.attr[a], index, v);
    else
        memcpy(v, s_gpu.imm_attr[a], sizeof s_gpu.imm_attr[a]);
}

/* The distance SET_FOG_GEN_MODE makes of a vertex, which fog_factor() turns
 * into a factor as it does a program's oFog. */
static float ffp_fog_distance(uint32_t index)
{
    const float *mv = (const float *)&s_reg[0x0480 / 4];
    const float *plane = nv2a_vsh_constant(57);              /* SET_FOG_PLANE */
    float v[4], e[4], d;
    int i;

    switch (s_reg[0x02A0 / 4]) {
    case 1: case 2: case 3:             /* radial, planar, absolute planar */
        fetch_attr(&s_gpu.attr[0], index, v);
        for (i = 0; i < 4; i++)
            e[i] = mv[4 * i] * v[0] + mv[4 * i + 1] * v[1]
                 + mv[4 * i + 2] * v[2] + mv[4 * i + 3] * v[3];
        if (s_reg[0x02A0 / 4] == 1)
            return sqrtf(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
        d = plane[0] * e[0] + plane[1] * e[1] + plane[2] * e[2] + plane[3];
        return s_reg[0x02A0 / 4] == 3 ? fabsf(d) : d;
    case 6:                             /* the fog coordinate, attribute 5 */
        ffp_fog_input(5, index, v);
        return v[0];
    default:                            /* 0: the specular colour's alpha */
        ffp_fog_input(4, index, v);
        return v[3] < 0.0f ? 0.0f : v[3] > 1.0f ? 1.0f : v[3];
    }
}

/* SET_TEXTURE_MATRIX_ENABLE and SET_TEXTURE_MATRIX, laid out as the composite. */
static void texture_matrix(uint32_t st, float tc[4])
{
    uint32_t at = 0x06C0 + 64 * st, i;
    float in[4];

    if (!s_reg[(0x0420 + 4 * st) / 4])
        return;
    memcpy(in, tc, sizeof in);
    for (i = 0; i < 4; i++)
        tc[i] = reg_f(at + 16 * i) * in[0] + reg_f(at + 16 * i + 4) * in[1]
              + reg_f(at + 16 * i + 8) * in[2] + reg_f(at + 16 * i + 12) * in[3];
}

/* ---- Vertex blending (skinning) ------------------------------------------
 *
 * SET_SKIN_MODE makes the unit blend up to four model-view matrices for each
 * vertex, with weights from attribute 1:
 *   1  2 matrices, x and 1 - x          2  2 matrices, x y
 *   3  3 matrices, x y and 1 - x - y    4  3 matrices, x y z
 *   5  4 matrices, x y z and the rest   6  4 matrices, x y z w
 * The matrices are SET_MODEL_VIEW_MATRIX 0..3, and SET_INVERSE_MODEL_VIEW_MATRIX
 * 0..3 for the normals. The composite matrix then holds the projection alone and
 * applies to the blended eye-space position. A character's limbs drawn this way
 * were read as object space through a projection, and landed off the surface.
 *
 * Lighting needs no skinning of its own: it reads the blended matrices. */
#define NV097_SET_SKIN_MODE  0x0328
#define NV_MODEL_VIEW        (0x0480 / 4)      /* 16 floats a matrix, four of them */
#define NV_INV_MODEL_VIEW    (0x0580 / 4)

/* RECOMP_FFP_SKINNING, off by default: without it a skinned batch is drawn as before,
 * as if SET_SKIN_MODE were 0. */
static int ffp_skinning(void)
{
    static int on = -1;

    if (on < 0) {
        const char *e = getenv("RECOMP_FFP_SKINNING");
        on = e && e[0] && e[0] != '0';
    }
    return on;
}

static uint32_t ffp_skin_mode(void)
{
    return ffp_skinning() ? s_reg[NV097_SET_SKIN_MODE / 4] & 7 : 0;
}

/* The matrices this vertex blends and their weights. Without a weight array the
 * attribute's current value is every vertex's. A mode that is none, or an array
 * that cannot be read, leaves the first matrix the whole vertex. */
static uint32_t ffp_skin_weights(uint32_t index, float w[4])
{
    uint32_t mode = ffp_skin_mode(), n = (mode + 3) / 2, i;
    float v[4];

    w[0] = 1.0f;
    if (mode > 6)
        return 1;
    if (!s_gpu.attr[1].size)
        memcpy(v, s_gpu.imm_attr[1], sizeof v);
    else if (!fetch_attr(&s_gpu.attr[1], index, v))
        return 1;
    memcpy(w, v, 4 * sizeof *w);
    if (mode & 1)                              /* the last one takes the rest */
        for (w[n - 1] = 1.0f, i = 0; i + 1 < n; i++)
            w[n - 1] -= w[i];
    return n;
}

/* A skinned vertex's clip position: through the model-view matrix, which
 * ffp_skinned_vertex() has blended, and then the composite. */
static void ffp_skin_clip(const float in[4], float clip[4])
{
    const float *mv = (const float *)&s_reg[NV_MODEL_VIEW], *m = s_gpu.composite;
    float e[4];
    int i;

    for (i = 0; i < 4; i++)
        e[i] = mv[4 * i] * in[0] + mv[4 * i + 1] * in[1]
             + mv[4 * i + 2] * in[2] + mv[4 * i + 3] * in[3];
    for (i = 0; i < 4; i++)
        clip[i] = m[4 * i] * e[0] + m[4 * i + 1] * e[1]
                + m[4 * i + 2] * e[2] + m[4 * i + 3] * e[3];
}

/* One fixed-function vertex, in the shape a vertex program produces. */
static int ffp_vertex(uint32_t index, Nv2aVshOutput *out)
{
    const float *m = s_gpu.composite, *off = nv2a_vsh_constant(59);
    float in[4], clip[4], w;
    uint32_t st;
    int i;

    if (!fetch_attr(&s_gpu.attr[0], index, in))
        return 0;
    for (i = 0; i < 4; i++)
        clip[i] = m[4 * i] * in[0] + m[4 * i + 1] * in[1]
                + m[4 * i + 2] * in[2] + m[4 * i + 3] * in[3];
    if (ffp_skin_mode())
        ffp_skin_clip(in, clip);
    /* A vertex behind the camera (w < 0) is kept: the clipper cuts it at the
     * near plane, and rejecting it dropped every batch that reached behind
     * the eye -- X-Men Legends' street and sidewalk meshes, which extend past
     * a top-down camera. Only w = 0 has no image. */
    w = clip[3];
    if (fabsf(w) <= 1e-6f)
        return 0;

    /* Divided as D3D's vertex programs end (RCC of w, then a MAD with the
     * offset), not by w: a title may draw a light over a fixed-function pass
     * with a program and a depth test of EQUAL, and a quotient differs from
     * the program's product in the last bit at a part of the pixels. */
    memset(out, 0, sizeof *out);
    {
        float r = nv2a_vsh_rcc(w);

        for (i = 0; i < 3; i++)
            out->pos[i] = clip[i] * r + off[i];
    }
    out->pos[0] *= s_gpu.aa_sx;
    out->pos[1] *= s_gpu.aa_sy;
    out->pos[3] = w;

    if (ffp_lighting()) {
        ffp_colors(index, out);
    } else {
        float c[4];

        if (!lit_color(index, c) && !fetch_attr(color_attr(), index, c))
            c[0] = c[1] = c[2] = c[3] = 1.0f;
        for (i = 0; i < 4; i++)
            out->d0[i] = c[i] < 0.0f ? 0.0f : c[i] > 1.0f ? 1.0f : c[i];
    }

    fetch_attr(texcoord_attr(), index, out->tex[0]);
    for (st = 1; st < 4; st++)
        fetch_attr(&s_gpu.attr[9 + st], index, out->tex[st]);
    texture_generation(index, out);
    for (st = 0; st < 4; st++)
        texture_matrix(st, out->tex[st]);
    if (s_gpu.fog_enable && ffp_fog())
        out->fog[0] = ffp_fog_distance(index);
    return 1;
}

/* The same for a skinned one: an ordinary vertex whose model-view matrix and
 * inverse are the weighted sums of its own. Everything in ffp_vertex() that
 * reads them -- lighting, texture generation -- follows without knowing. */
static int ffp_skinned_vertex(uint32_t index, Nv2aVshOutput *out)
{
    static const uint32_t at[2] = { NV_MODEL_VIEW, NV_INV_MODEL_VIEW };
    uint32_t keep[2][16], n, i, k, j;
    float w[4], sum[16];
    int ok;

    n = ffp_skin_weights(index, w);
    for (i = 0; i < 2; i++) {
        memcpy(keep[i], &s_reg[at[i]], sizeof keep[i]);
        memset(sum, 0, sizeof sum);
        for (k = 0; k < n; k++)
            for (j = 0; j < 16; j++)
                sum[j] += w[k] * ((const float *)&s_reg[at[i]])[16 * k + j];
        memcpy(&s_reg[at[i]], sum, sizeof sum);
    }
    ok = ffp_vertex(index, out);
    for (i = 0; i < 2; i++)
        memcpy(&s_reg[at[i]], keep[i], sizeof keep[i]);
    return ok;
}

/* An untransformed batch drawn as if it were screen space smears a few pixels
 * into the corner, so the batch has to be classified before it is rasterised.
 *
 * This used to demand that every vertex land inside the surface, which is a
 * different question and the wrong one: geometry that extends past the
 * viewport is ordinary, and clipping it is raster_triangle's job (it clamps
 * its span to the clip rect). The dashboard is exactly the case that exposed
 * it -- a full-screen pass drawn as one oversized triangle, vertices at
 * (-0.5,-0.5), (2*w,-0.5), (-0.5,2*h), all correct and all rejected.
 *
 * What actually separates the two is scale. Object-space positions are model
 * units, a handful either side of the origin; screen-space ones are measured
 * in pixels of a surface hundreds of pixels wide. So: the batch has to be able
 * to touch the surface at all, and it has to be bigger than object space.
 *
 * ponytail: a genuinely tiny screen-space sprite reads as object space and is
 * skipped. It is counted as skipped rather than silently dropped, and the
 * unambiguous answer needs the vertex-program state, which is not tracked yet.
 */
#define OBJECT_SPACE_SPAN 8.0f

/* The surface's anti-aliasing scale, never below 1, for positions that arrive
 * in logical pixels (pre-transformed vertices) and must land in real ones. */
static float aa_scale_x(void) { return s_gpu.aa_sx > 1.0f ? s_gpu.aa_sx : 1.0f; }
static float aa_scale_y(void) { return s_gpu.aa_sy > 1.0f ? s_gpu.aa_sy : 1.0f; }

static int batch_is_screen_space(void)
{
    float p[4], lo_x, hi_x, lo_y, hi_y;
    uint32_t i;

    if (!s_gpu.clip_w || !s_gpu.clip_h || !s_gpu.idx_count)
        return 0;
    if (!fetch_attr(&s_gpu.attr[0], s_gpu.idx[0], p))
        return 0;
    lo_x = hi_x = p[0];
    lo_y = hi_y = p[1];
    for (i = 1; i < s_gpu.idx_count; i++) {
        if (!fetch_attr(&s_gpu.attr[0], s_gpu.idx[i], p))
            return 0;
        if (p[0] < lo_x) lo_x = p[0];
        if (p[0] > hi_x) hi_x = p[0];
        if (p[1] < lo_y) lo_y = p[1];
        if (p[1] > hi_y) hi_y = p[1];
    }

    /* Entirely off the surface: nothing to draw under either reading. The
     * positions are in logical pixels and the clip rect is in real ones. */
    if (hi_x * aa_scale_x() < (float)s_gpu.clip_x
     || lo_x * aa_scale_x() > (float)(s_gpu.clip_x + s_gpu.clip_w)
     || hi_y * aa_scale_y() < (float)s_gpu.clip_y
     || lo_y * aa_scale_y() > (float)(s_gpu.clip_y + s_gpu.clip_h))
        return 0;

    /* Small enough to be model units rather than pixels. */
    if (hi_x - lo_x < OBJECT_SPACE_SPAN && hi_y - lo_y < OBJECT_SPACE_SPAN)
        return 0;

    return 1;
}

/* NV097 primitive types.
 *
 * These are the operand of SET_BEGIN_END, where 0 is END and the list starts
 * at 1. They were each one too low, so every title's geometry was decomposed
 * as the primitive below the one it asked for -- a strip as a fan, a fan as
 * quads, and TRIANGLES, the one case whose vertex count must be a multiple
 * of three, as a strip.
 *
 * The vertex order says which numbering is right without taking a table on
 * trust: a strip arrives in Z order and a fan in cyclic order, and they only
 * line up with the primitive under this one. */
#define NV_PRIM_POINTS         1
#define NV_PRIM_LINES          2
#define NV_PRIM_LINE_LOOP      3
#define NV_PRIM_LINE_STRIP     4
#define NV_PRIM_TRIANGLES      5
#define NV_PRIM_TRIANGLE_STRIP 6
#define NV_PRIM_TRIANGLE_FAN   7
#define NV_PRIM_QUADS          8
#define NV_PRIM_QUAD_STRIP     9
#define NV_PRIM_POLYGON        10

/* How many post-draw captures to keep: enough to see whether the geometry
 * is stable from frame to frame, few enough not to fill a directory. */
#define FB_DUMP_AFTER_DRAW 8
static int s_drawn_dumps;

static void dump_surface_bmp(void);

/* A dump outside a flip: the report's, and the few just after a draw.
 *
 * A back end that registered present_sync keeps the surface on the host GPU
 * until it is read back into guest memory, which the flip asks for before
 * its own dump. These dumps read the same surface at other times, so they
 * ask too; without it they wrote whatever guest memory last held there --
 * black, or a frame long gone. Only when a dump will be written: the read
 * back waits for the host GPU. */
static void dump_surface_synced(void)
{
    if (s_backend_present_sync && getenv("RECOMP_FB_DUMP"))
        s_backend_present_sync();
    dump_surface_bmp();
}

/* A fixed-function batch without texture coordinates is drawn untextured, as
 * the screen-space path does, whatever stale texture the stage still holds. */
static int s_xf_no_tex;

/* While a point is drawn: where the pixels it covers end, x and y. */
static const int *s_xf_point;

/* Triangles bound for a back end: collected for the whole batch, handed over
 * in one draw() call by backend_flush(). Whatever feeds them -- the program
 * and fixed-function paths here, or the screen-space path below -- the back
 * end only ever sees surface pixels. Past the cap the rest of the batch is
 * dropped. */
#define NV_BACKEND_MAX_VERTS (NV_MAX_INDICES * 3)
static Nv2aVertex *s_bverts;     /* about 5.5 MB: allocated by the first vertex */
static uint32_t   s_bcount;

/* The pixel pipeline for a back end that sets NV2A_BACKEND_WANT_PIPELINE
 * (Nv2aBatch.ex / stages / comb): per-vertex colours, fog and the four stages'
 * texture coordinates, the four stages' textures, and the combiner registers.
 * Nothing here is allocated or filled for any other back end. */
static Nv2aVertexEx *s_bex;          /* parallel to s_bverts; allocated on first use */
static Nv2aTexture   s_stage_tex[4];
static int           s_stage_on[4];
static Nv2aCombiner  s_comb;

static float fog_factor(float d);    /* defined with the pixel loop below */

static int backend_wants_pipeline(void)
{
    return s_backend && (s_backend->flags & NV2A_BACKEND_WANT_PIPELINE);
}

/* Draws, and clips behind the eye itself (see NV2A_BACKEND_CLIPS_HOMOGENEOUS). */
static int backend_clips_homogeneous(void)
{
    return s_backend && s_backend->draw
        && (s_backend->flags & NV2A_BACKEND_CLIPS_HOMOGENEOUS);
}

static Nv2aVertex *backend_slot(void)
{
    if (!s_bverts
        && !(s_bverts = (Nv2aVertex *)calloc(NV_BACKEND_MAX_VERTS, sizeof *s_bverts)))
        return NULL;
    if (backend_wants_pipeline() && !s_bex
        && !(s_bex = (Nv2aVertexEx *)calloc(NV_BACKEND_MAX_VERTS, sizeof *s_bex)))
        return NULL;
    if (s_bcount + 3 > NV_BACKEND_MAX_VERTS)
        return NULL;
    return &s_bverts[s_bcount];
}

static uint32_t tex_face_stride(const Texture *t);
static uint32_t rc_stage_mode(int st);
static int rc_is_dot_mode(uint32_t mode);
static int volume_textures_on(void);

/* The combiner registers for a back end, with what belongs to its stages. */
static void backend_comb(void)
{
    int i;
    s_comb = s_gpu.rc;
    s_comb.fog_color = s_gpu.fog_color;
    s_comb.dot_mapping = s_reg[0x1E74 / 4];
    memcpy(s_comb.eye, &s_reg[0x181C / 4], sizeof s_comb.eye);
    for (i = 0; i < 4; i++)
        memcpy(s_comb.bump[i], s_gpu.texs[i].bump, sizeof s_comb.bump[i]);
}

/* RECOMP_TEXEL_KILL=1: alpha kill and colour keys, see texel_cut. */
static int texel_kill_on(void)
{
    static int on = -1;

    if (on < 0) {
        const char *e = getenv("RECOMP_TEXEL_KILL");
        on = e && *e && *e != '0';
    }
    return on;
}

/* What a stage reading a depth texture, a border or mip levels needs besides. */
static void backend_depth_texture(const Texture *t, Nv2aTexture *o)
{
    uint32_t st = (uint32_t)(t - s_gpu.texs);

    o->shadow_func = s_reg[0x1E6C / 4] & 7;      /* SET_SHADOW_COMPARE_FUNC */
    o->border      = t->border;
    o->border_on   = t->border_color ? 1u : 0u;
    o->control0    = s_reg[(0x1B0C + 0x40 * st) / 4];
    o->texel_kill  = texel_kill_on() ? o->control0 & 7 : 0;
    o->color_key   = s_reg[(0x0AE0 + 4 * st) / 4];
}

/* Texture stage i as the title programmed it. Off unless its shader stage
 * takes a texture (not none, pass-through, clip plane or a dot product alone; a
 * cube map only to a back end that asks for them) and the texture is usable. */
static int backend_stage_texture(int i, Nv2aTexture *o)
{
    const Texture *t = &s_gpu.texs[i];
    uint32_t mode = (s_gpu.rc.stage_program >> (i * 5)) & 0x1F;

    if (!mode || mode == 4 || mode == 5 || mode == 0x11)
        return 0;
    if (t->cube && !(s_backend && (s_backend->flags & NV2A_BACKEND_CUBE_MAPS)))
        return 0;
    if (!t->offset || !t->width || !t->height
        || !(tex_size_from_format(t->color) || t->pitch))
        return 0;
    o->offset = t->offset;
    o->width  = t->width;
    o->height = t->height;
    o->pitch  = tex_backend_pitch(t);
    o->color  = t->color;
    o->addr_u = t->addr_u;
    o->addr_v = t->addr_v;
    o->levels = o->pitch ? 1 : t->levels;
    o->filter = t->filter;
    o->palette = t->palette;
    o->palette_len = t->palette_len;
    o->cube = t->cube ? 1u : 0u;
    o->face_stride = t->cube ? tex_face_stride(t) : 0u;
    o->depth = o->addr_w = 0;
    if ((mode == 2 || mode == 0x0D) && t->depth && volume_textures_on()
        && (s_backend->flags & NV2A_BACKEND_VOLUME_TEXTURES)) {
        o->depth = t->depth;
        o->addr_w = t->addr_w;
    }
    backend_depth_texture(t, o);
    return 1;
}

/* Decode the four stages once, before a batch's first vertex: a vertex's
 * texture coordinates are normalised by its stage's texture. */
static void backend_pipeline_sync(void)
{
    int i;
    for (i = 0; i < 4; i++)
        s_stage_on[i] = backend_stage_texture(i, &s_stage_tex[i]);
}

static void backend_ex_clamp(float d[4], const float s[4])
{
    int k;
    for (k = 0; k < 4; k++)
        d[k] = s[k] != s[k] ? 1.0f : s[k] < 0.0f ? 0.0f : s[k] > 1.0f ? 1.0f : s[k];
}

/* A linear texture is addressed in texels: normalise s and t and leave q, so
 * s/q and t/q stay the same projection. A dot-product stage's coordinate is a row
 * of a matrix, not a place in its texture. */
static void backend_ex_normalise(Nv2aVertexEx *x)
{
    int i;
    for (i = 0; i < 4; i++)
        if (s_stage_on[i] && !tex_size_from_format(s_stage_tex[i].color)
            && !rc_is_dot_mode(rc_stage_mode(i))) {
            x->t[i][0] /= (float)s_stage_tex[i].width;
            x->t[i][1] /= (float)s_stage_tex[i].height;
        }
}

static void backend_ex_from_xf(const Nv2aVshOutput *v, Nv2aVertexEx *x)
{
    backend_ex_clamp(x->d0, v->d0);
    backend_ex_clamp(x->d1, v->d1);
    x->fog = fog_factor(v->fog[0]);
    memcpy(x->t, v->tex, sizeof x->t);
    backend_ex_normalise(x);
}

/* A pre-transformed vertex: the diffuse colour it carries, no specular, fog
 * from the eye distance (1/rhw), and the texture-coordinate attributes. */
static void backend_ex_from_screen(uint32_t index, float rhw, uint32_t diffuse,
                                   Nv2aVertexEx *x)
{
    int i;
    x->d0[0] = ((diffuse >> 16) & 0xFF) / 255.0f;
    x->d0[1] = ((diffuse >>  8) & 0xFF) / 255.0f;
    x->d0[2] = ( diffuse        & 0xFF) / 255.0f;
    x->d0[3] = ((diffuse >> 24) & 0xFF) / 255.0f;
    x->d1[0] = x->d1[1] = x->d1[2] = 0.0f;
    x->d1[3] = 1.0f;
    x->fog = fog_factor(rhw != 0.0f ? fabsf(1.0f / rhw) : INFINITY);
    for (i = 0; i < 4; i++)
        fetch_attr(&s_gpu.attr[9 + i], index, x->t[i]);
    backend_ex_normalise(x);
}

static void backend_from_xf(const Nv2aVshOutput *v, Nv2aVertex *o)
{
    float su = 1.0f, sv = 1.0f;

    if (tex_size_from_format(s_gpu.texs[0].color)) {
        su = (float)s_gpu.texs[0].width;
        sv = (float)s_gpu.texs[0].height;
    }
    o->x = v->pos[0];
    o->y = v->pos[1];
    o->z = v->pos[2];
    o->rhw = 1.0f / v->pos[3];
    o->diffuse = pack_color(v->d0);
    o->u = v->tex[0][0] * su;
    o->v = v->tex[0][1] * sv;
}

/* `textured`: the batch carried texture coordinates, so the bound texture is
 * part of it. */
static void raster_xf_lines(const Nv2aVshOutput *xf, uint32_t n);

static void backend_flush(int textured)
{
    Nv2aSurface surf;
    Nv2aRenderState rs;
    Nv2aTexture tex;
    Nv2aBatch batch;

    if (!s_bcount)
        return;
    if (!s_gpu.color_offset && !s_gpu.zeta_offset) {       /* nothing to draw into */
        s_bcount = 0;
        return;
    }
    current_surface(&surf);
    current_render_state(&rs);
    rs.zpass_id = zpass_draw_id();
    if (batch_has_lines())
        rs.cull_enable = 0;                /* a line has no back; polygons are culled */
    batch.vertices = s_bverts;
    batch.count = s_bcount;
    batch.texture = NULL;
    batch.state = &rs;
    batch.ex = NULL;
    batch.stages[0] = batch.stages[1] = batch.stages[2] = batch.stages[3] = NULL;
    batch.comb = NULL;
    if (s_bex && backend_wants_pipeline()) {
        int i;
        backend_pipeline_sync();
        for (i = 0; i < 4; i++)
            batch.stages[i] = s_stage_on[i] ? &s_stage_tex[i] : NULL;
        backend_comb();
        batch.comb = &s_comb;
        batch.ex = s_bex;
    }
    if (textured && s_gpu.texs[0].valid) {
        tex.offset = s_gpu.texs[0].offset;
        tex.width  = s_gpu.texs[0].width;
        tex.height = s_gpu.texs[0].height;
        tex.pitch  = tex_backend_pitch(&s_gpu.texs[0]);
        tex.color  = s_gpu.texs[0].color;
        tex.addr_u = s_gpu.texs[0].addr_u;
        tex.addr_v = s_gpu.texs[0].addr_v;
        tex.levels = tex.pitch ? 1 : s_gpu.texs[0].levels;
        tex.filter = s_gpu.texs[0].filter;
        tex.palette = s_gpu.texs[0].palette;
        tex.palette_len = s_gpu.texs[0].palette_len;
        tex.cube = 0;
        tex.face_stride = 0;
        tex.depth = tex.addr_w = 0;
        backend_depth_texture(&s_gpu.texs[0], &tex);
        batch.texture = &tex;
    }
    s_backend->draw(&surf, &batch);
    s_gpu.tris_drawn += s_bcount / 3;
    s_bcount = 0;
    if (s_gpu.color_offset)                /* a depth-only pass is no picture to show */
        note_drawn();
}

/* One triangle by vertex index: gather position and, if the batch has one,
 * texture coordinate 0. A vertex whose position cannot be read is not drawn;
 * a batch whose texcoords cannot be read is drawn untextured rather than not
 * at all, so a missing coordinate stream costs the colour and not the shape.
 */
static void raster_indexed(uint32_t i0, uint32_t i1, uint32_t i2, uint32_t argb)
{
    float p[3][4], uv[3][2];
    int textured, j;

    if (!fetch_attr(&s_gpu.attr[0], i0, p[0])
     || !fetch_attr(&s_gpu.attr[0], i1, p[1])
     || !fetch_attr(&s_gpu.attr[0], i2, p[2]))
        return;
    for (j = 0; j < 3; j++) {                        /* logical -> real pixels */
        p[j][0] *= aa_scale_x();
        p[j][1] *= aa_scale_y();
    }

    textured = fetch_texcoord(i0, uv[0])
            && fetch_texcoord(i1, uv[1])
            && fetch_texcoord(i2, uv[2]);

    if (backend_draws()) {                 /* a back end rasterises */
        Nv2aVertex *o = backend_slot();
        const uint32_t ix[3] = { i0, i1, i2 };
        int k;

        if (!o)
            return;
        if (s_bex && !s_bcount)
            backend_pipeline_sync();
        for (k = 0; k < 3; k++) {
            o[k].x = p[k][0];
            o[k].y = p[k][1];
            o[k].z = p[k][2];
            o[k].rhw = p[k][3];
            o[k].diffuse = vertex_color(ix[k]);
            o[k].u = textured ? uv[k][0] : 0.0f;
            o[k].v = textured ? uv[k][1] : 0.0f;
            if (s_bex)
                backend_ex_from_screen(ix[k], o[k].rhw, o[k].diffuse, &s_bex[s_bcount + k]);
        }
        s_bcount += 3;
        return;
    }
    raster_triangle(p[0], p[1], p[2], argb,
                    textured ? (const float (*)[2])uv : NULL);
}

/* ---- 3D: vertex programs and depth -------------------------------------
 *
 * A batch drawn while TRANSFORM_EXECUTION_MODE says "program" carries
 * model-space positions. Each vertex is run through the title's own vertex
 * program (nv2a_vsh_interp.c), whose oPos output on Xbox D3D is already
 * screen space -- the runtime appends the viewport transform and the divide
 * by w -- with the clip-space w left in oPos.w. So the rasteriser gets pixel
 * coordinates and a depth, and w for perspective-correct texturing.
 *
 * ponytail: no clipping. A triangle with any vertex behind the eye (w <= 0)
 * is dropped rather than clipped, which loses the slivers that cross the near
 * plane; road right under the camera is where that shows. Clip in
 * homogeneous space if it matters. */

/* Depth buffers, host-side, one per zeta surface the title uses. The real one
 * lives in guest memory in a tiled format nothing here decodes, and nothing
 * the title does reads it back, so a float buffer per zeta offset is enough,
 * and a byte buffer beside it for the stencil. */
static struct { uint32_t offset, addr, bits; float *z; uint8_t *s; } s_zbufs[4];
static int s_ftrace;            /* frame trace: 0 idle, 2 tracing, 3 done */
static int s_zbuf_next;

/* The depth at (x, y) of the depth buffer at `addr` (resolved), and its bits,
 * if the rasteriser has one there: a title reading its depth buffer as a
 * texture reads it here, not in guest memory. */
static int zbuf_read(uint32_t addr, uint32_t x, uint32_t y, float *z, uint32_t *bits,
                     uint8_t *stencil)
{
    int i;

    if (x >= NV_ZBUF_W || y >= NV_ZBUF_H)
        return 0;
    for (i = 0; i < 4; i++)
        if (s_zbufs[i].z && s_zbufs[i].addr == addr) {
            *z = s_zbufs[i].z[(size_t)y * NV_ZBUF_W + x];
            *bits = s_zbufs[i].bits;
            if (stencil)
                *stencil = s_zbufs[i].s[(size_t)y * NV_ZBUF_W + x];
            return 1;
        }
    return 0;
}

/* Texel (x, y) of a 32-bit colour texture at `addr` when that is a D24S8
 * depth buffer: the word the hardware keeps, depth in the top 24 bits and the
 * stencil below. */
static int zbuf_word(uint32_t addr, uint32_t x, uint32_t y, uint32_t *word)
{
    float z;
    uint32_t bits;
    uint8_t s;

    if (!zbuf_read(addr, x, y, &z, &bits, &s) || bits != 24)
        return 0;
    /* Rounded before it is clamped: 16777215 + 0.5 is 16777216 in a float,
     * which shifts out of the word and reads as the nearest depth. */
    z = rintf(z);
    z = z < 0.0f ? 0.0f : (z > 16777215.0f ? 16777215.0f : z);
    *word = (uint32_t)z << 8 | s;
    return 1;
}

static float zclear_value(void)
{
    /* Zeta format in SURFACE_FORMAT bits 4-7: 1 is Z16, 2 is Z24S8. */
    uint32_t zf = (s_gpu.format >> 4) & 0xF;
    return zf == 1 ? (float)(s_gpu.zstencil_clear & 0xFFFF)
                   : (float)(s_gpu.zstencil_clear >> 8);
}

/* The bound zeta surface's buffers, made on first use; NULL out of memory. */
static float *zbuf_current(uint8_t **stencil)
{
    int i;
    size_t k;

    for (i = 0; i < 4; i++)
        if (s_zbufs[i].z && s_zbufs[i].offset == s_gpu.zeta_offset) {
            *stencil = s_zbufs[i].s;
            return s_zbufs[i].z;
        }
    i = s_zbuf_next++ & 3;
    if (!s_zbufs[i].z) {
        float *z = (float *)malloc((sizeof(float) + 1) * NV_ZBUF_W * NV_ZBUF_H);
        if (!z)
            return *stencil = NULL, NULL;
        s_zbufs[i].z = z;
        s_zbufs[i].s = (uint8_t *)(z + (size_t)NV_ZBUF_W * NV_ZBUF_H);
    }
    *stencil = s_zbufs[i].s;
    s_zbufs[i].offset = s_gpu.zeta_offset;
    s_zbufs[i].addr = dma_resolve(s_gpu.zeta_offset);   /* once, not per texel */
    s_zbufs[i].bits = ((s_gpu.format >> 4) & 0xF) == 1 ? 16 : 24;   /* Z16, else Z24S8 */
    for (k = 0; k < (size_t)NV_ZBUF_W * NV_ZBUF_H; k++)
        s_zbufs[i].z[k] = 3.4e38f;
    memset(s_zbufs[i].s, 0, (size_t)NV_ZBUF_W * NV_ZBUF_H);
    return s_zbufs[i].z;
}

static void zbuf_clear(void)
{
    uint8_t *s;
    float *z = zbuf_current(&s), v = zclear_value();
    size_t k;
    if (z)
        for (k = 0; k < (size_t)NV_ZBUF_W * NV_ZBUF_H; k++)
            z[k] = v;
}

/* The stencil inside the rectangle clear_surface() fills: the clip, or for a
 * swizzled surface CLEAR_RECT once the title has sent both halves of it. */
static void stencil_clear(void)
{
    uint32_t x0 = s_gpu.clip_x, x1 = s_gpu.clip_x + s_gpu.clip_w;
    uint32_t y0 = s_gpu.clip_y, y1 = s_gpu.clip_y + s_gpu.clip_h;
    uint8_t *s;

    if (((s_gpu.format >> 4) & 0xF) == 1 || !zbuf_current(&s))    /* Z16 has none */
        return;
    if (((s_gpu.format >> 8) & 0xF) == 2 && (s_gpu.clear_rect_set & 3) == 3) {
        x0 = s_gpu.clear_rect_h & 0xFFFF; x1 = (s_gpu.clear_rect_h >> 16) + 1;
        y0 = s_gpu.clear_rect_v & 0xFFFF; y1 = (s_gpu.clear_rect_v >> 16) + 1;
    }
    if (x1 > NV_ZBUF_W) x1 = NV_ZBUF_W;
    if (y1 > NV_ZBUF_H) y1 = NV_ZBUF_H;
    for (; y0 < y1 && x0 < x1; y0++)
        memset(s + (size_t)y0 * NV_ZBUF_W + x0, (int)(s_gpu.zstencil_clear & 0xFF), x1 - x0);
}

static int depth_pass(float z, float stored)
{
    switch (s_gpu.depth_func) {                   /* GL enums, as the NV2A */
    case 0x200: return 0;
    case 0x201: return z <  stored;
    case 0x202: return z == stored;
    case 0x203: return z <= stored;
    case 0x204: return z >  stored;
    case 0x205: return z != stored;
    case 0x206: return z >= stored;
    default:    return 1;
    }
}

static uint32_t pack_color(const float c[4])
{
    int i;
    uint32_t b[4];
    for (i = 0; i < 4; i++) {
        float f = c[i] < 0.0f ? 0.0f : (c[i] > 1.0f ? 1.0f : c[i]);
        b[i] = (uint32_t)(f * 255.0f + 0.5f);
    }
    return (b[3] << 24) | (b[0] << 16) | (b[1] << 8) | b[2];
}

/* RECOMP_DEPTH_CLEAR_RECT=1: a depth clear fills SET_CLEAR_RECT alone. Off, the
 * default, every depth clear fills the whole buffer.
 *
 * The rectangle counts the title's pixels, its far side included, and like a
 * colour clear of a swizzled surface it is not cut to the surface clip. Two
 * players on one screen each clear their own half: clearing the other half too
 * lets what is drawn there next show through what was in front of it.
 *
 * Returns 1 when it has cleared; 0 leaves it to zbuf_clear(), as for a buffer
 * nothing was drawn to yet. */
static int zbuf_clear_rect(void)
{
    static int on = -1;

    if (on < 0) {
        const char *e = getenv("RECOMP_DEPTH_CLEAR_RECT");
        on = e && *e && *e != '0';
    }
    if (!on || (s_gpu.clear_rect_set & 3) != 3)
        return 0;
    {
        uint32_t sx = s_gpu.aa_sx > 1.5f ? 2 : 1, sy = s_gpu.aa_sy > 1.5f ? 2 : 1;
        uint32_t x0 = (s_gpu.clear_rect_h & 0xFFFF) * sx, x, y;
        uint32_t x1 = ((s_gpu.clear_rect_h >> 16) + 1) * sx;
        uint32_t y1 = ((s_gpu.clear_rect_v >> 16) + 1) * sy;
        float v = zclear_value();
        int i;

        for (i = 0; i < 4; i++)
            if (s_zbufs[i].z && s_zbufs[i].offset == s_gpu.zeta_offset)
                break;
        if (i == 4)
            return 0;
        for (y = (s_gpu.clear_rect_v & 0xFFFF) * sy; y < y1 && y < NV_ZBUF_H; y++)
            for (x = x0; x < x1 && x < NV_ZBUF_W; x++)
                s_zbufs[i].z[(size_t)y * NV_ZBUF_W + x] = v;
    }
    return 1;
}

static uint32_t modulate(uint32_t t, const float c[4])
{
    float f[4];
    f[0] = (float)((t >> 16) & 0xFF) / 255.0f * c[0];
    f[1] = (float)((t >> 8) & 0xFF) / 255.0f * c[1];
    f[2] = (float)(t & 0xFF) / 255.0f * c[2];
    f[3] = (float)(t >> 24) / 255.0f * c[3];
    return pack_color(f);
}

/* Bytes one texel of a (non-DXT) format takes, for cube-face strides. */
static uint32_t tex_texel_bytes(uint32_t fmt)
{
    switch (fmt) {
    case 0x00: case 0x01: case 0x0B: case 0x13: case 0x19: case 0x1F:
        return 1;
    case 0x02: case 0x03: case 0x04: case 0x05: case 0x10: case 0x11:
    case 0x1C: case 0x1D:
        return 2;
    default:
        return 4;
    }
}

/* Bytes between cube faces: one face with all its mip levels, rounded up to
 * the NV2A's 128-byte face alignment (xemu texture.c). */
static uint32_t tex_face_stride(const Texture *t)
{
    uint32_t w = t->width, h = t->height, lv, total = 0;
    uint32_t block = d3d8_format_dxt_block_bytes(t->color);
    uint32_t levels = t->levels ? t->levels : 1;

    if (!tex_size_from_format(t->color))
        return (t->pitch * t->height + 127u) & ~127u;
    for (lv = 0; lv < levels; lv++) {
        uint32_t lw = (w >> lv) ? (w >> lv) : 1, lh = (h >> lv) ? (h >> lv) : 1;
        total += block ? ((lw + 3) / 4) * ((lh + 3) / 4) * block
                       : lw * lh * tex_texel_bytes(t->color);
    }
    return (total + 127u) & ~127u;
}

int nv2a_backend_texture_level(const Nv2aTexture *tex, uint32_t level, Nv2aTexture *out)
{
    uint32_t block = d3d8_format_dxt_block_bytes(tex->color), w = tex->width, h = tex->height;
    uint32_t levels = tex->levels ? tex->levels : 1, at = tex->offset, i;

    if (!tex_size_from_format(tex->color))
        levels = 1;                        /* a linear texture is one level */
    else if (!block && tex->color != 0x0B && linear_twin(tex->color) == tex->color)
        return 0;                          /* swizzled, but of no known size */
    if (level >= levels)
        return 0;
    for (i = 0; i < level; i++) {
        at += block ? ((w + 3) / 4) * ((h + 3) / 4) * block : w * h * tex_texel_bytes(tex->color);
        w = w > 1 ? w / 2 : 1;
        h = h > 1 ? h / 2 : 1;
    }
    *out = *tex;
    out->offset = at;
    out->width  = w;
    out->height = h;
    out->levels = levels - level;
    return 1;
}

/* One texel at normalised (swizzled/DXT) or texel (linear) coordinates, as
 * floats. An unusable stage reads white, so a missing texture multiplies
 * through instead of blacking the pixel out. */
static void rc_tent(const Texture *t, uint32_t face, float u, float v,
                    float out[4])
{
    uint32_t texel;
    float fu = u - 0.5f, fv = v - 0.5f, wu, wv, c[4][4];
    int32_t iu = (int32_t)floorf(fu), iv = (int32_t)floorf(fv), k, j;

    wu = fu - (float)iu;
    wv = fv - (float)iv;
    if (t->valid && !t->border_color && d3d8_format_dxt_block_bytes(t->color)) {
        /* DXT without a border colour: the four taps are the texels
         * sample_tex would read (wrapped, then looked up in their blocks),
         * and a tap in the same block as the one before it reuses that
         * lookup -- three of every four taps, most of the time. */
        const uint8_t *img = (const uint8_t *)xbox_GetMemoryOffset() + t->offset + face;
        uint32_t u0 = wrap_coord((uint32_t)iu, t->width, t->addr_u);
        uint32_t u1 = wrap_coord((uint32_t)(iu + 1), t->width, t->addr_u);
        uint32_t v0 = wrap_coord((uint32_t)iv, t->height, t->addr_v);
        uint32_t v1 = wrap_coord((uint32_t)(iv + 1), t->height, t->addr_v);
        const uint32_t *px = NULL;
        uint32_t lbx = 0, lby = 0;
        for (k = 0; k < 4; k++) {
            uint32_t tu = (k & 1) ? u1 : u0, tv = (k >> 1) ? v1 : v0;
            if (!px || tu >> 2 != lbx || tv >> 2 != lby) {
                lbx = tu >> 2; lby = tv >> 2;
                px = dxt_block(img, t->color, lbx, lby, t->width);
            }
            nv2a_rc_unpack(px[(tv & 3) * 4 + (tu & 3)], c[k]);
        }
    } else {
        for (k = 0; k < 4; k++) {
            if (sample_tex(t, face, (uint32_t)(iu + (k & 1)),
                           (uint32_t)(iv + (k >> 1)), &texel))
                nv2a_rc_unpack(texel, c[k]);
            else
                c[k][0] = c[k][1] = c[k][2] = c[k][3] = 1.0f;
        }
    }
    for (j = 0; j < 4; j++)
        out[j] = (c[0][j] * (1.0f - wu) + c[1][j] * wu) * (1.0f - wv)
               + (c[2][j] * (1.0f - wu) + c[3][j] * wu) * wv;
}

/* `g`, when not NULL, is this pixel's gradient of (u, v): du/dx, dv/dx, du/dy,
 * dv/dy, in the units u and v are given in. RECOMP_TEX_ANISO uses it. */
static void rc_texel(const Texture *t, uint32_t face, float u, float v,
                     const float *g, float out[4])
{
    uint32_t texel, mag = (t->filter >> 24) & 0xF, min = (t->filter >> 16) & 0xFF;
    int bilinear, aniso;
    float gs[4] = {0.0f, 0.0f, 0.0f, 0.0f};

    tex_filter_config(&bilinear, &aniso);
    if (tex_size_from_format(t->color)) {
        u *= (float)t->width;
        v *= (float)t->height;
        if (g) {
            gs[0] = g[0] * (float)t->width;  gs[1] = g[1] * (float)t->height;
            gs[2] = g[2] * (float)t->width;  gs[3] = g[3] * (float)t->height;
            g = gs;
        }
    }
    /* RECOMP_TEX_ANISO (per-title opt-in): bilinear taps along the footprint,
     * whatever filter the title asked for. */
    if (aniso && g) {
        float gx[2] = { g[0], g[1] }, gy[2] = { g[2], g[3] }, start[2], step[2];
        float sum[4] = {0.0f, 0.0f, 0.0f, 0.0f}, tap[4];
        uint32_t n = aniso_footprint(gx, gy, (uint32_t)aniso, start, step), i;
        int j;
        for (i = 0; i < n; i++) {
            rc_tent(t, face, u + start[0] + (float)i * step[0],
                    v + start[1] + (float)i * step[1], tap);
            for (j = 0; j < 4; j++)
                sum[j] += tap[j];
        }
        for (j = 0; j < 4; j++)
            out[j] = sum[j] / (float)n;
        return;
    }
    /* TENT (bilinear) when the title asks for it, magnifying or minifying:
     * a 64x32 sky gradient stretched over the screen is blocks with nearest
     * texels and a gradient with four. MAG 2 is tent; MIN 2 is tent at LOD 0
     * and 4/6 the tent mip modes. RECOMP_TEX_BILINEAR (per-title opt-in)
     * asks for it for every texture.
     * ponytail: level 0 only, no mip selection -- minified textures shimmer.
     * Add LOD from the screen-space derivative when that shows. */
    if (bilinear || mag == 2 || min == 2 || min == 4 || min == 6) {
        rc_tent(t, face, u, v, out);
        return;
    }
    if (sample_tex(t, face, (uint32_t)(int32_t)floorf(u),
                   (uint32_t)(int32_t)floorf(v), &texel))
        nv2a_rc_unpack(texel, out);
    else
        out[0] = out[1] = out[2] = out[3] = 1.0f;
}

/* RECOMP_DOT_STAGES=0 leaves the dot-product and dependent stages out: they
 * read zero. On by default here, as they were before the switch. */
static int dot_stages(void)
{
    static int on = -1;

    if (on < 0) {
        const char *e = getenv("RECOMP_DOT_STAGES");
        on = !(e && e[0] == '0');
    }
    return on;
}

/* The texel of cube map `t` in the direction (x, y, z); of any other texture
 * the one at (x, y). No direction at all is the first texel of the +X face, as
 * on a console (nxdk_pgraph_tests' "CubemapZeroVector"). */
static void rc_cube(const Texture *t, float x, float y, float z, float out[4])
{
    float ax = fabsf(x), ay = fabsf(y), az = fabsf(z), ma, sc, tc;
    uint32_t face;

    if (!t->cube) {
        rc_texel(t, 0, x, y, NULL, out);
        return;
    }
    if (ax >= ay && ax >= az) {
        face = x > 0 ? 0 : 1; ma = ax; sc = x > 0 ? -z : z; tc = -y;
    } else if (ay >= az) {
        face = y > 0 ? 2 : 3; ma = ay; sc = x; tc = y > 0 ? z : -z;
    } else {
        face = z > 0 ? 4 : 5; ma = az; sc = z > 0 ? x : -x; tc = -y;
    }
    if (ma == 0.0f) {
        if (dot_stages()) {
            rc_texel(t, 0, 0.0f, 0.0f, NULL, out);
            return;
        }
        ma = 1.0f;
    }
    rc_texel(t, face * tex_face_stride(t), (sc / ma + 1.0f) * 0.5f,
             (tc / ma + 1.0f) * 0.5f, NULL, out);
}

/* Bits of depth in a texture of a depth buffer's format (D24S8, D16, swizzled
 * or linear), 0 for any other format. Float depths are not read. */
static uint32_t depth_texel_bits(uint32_t fmt)
{
    switch (fmt) {
    case 0x2A: case 0x2E: return 24;              /* D24S8, LIN_D24S8 */
    case 0x2C: case 0x30: return 16;              /* D16, LIN_D16     */
    default:              return 0;
    }
}

/* ---- volume textures (RECOMP_VOLUME_TEXTURES=1) ---------------------------
 *
 * A texture with three dimensions, which only the 3D_PROJECTIVE stage mode
 * reads. Swizzled, the bits of x, y and z take turns. Compressed, it is VTC
 * (GL_NV_texture_compression_vtc): up to four slices form a group, and the
 * blocks of a group that lie behind one another are stored together. Linear,
 * the slices follow one another.
 * ponytail: level 0 only, like every texture here; RECOMP_TEX_ANISO does not
 * apply. */

/* Is the switch on? Off, the default, the mode reads the first slice as a
 * two-dimensional texture, as it always did. */
static int volume_textures_on(void)
{
    static int on = -1;

    if (on < 0) {
        const char *e = getenv("RECOMP_VOLUME_TEXTURES");
        on = e && *e && *e != '0';
    }
    return on;
}

static int volume_texel(const Texture *t, int32_t u, int32_t v, int32_t s,
                        uint32_t *argb)
{
    uint32_t x, y, z, block = d3d8_format_dxt_block_bytes(t->color);
    Texture one = *t;                   /* a 2D texture that holds the texel */

    if (t->border_color
        && ((t->addr_u == 4 && (uint32_t)u >= t->width)
         || (t->addr_v == 4 && (uint32_t)v >= t->height)
         || (t->addr_w == 4 && (uint32_t)s >= t->depth))) {
        *argb = t->border;
        return 1;
    }
    x = wrap_coord((uint32_t)u, t->width, t->addr_u);
    y = wrap_coord((uint32_t)v, t->height, t->addr_v);
    z = wrap_coord((uint32_t)s, t->depth, t->addr_w);
    if (block) {
        uint32_t bw = (t->width + 3) / 4, bh = (t->height + 3) / 4;
        uint32_t first = z & ~3u, group = t->depth - first;
        if (group > 4)
            group = 4;
        one.offset += ((first * bh + y / 4 * group) * bw + x / 4 * group
                       + (z - first)) * block;
        one.width = one.height = 4;
        x &= 3; y &= 3;
    } else if (tex_size_from_format(t->color)) {
        one.offset += xbox_swizzle_offset_3d(x, y, z, t->width, t->height, t->depth)
                    * tex_texel_bytes(t->color);
        one.width = one.height = 1;
        x = y = 0;
    } else {
        one.offset += z * t->height * t->pitch;
    }
    return sample_tex(&one, 0, x, y, argb);
}

/* A volume at normalised (linear formats: texel) coordinates; the slice is
 * always normalised. Filtered when the title asks for it, as rc_texel does,
 * between two slices as well. An unusable one reads white. */
static void rc_volume(const Texture *t, float u, float v, float p, float out[4])
{
    uint32_t texel, mag = (t->filter >> 24) & 0xF, min = (t->filter >> 16) & 0xFF;
    float f[3], w[3], c[4];
    int32_t i[3];
    int k, j, bilinear, aniso, corners;

    tex_filter_config(&bilinear, &aniso);
    if (tex_size_from_format(t->color)) {
        u *= (float)t->width;
        v *= (float)t->height;
    }
    f[0] = u; f[1] = v; f[2] = p * (float)t->depth;
    corners = bilinear || mag == 2 || min == 2 || min == 4 || min == 6 ? 8 : 1;
    for (k = 0; k < 3; k++) {
        float at = floorf(corners == 8 ? f[k] - 0.5f : f[k]);
        w[k] = f[k] - 0.5f - at;
        i[k] = (int32_t)at;
    }
    out[0] = out[1] = out[2] = out[3] = 0.0f;
    for (k = 0; k < corners; k++) {
        float by = corners == 1 ? 1.0f
                 : (k & 1 ? w[0] : 1.0f - w[0]) * (k & 2 ? w[1] : 1.0f - w[1])
                 * (k & 4 ? w[2] : 1.0f - w[2]);
        if (by == 0.0f)
            continue;
        if (volume_texel(t, i[0] + (k & 1), i[1] + (k >> 1 & 1), i[2] + (k >> 2), &texel))
            nv2a_rc_unpack(texel, c);
        else
            c[0] = c[1] = c[2] = c[3] = 1.0f;
        for (j = 0; j < 4; j++)
            out[j] += c[j] * by;
    }
}

/* The depth at texel (u, v) of a depth texture. A title samples the depth
 * buffer it drew (shadow maps): the rasteriser keeps that one on the host,
 * not in guest memory, so it is read from there when the texture's address is
 * a depth buffer's; otherwise from the texture's own memory. */
static float depth_texel(const Texture *t, int32_t u, int32_t v, uint32_t bits)
{
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    uint32_t bpp = bits == 24 ? 4 : 2, word = 0;  /* D24S8: depth and stencil in a word */

    if (t->border_color
        && ((t->addr_u == 4 && (u < 0 || u >= (int32_t)t->width))
         || (t->addr_v == 4 && (v < 0 || v >= (int32_t)t->height))))
        word = t->border;
    else {
        uint32_t x = wrap_coord((uint32_t)u, t->width, t->addr_u);
        uint32_t y = wrap_coord((uint32_t)v, t->height, t->addr_v), zbits;
        float z;
        if (zbuf_read(t->offset, x, y, &z, &zbits, NULL))
            return z;
        if (tex_swizzled_depth(t->color))
            memcpy(&word, mem + t->offset
                   + (size_t)swizzle_offset(x, y, t->width, t->height) * bpp, bpp);
        else
            memcpy(&word, mem + t->offset + (size_t)y * t->pitch + (size_t)x * bpp, bpp);
    }
    return bits == 24 ? (float)(word >> 8) : (float)(word & 0xFFFFu);
}

/* SET_SHADOW_COMPARE_FUNC: does the coordinate compare so with the depth? */
static float shadow_compared(float ref, float z)
{
    switch (s_reg[0x1E6C / 4] & 7) {
    case 0:  return 0.0f;
    case 1:  return ref >  z ? 1.0f : 0.0f;
    case 2:  return ref == z ? 1.0f : 0.0f;
    case 3:  return ref >= z ? 1.0f : 0.0f;
    case 4:  return ref <  z ? 1.0f : 0.0f;
    case 5:  return ref != z ? 1.0f : 0.0f;
    case 6:  return ref <= z ? 1.0f : 0.0f;
    default: return 1.0f;
    }
}

/* A depth texture sampled at (u, v) with r = `ref`, both divided by q: how
 * many of the texels pass the compare, all four channels alike. With a
 * linear filter, the four around the point weighted as a bilinear tap. */
static void rc_shadow(const Texture *t, float u, float v, float ref,
                      uint32_t bits, float out[4])
{
    float most = bits == 24 ? 16777215.0f : 65535.0f, r;
    int j;

    if (tex_size_from_format(t->color)) {
        u *= (float)t->width;
        v *= (float)t->height;
    }
    ref = ref < 0.0f ? 0.0f : (ref > most ? most : ref);
    if (((t->filter >> 24) & 0xF) == 1) {         /* MAG nearest */
        r = shadow_compared(ref, depth_texel(t, (int32_t)floorf(u),
                                             (int32_t)floorf(v), bits));
    } else {
        float fu = u - 0.5f, fv = v - 0.5f;
        int32_t iu = (int32_t)floorf(fu), iv = (int32_t)floorf(fv);
        float wu = fu - (float)iu, wv = fv - (float)iv;
        float p00 = shadow_compared(ref, depth_texel(t, iu,     iv,     bits));
        float p10 = shadow_compared(ref, depth_texel(t, iu + 1, iv,     bits));
        float p01 = shadow_compared(ref, depth_texel(t, iu,     iv + 1, bits));
        float p11 = shadow_compared(ref, depth_texel(t, iu + 1, iv + 1, bits));
        r = (p00 * (1.0f - wu) + p10 * wu) * (1.0f - wv)
          + (p01 * (1.0f - wu) + p11 * wu) * wv;
    }
    for (j = 0; j < 4; j++)
        out[j] = r;
}

/* The stage whose result stage `st` takes as its input (xemu input_tex):
 * stage 1 always reads stage 0; stages 2 and 3 are wired by
 * SET_SHADER_OTHER_STAGE_INPUT, bits 16-17 and 20-21. */
static int rc_input_stage(int st)
{
    uint32_t v = s_gpu.rc.other_stage_input;
    int in = st == 2 ? (int)((v >> 16) & 3) : st == 3 ? (int)((v >> 20) & 3) : 0;
    return st && in < st ? in : -1;   /* only an earlier stage has a result */
}

/* RECOMP_BUMP_ENV=1: the CPU rasteriser draws the bump environment map stages.
 * Off, they read zero. */
static int bump_env_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("RECOMP_BUMP_ENV");
        on = e && *e && strcmp(e, "0") != 0;
    }
    return on;
}

/* What texture stage `st` contributes, by its SHADER_STAGE_PROGRAM mode
 * (xemu psh.c). `prev` is the stage before's result, NULL for stage 0.
 * Returns 0 when a clip-plane stage kills the pixel. */
static int rc_stage_fetch(int st, const float c[4], const float *cx,
                          const float *cy, const float *prev, float out[4])
{
    const Texture *t = &s_gpu.texs[st];
    uint32_t mode = (s_gpu.rc.stage_program >> (st * 5)) & 0x1F, j;
    float q = c[3] != 0.0f ? c[3] : 1.0f;

    switch (mode) {
    case 0:                                       /* NONE */
        out[0] = out[1] = out[2] = 0.0f; out[3] = 1.0f;
        return 1;
    case 1: case 2:                               /* PROJECT2D / 3D */
        if (depth_texel_bits(t->color) && t->valid) {
            rc_shadow(t, c[0] / q, c[1] / q, c[2] / q, depth_texel_bits(t->color), out);
            return 1;
        }
        if (mode == 2 && t->depth && volume_textures_on()) {
            rc_volume(t, c[0] / q, c[1] / q, c[2] / q, out);
            return 1;
        }
        if (cx && cy) {                           /* neighbours: the gradient */
            float qx = cx[3] != 0.0f ? cx[3] : 1.0f, qy = cy[3] != 0.0f ? cy[3] : 1.0f;
            float u = c[0] / q, v = c[1] / q;
            float g[4] = { cx[0] / qx - u, cx[1] / qx - v,
                           cy[0] / qy - u, cy[1] / qy - v };
            rc_texel(t, 0, u, v, g, out);
            return 1;
        }
        rc_texel(t, 0, c[0] / q, c[1] / q, NULL, out);
        return 1;
    case 3:                                       /* CUBEMAP */
        rc_cube(t, c[0], c[1], c[2], out);
        return 1;
    case 4:                                       /* PASSTHRU */
        for (j = 0; j < 4; j++)
            out[j] = c[j] < 0.0f ? 0.0f : (c[j] > 1.0f ? 1.0f : c[j]);
        return 1;
    case 5:                                       /* CLIPPLANE */
        out[0] = out[1] = out[2] = out[3] = 0.0f;
        for (j = 0; j < 4; j++) {
            int ge = (s_gpu.rc.clip_plane_mode >> (st * 4 + j)) & 1;
            if (ge ? c[j] >= 0.0f : c[j] < 0.0f)
                return 0;
        }
        return 1;
    case 6: case 7: {                             /* BUMPENVMAP, _LUMINANCE */
        /* The stage before's texel is a signed (du, dv) in its blue and green
         * bytes: V8U8 and X8L8V8U8 are the bytes of G8B8 and X8R8G8B8, read
         * as two's complement. The stage's matrix turns it into an offset
         * of this stage's coordinates, in their own units: normalised for a
         * swizzled texture, texels for a linear one, since rc_texel scales
         * after the offset is added (xemu psh.c: norm(pT.xy + dsdt)). Mode 7
         * then scales the texel, alpha too, by SCALE * L + OFFSET, L the
         * stage before's red byte, unclamped (xemu; D3D's texbeml). */
        float d[2], u = c[0] / q, v = c[1] / q;
        if (!bump_env_on()) {
            out[0] = out[1] = out[2] = out[3] = 0.0f;
            return 1;
        }
        if (!prev) {
            out[0] = out[1] = out[2] = 0.0f; out[3] = 1.0f;
            return 1;
        }
        for (j = 0; j < 2; j++) {
            float b = floorf(prev[2 - j] * 255.0f + 0.5f);
            d[j] = (b >= 128.0f ? b - 256.0f : b) / 127.0f;
        }
        u += t->bump[0] * d[0] + t->bump[2] * d[1];
        v += t->bump[1] * d[0] + t->bump[3] * d[1];
        rc_texel(t, 0, u, v, NULL, out);
        if (mode == 7) {
            float l = t->bump[4] * prev[0] + t->bump[5];
            for (j = 0; j < 4; j++)
                out[j] *= l;
        }
        return 1;
    }
    default:
        /* ponytail: the BRDF mode reads zero -- add it when a title's look
         * depends on it -- and DOT_ZW without its switch. The other dot-product
         * modes are rc_dot_stage's. */
        out[0] = out[1] = out[2] = out[3] = 0.0f;
        return 1;
    }
}

/* Stage st's alpha kill (4) and colour key mode (1 to 3), 0 when it is off or
 * the stage reads no texel: none, or a mode that reads zero here. */
static uint32_t stage_cuts(int st)
{
    uint32_t mode = rc_stage_mode(st);

    if (!texel_kill_on() || !s_gpu.texs[st].valid || !mode || mode == 4 || mode == 5
        || mode == 8 || mode == 0x0A || mode == 0x11 || ((mode == 6 || mode == 7) && !bump_env_on()))
        return 0;
    return s_reg[(0x1B0C + 0x40 * st) / 4] & 7;
}

/* What a stage's texel can do to its pixel besides colour it: SET_TEXTURE_CONTROL0
 * bit 2, alpha kill, drops the pixel where the texture's alpha is 0; bits 0-1
 * say what a texel in the stage's SET_COLOR_KEY_COLOR becomes: 1 loses its
 * alpha, 2 its alpha and colour, 3 drops the pixel. A dropped pixel leaves no
 * depth either, whether or not the combiners use the stage. Returns 0 for it.
 * RECOMP_TEXEL_KILL=1 turns both on; off, the default, they are ignored.
 *
 * c: the stage's coordinates; out: what the stage read.
 * ponytail: with a filter the nearest texel is the one held against the key.
 * Keys are compared as A8R8G8B8, which is certain for 32-bit textures only. */
static int texel_cut(int st, const float c[4], float out[4])
{
    {
        const Texture *t = &s_gpu.texs[st];
        uint32_t mode = (s_gpu.rc.stage_program >> (st * 5)) & 0x1F;
        uint32_t ctl = stage_cuts(st), texel, care = 0xFFFFFFFFu;
        float q = c[3] != 0.0f ? c[3] : 1.0f, u = c[0] / q, v = c[1] / q;

        if (!ctl)
            return 1;
        if (mode == 2 && t->depth && volume_textures_on())
            return !(ctl & 4) || out[3] != 0.0f;  /* ponytail: no colour key in a volume */
        if ((ctl & 4) && out[3] == 0.0f)
            return 0;
        if (!(ctl & 3) || mode > 2)
            return 1;
        if (tex_size_from_format(t->color)) {
            u *= (float)t->width;
            v *= (float)t->height;
        }
        if (!sample_tex(t, 0, (uint32_t)(int32_t)floorf(u),
                        (uint32_t)(int32_t)floorf(v), &texel))
            return 1;
        switch (t->color) {                       /* no alpha: X1R5G5B5, R5G6B5, X8R8G8B8 */
        case 0x03: case 0x05: case 0x07: case 0x11: case 0x1C: case 0x1E:
            care = 0x00FFFFFFu;
            break;
        }
        if ((texel ^ s_reg[(0x0AE0 + 4 * st) / 4]) & care)
            return 1;
        if ((ctl & 3) == 3)
            return 0;
        if ((ctl & 3) == 2)
            out[0] = out[1] = out[2] = 0.0f;
        out[3] = 0.0f;
        return 1;
    }
}

/* The fixed-function fog unit, per vertex, from the program's oFog.x
 * (xemu vsh.c). Fog disabled reads as factor 1: no fog. */
static float fog_factor(float d)
{
    float f, px = s_gpu.fog_param[0], py = s_gpu.fog_param[1];
    if (!s_gpu.fog_enable)
        return 1.0f;
    /* An infinite distance -- W fog on a pre-transformed vertex whose RHW is
     * 0, as 2D quads and movies send -- means no fog in LINEAR and EXP and
     * full fog in the others (xemu vsh.c). */
    if (isinf(d))
        return s_gpu.fog_mode == 0x801 || s_gpu.fog_mode == 0x802
               || s_gpu.fog_mode == 0x803 ? 0.0f : 1.0f;
    switch (s_gpu.fog_mode) {
    case 0x800: case 0x802:                       /* EXP, EXP_ABS */
        f = px + exp2f(d * py * 16.0f) - 1.5f;
        break;
    case 0x801: case 0x803:                       /* EXP2, EXP2_ABS */
        f = px + exp2f(-d * d * py * py * 32.0f) - 1.5f;
        break;
    default:                                      /* LINEAR, LINEAR_ABS */
        f = px + d * py - 1.0f;
        break;
    }
    if (s_gpu.fog_mode == 0x802 || s_gpu.fog_mode == 0x803
        || s_gpu.fog_mode == 0x804)
        f = fabsf(f);
    if (f != f)
        f = 1.0f;
    return f < 0.0f ? 0.0f : (f > 1.0f ? 1.0f : f);
}

static int alpha_test_pass(float a)
{
    int v = (int)(a * 255.0f + 0.5f), r = (int)(s_gpu.alpha_ref & 0xFF);
    switch (s_gpu.alpha_func) {
    case 0x200: return 0;                         /* NEVER    */
    case 0x201: return v <  r;                    /* LESS     */
    case 0x202: return v == r;                    /* EQUAL    */
    case 0x203: return v <= r;                    /* LEQUAL   */
    case 0x204: return v >  r;                    /* GREATER  */
    case 0x205: return v != r;                    /* NOTEQUAL */
    case 0x206: return v >= r;                    /* GEQUAL   */
    default:    return 1;                         /* ALWAYS   */
    }
}

/* Everything a triangle's pixels need, computed once per triangle, so the
 * pixel loop can run over any subset of rows on any thread. */
typedef struct {
    uint8_t *mem;
    uint32_t bpp;
    const Nv2aVshOutput *va, *vb, *vc;
    const float *a, *b, *c;
    float iw[3], uv[3][2], stc[3][4][4], vfog[3], fogc[4], inv_area;
    float dl[3][2];                  /* d(l0,l1,l2)/dx and /dy, for texel gradients */
    float zlo, zhi;                  /* the corners' depth range */
    float zmax;                      /* largest depth the zeta format holds */
    int wbuf, wclip;                 /* depth is w; see depth_of_w */
    int zstage;                      /* the stage that replaces depth, or 0 */
    int cuts;                        /* a texel may drop the pixel: see texel_cut */
    float wmin, wmax;                /* SET_CLIP_MIN/MAX */
    float *zb;
    uint8_t *sb;                     /* stencil; NULL with the test off */
    StencilState st;
    int own[3];                      /* w0's, w1's, w2's edge is a top or left one */
    int minx, maxx, miny, maxy, use_rc, textured;
    float zoff;                      /* polygon offset; stays in [0, zmax] */
    Nv2aLine line;                   /* is_line: the line this stands for */
    int is_line;
} XfTri;

/* What a run of rows counted. pixels: passed the depth and alpha tests with
 * colour writes on; written: reached the surface (put_pixel_at); max: the
 * brightest colour written. */
typedef struct { uint64_t depth_fail, pixels, written; uint32_t zpass, max; } XfCount;

static void xf_count_add(XfCount *to, const XfCount *from)
{
    to->depth_fail += from->depth_fail;
    to->pixels += from->pixels;
    to->written += from->written;
    to->zpass += from->zpass;
    if ((from->max & 0x00FFFFFFu) > (to->max & 0x00FFFFFFu))
        to->max = from->max;
}

/* Perspective-correct 1/w at the barycentrics (l0, l1, l2) moved one pixel
 * right (axis 0) or down (axis 1), and the matching barycentrics. */
static float xf_step_l(const XfTri *T, float l0, float l1, float l2, int axis,
                       float *m0, float *m1, float *m2)
{
    *m0 = l0 + T->dl[0][axis];
    *m1 = l1 + T->dl[1][axis];
    *m2 = l2 + T->dl[2][axis];
    return *m0 * T->iw[0] + *m1 * T->iw[1] + *m2 * T->iw[2];
}

/* A w-buffer's depth at a pixel (see nv2a_wbuffer.h), polygon offset included;
 * 0 when SET_CLIP_MIN/MAX cut the pixel away. Kept within the corners' own w,
 * so that a surface at one w has one depth. */
static int depth_of_w(const XfTri *T, float l0, float l1, float l2, float *z)
{
    double w = 1.0 / ((double)l0 * T->iw[0] + (double)l1 * T->iw[1]
                    + (double)l2 * T->iw[2]);

    w = w > T->zhi ? T->zhi : (w < T->zlo ? T->zlo : w);
    if (T->wclip) {
        int out = w < T->wmin || w > T->wmax;
        if (out && T->wclip == 1)
            return 0;
        if (out)
            w = w < T->wmin ? T->wmin : T->wmax;
    }
    w = floor(w + T->zoff);
    /* Past the last step fails LESS against a cleared buffer, as a z does. */
    *z = w < 0.0 ? 0.0f : (float)(T->zoff != 0.0f && w > T->zmax ? T->zmax : w);
    return 1;
}

/* Texture coordinate of stage `st` one pixel over, as the pixel loop makes it. */
static void xf_tc_step(const XfTri *T, int st, float l0, float l1, float l2,
                       int axis, float out[4])
{
    float m0, m1, m2, pw = xf_step_l(T, l0, l1, l2, axis, &m0, &m1, &m2);
    int j;

    for (j = 0; j < 4; j++)
        out[j] = (m0 * T->stc[0][st][j] + m1 * T->stc[1][st][j]
                + m2 * T->stc[2][st][j]) / pw;
}

/* ---- dot-product and dependent stages -------------------------------------
 *
 * A stage of these modes works on the colour an earlier stage read, a normal
 * map as a rule. A dot-product stage takes its coordinate (s, t, r) times that
 * colour's (r, g, b), so two or three in a row multiply a normal by a matrix,
 * and the last of them reads its texture there: at the point (DOT_ST), in the
 * direction (DOT_STR_CUBE), or in the direction the eye is reflected about it
 * (DOT_RFLCT_SPEC). A dependent stage takes two of the channels for its
 * coordinates. The rules are those of OpenGL's NV_texture_shader. A stage whose
 * row is not complete reads zero.
 *
 * ponytail: DOT_STR_3D reads a volume under RECOMP_VOLUME_TEXTURES=1 only, as
 * PROJECT3D does, and the mappings of 16-bit normals (HILO) read zero: that
 * texture is not sampled here. */
enum { DOT_ST = 0x09, DOT_ZW = 0x0A, DOT_RFLCT_DIFF = 0x0B, DOT_RFLCT_SPEC = 0x0C, DOT_STR_3D = 0x0D,
       DOT_STR_CUBE = 0x0E, DPNDNT_AR = 0x0F, DPNDNT_GB = 0x10, DOT_PRODUCT = 0x11,
       DOT_RFLCT_SPEC_CONST = 0x12 };

/* Each stage's dot product and q; `rows` has a bit for a stage that has them. */
typedef struct { float dot[4], q[4]; uint32_t rows; } RcDots;

/* RECOMP_DEPTH_REPLACE=1: a DOT_ZW stage gives the pixel its depth, the dot
 * product of the stage before it over its own, in steps of the depth buffer and
 * rounded down. So it is in the numbers a console prints in nxdk_pgraph_tests'
 * "DotZW gradient". Off, the mode reads zero and the depth stays z. */
static int depth_replace_on(void)
{
    static int on = -1;

    if (on < 0) {
        const char *e = getenv("RECOMP_DEPTH_REPLACE");
        on = e && *e && *e != '0';
    }
    return on;
}

/* The stage that replaces depth, or 0. */
static int depth_replacing_stage(void)
{
    int st;

    for (st = 2; st < 4; st++)
        if (rc_stage_mode(st) == DOT_ZW && rc_stage_mode(st - 1) == 0x11 && depth_replace_on())
            return st;
    return 0;
}

static uint32_t rc_stage_mode(int st)
{
    return (s_gpu.rc.stage_program >> (st * 5)) & 0x1F;
}

static int rc_is_dot_mode(uint32_t mode)
{
    return mode == DOT_ST || (mode >= DOT_RFLCT_DIFF && mode <= DOT_RFLCT_SPEC_CONST)
        || (mode == DOT_ZW && depth_replace_on());
}

/* The stage whose colour stage `st` works on: stage 0 for stage 1, and as
 * SET_SHADER_OTHER_STAGE_INPUT says for the two after it. */
static int rc_dot_input(int st)
{
    uint32_t v = s_reg[0x1E78 / 4];

    return st == 2 ? (int)((v >> 16) & 0xF) : st == 3 ? (int)((v >> 20) & 0xF) : 0;
}

/* A channel of that colour as SET_DOT_RGBMAPPING reads it: 0 to 1, or -1 to 1
 * with 128 for 0 (D3D), or the byte as two's complement: (2b + 1) / 255, which
 * has no 0 (GL), or b / 127. Where 0 falls is as console pictures show it. */
static float rc_dot_mapped(float c, uint32_t map)
{
    float b = floorf(c * 255.0f + 0.5f);

    if (map == 0)
        return c;
    if (map == 1)
        return (c * 255.0f - 128.0f) / 127.0f;
    if (b >= 128.0f)
        b -= 256.0f;
    return map == 2 ? (2.0f * b + 1.0f) / 255.0f : b / 127.0f;
}

/* That colour as the three numbers a dot product takes. Mappings 4 and 7 read
 * it as two of 16 bits, alpha with red and green with blue: 0 to 1 with 1 for
 * the third, or -1 to 1 with the third that makes the length 1. Returns 0 for 5
 * and 6, which a console refuses. */
static int rc_dot_vector(const float t[4], uint32_t map, float n[3])
{
    float z;
    int j;

    if (map == 5 || map == 6)
        return 0;
    if (map < 4) {
        for (j = 0; j < 3; j++)
            n[j] = rc_dot_mapped(t[j], map);
        return 1;
    }
    n[0] = floorf((t[3] * 256.0f + t[0]) * 255.0f + 0.5f);
    n[1] = floorf((t[1] * 256.0f + t[2]) * 255.0f + 0.5f);
    for (j = 0; j < 2; j++)
        n[j] = map == 4 ? n[j] / 65535.0f
             : (n[j] >= 32768.0f ? n[j] - 65536.0f : n[j]) / 32767.0f;
    z = 1.0f - n[0] * n[0] - n[1] * n[1];
    n[2] = map == 4 ? 1.0f : z > 0.0f ? sqrtf(z) : 0.0f;
    return 1;
}

/* Stage st's dot product and q, the colours of the stages below `have` being
 * known. Returns 0 when it needs another, or has no mapping. */
static int rc_stage_dot(const XfTri *T, int st, int have, const float l[3], float pw,
                        const float (*t)[4], RcDots *d)
{
    int in = rc_dot_input(st), j;
    float c[4], n[3];

    if (in >= have)                               /* stage 0 has none before it */
        return 0;
    if (!rc_dot_vector(t[in], (s_reg[0x1E74 / 4] >> ((st - 1) * 4)) & 7, n))
        return 0;
    for (j = 0; j < 4; j++)
        c[j] = (l[0] * T->stc[0][st][j] + l[1] * T->stc[1][st][j]
              + l[2] * T->stc[2][st][j]) / pw;
    d->dot[st] = 0.0f;
    for (j = 0; j < 3; j++)
        d->dot[st] += c[j] * n[j];
    d->q[st] = c[3];
    d->rows |= 1u << st;
    return 1;
}

/* What stage st of one of these modes contributes to a pixel, into t[st]. */
static void rc_dot_stage(const XfTri *T, int st, const float l[3], float pw,
                         float (*t)[4], RcDots *d)
{
    const Texture *tex = &s_gpu.texs[st];
    uint32_t mode = rc_stage_mode(st), before, after;
    float *out = t[st];

    out[0] = out[1] = out[2] = out[3] = 0.0f;
    if (mode == DPNDNT_AR || mode == DPNDNT_GB) {
        int in = rc_dot_input(st), ar = mode == DPNDNT_AR;
        if (in < st)
            rc_texel(tex, 0, t[in][ar ? 3 : 1], t[in][ar ? 0 : 2], NULL, out);
        return;
    }
    if (!rc_stage_dot(T, st, st, l, pw, (const float (*)[4])t, d) || mode == DOT_PRODUCT || mode == DOT_ZW
        || !(d->rows & 1u << (st - 1)))
        return;
    before = rc_stage_mode(st - 1);
    if (mode == DOT_ST) {
        if (before == DOT_PRODUCT)
            rc_texel(tex, 0, d->dot[st - 1], d->dot[st], NULL, out);
        return;
    }
    if (mode == DOT_RFLCT_DIFF) {                 /* the normal itself: the next stage has its z */
        after = st == 2 ? rc_stage_mode(3) : 0;
        if (before == DOT_PRODUCT && (after == DOT_RFLCT_SPEC || after == DOT_RFLCT_SPEC_CONST)
            && rc_stage_dot(T, 3, 2, l, pw, (const float (*)[4])t, d))
            rc_cube(tex, d->dot[1], d->dot[2], d->dot[3], out);
        return;
    }
    if (st != 3 || rc_stage_mode(1) != DOT_PRODUCT || !(d->rows & 2))
        return;
    if (mode == DOT_STR_3D || mode == DOT_STR_CUBE) {
        if (before != DOT_PRODUCT)
            return;
        if (mode == DOT_STR_3D && tex->depth && volume_textures_on())
            rc_volume(tex, d->dot[1], d->dot[2], d->dot[3], out);
        else if (mode == DOT_STR_3D)
            rc_texel(tex, 0, d->dot[1], d->dot[2], NULL, out);
        else
            rc_cube(tex, d->dot[1], d->dot[2], d->dot[3], out);
        return;
    }
    if (before == DOT_PRODUCT || before == DOT_RFLCT_DIFF) {
        /* R = 2 N (N.E) / (N.N) - E, the eye from the stages' q or from
         * SET_EYE_VECTOR. */
        const float *n = &d->dot[1];
        float e[3], nn, k;
        if (mode == DOT_RFLCT_SPEC)
            memcpy(e, &d->q[1], sizeof e);
        else
            memcpy(e, &s_reg[0x181C / 4], sizeof e);
        nn = n[0] * n[0] + n[1] * n[1] + n[2] * n[2];
        if (nn == 0.0f)                           /* no normal: no direction either */
            e[0] = e[1] = e[2] = 0.0f;
        k = nn != 0.0f ? 2.0f * (n[0] * e[0] + n[1] * e[1] + n[2] * e[2]) / nn : 0.0f;
        rc_cube(tex, k * n[0] - e[0], k * n[1] - e[1], k * n[2] - e[2], out);
    }
}

/* xf_tc_step for the fixed-function uv. */
static void xf_uv_step(const XfTri *T, float l0, float l1, float l2, int axis,
                       float *u, float *v)
{
    float m0, m1, m2, pw = xf_step_l(T, l0, l1, l2, axis, &m0, &m1, &m2);

    *u = (m0 * T->uv[0][0] + m1 * T->uv[1][0] + m2 * T->uv[2][0]) / pw;
    *v = (m0 * T->uv[0][1] + m1 * T->uv[1][1] + m2 * T->uv[2][1]) / pw;
}

#include "nv2a_raster_span.h"

/* Can the grouped pixels (RECOMP_RASTER_SPANS) draw this triangle? They know the
 * plain pixel stage; what the opt-in parts below add to it goes one by one. */
static int spans_fit(const XfTri *T)
{
    int st;

    if (T->is_line || T->wbuf || T->zstage || T->cuts || T->sb || s_wclip.on || logic_op())
        return 0;
    for (st = 0; st < 4; st++) {
        uint32_t mode = rc_stage_mode(st);
        if (mode > 5 || (mode == 2 && s_gpu.texs[st].depth && volume_textures_on()))
            return 0;                        /* bump, dot products, a volume */
    }
    return 1;
}

/* Rows y0, y0+step, ... < maxy of triangle T. */
static void xf_rows(const XfTri *T, int y0, int step, XfCount *cnt)
{
    const float *a = T->a, *b = T->b, *c = T->c;
    const Nv2aVshOutput *va = T->va, *vb = T->vb, *vc = T->vc;
    int x, y, k, bilinear, aniso;

    tex_filter_config(&bilinear, &aniso);
    if (spans_fit(T) && span_rows(T, y0, step, cnt))    /* RECOMP_RASTER_SPANS */
        return;
    for (y = y0; y < T->maxy; y += step) {
        for (x = T->minx; x < T->maxx; x++) {
            float px = (float)x + 0.5f, py = (float)y + 0.5f;
            float w0 = (b[0] - a[0]) * (py - a[1]) - (b[1] - a[1]) * (px - a[0]);
            float w1 = (c[0] - b[0]) * (py - b[1]) - (c[1] - b[1]) * (px - b[0]);
            float w2 = (a[0] - c[0]) * (py - c[1]) - (a[1] - c[1]) * (px - c[0]);
            float l0, l1, l2, z, col[4], pw;
            uint32_t argb;
            if (T->is_line ? !nv2a_line_covers(&T->line, px, py)
             : !((w0 >= 0 && w1 >= 0 && w2 >= 0)
               || (w0 <= 0 && w1 <= 0 && w2 <= 0)))
                continue;
            if (s_wclip.on && window_clipped(x, y))
                continue;
            if (T->sb && !T->is_line && xf_not_owned(T->own, w0, w1, w2))
                continue;
            /* w1 is opposite a, w2 opposite b, w0 opposite c. */
            l0 = w1 * T->inv_area; l1 = w2 * T->inv_area; l2 = w0 * T->inv_area;
            z = l0 * a[2] + l1 * b[2] + l2 * c[2];
            /* Interpolated in float, a quad drawn exactly at the far plane
             * (z = 0xFFFFFF, as 2D movie backdrops are) rounds to 0x1000000
             * in scattered pixels and then fails LEQUAL against the cleared
             * buffer: vertical streaks through every movie. Interpolation
             * can never leave the corners' own range, so clamp to that, not
             * to the zeta range: a triangle wholly beyond the far plane must
             * still fail the test against a cleared buffer. */
            if (z > T->zhi) z = T->zhi;
            else if (z < T->zlo) z = T->zlo;
            if (T->wbuf && !T->zstage && !depth_of_w(T, l0, l1, l2, &z))
                continue;
            if (T->zoff != 0.0f && !T->wbuf) { /* polygon offset, see raster_xf_triangle */
                z += T->zoff;
                z = z < 0.0f ? 0.0f : (z > T->zmax ? T->zmax : z);
            }
            {
                float *zp = T->zb ? &T->zb[(size_t)y * NV_ZBUF_W + x] : NULL;
                uint8_t *sp = T->sb ? &T->sb[(size_t)y * NV_ZBUF_W + x] : NULL;
                int shade = (s_gpu.color_mask & 0x01010101u) || s_gpu.alpha_test || T->zstage || T->cuts;
                int fate = XF_PASSES;
                /* Depth test, then shade, then alpha test, and only then the
                 * depth write: an alpha-tested texel that is cut away must
                 * not leave its depth behind (foliage, fences). A pixel that
                 * fails goes on only if it may change the stencil. */
                if (sp && !stencil_pass(&T->st, *sp)) {
                    fate = XF_SFAIL;
                } else if (zp && s_gpu.depth_test && !T->zstage && !depth_pass(z, *zp)) {
                    fate = XF_ZFAIL;
                    cnt->depth_fail++;
                }
                if (fate != XF_PASSES && (!sp || T->st.op[fate] == NV_STENCIL_KEEP))
                    continue;
                argb = 0;
                if (shade) {
                    /* Colours and fog as the texture coordinates: across the
                     * triangle in the eye's space, weighted by 1 / w. Linear on
                     * the screen, a triangle whose near corners lie far off
                     * the surface takes the far corner's colour alone. */
                    float m0 = l0 * T->iw[0], m1 = l1 * T->iw[1], m2 = l2 * T->iw[2];
                    pw = m0 + m1 + m2;
                    for (k = 0; k < 4; k++)
                        col[k] = (m0 * va->d0[k] + m1 * vb->d0[k] + m2 * vc->d0[k]) / pw;
                    if (T->use_rc) {
                        float d1[4], fog[4], t[4][4], out[4], tc[4];
                        RcDots dots;
                        int st, j, keep = 1;
                        dots.rows = 0;
                        for (k = 0; k < 4; k++)
                            d1[k] = (m0 * va->d1[k] + m1 * vb->d1[k] + m2 * vc->d1[k]) / pw;
                        fog[0] = T->fogc[0]; fog[1] = T->fogc[1]; fog[2] = T->fogc[2];
                        fog[3] = (m0 * T->vfog[0] + m1 * T->vfog[1] + m2 * T->vfog[2]) / pw;
                        for (st = 0; st < 4 && keep; st++) {
                            if (!((s_gpu.rc.stage_program >> (st * 5)) & 0x1F)) {
                                t[st][0] = t[st][1] = t[st][2] = 0.0f;
                                t[st][3] = 1.0f;
                                continue;
                            }
                            if (rc_is_dot_mode(rc_stage_mode(st)) && dot_stages()) {
                                const float l[3] = { l0, l1, l2 };
                                rc_dot_stage(T, st, l, pw, t, &dots);
                                keep = !(stage_cuts(st) & 4) || t[st][3] != 0.0f;
                                continue;
                            }
                            for (j = 0; j < 4; j++)
                                tc[j] = (l0 * T->stc[0][st][j] + l1 * T->stc[1][st][j]
                                       + l2 * T->stc[2][st][j]) / pw;
                            if (aniso) {
                                /* The same coordinate one pixel right and one
                                 * down: the difference is the gradient. */
                                float tcx[4], tcy[4];
                                xf_tc_step(T, st, l0, l1, l2, 0, tcx);
                                xf_tc_step(T, st, l0, l1, l2, 1, tcy);
                                keep = rc_stage_fetch(st, tc, tcx, tcy, rc_input_stage(st) >= 0 ? t[rc_input_stage(st)] : NULL, t[st]);
                            } else {
                                keep = rc_stage_fetch(st, tc, NULL, NULL, rc_input_stage(st) >= 0 ? t[rc_input_stage(st)] : NULL, t[st]);
                            }
                            keep = keep && texel_cut(st, tc, t[st]);
                        }
                        if (!keep)
                            continue;
                        if (T->zstage) {
                            uint32_t both = 3u << (T->zstage - 1);
                            float znew = floorf(dots.dot[T->zstage - 1] / dots.dot[T->zstage]);
                            /* outside SET_CLIP_MIN/MAX, or nothing: no pixel */
                            if ((dots.rows & both) != both || !(znew >= 0.0f)
                                || (T->wclip ? znew < T->wmin || znew > T->wmax : znew > T->zmax))
                                continue;
                            z = znew;
                            if (fate == XF_PASSES && zp && s_gpu.depth_test && !depth_pass(z, *zp)) {
                                fate = XF_ZFAIL;
                                cnt->depth_fail++;
                                if (!sp || T->st.op[fate] == NV_STENCIL_KEEP)
                                    continue;
                            }
                        }
                        nv2a_rc_eval(&s_gpu.rc, col, d1, fog,
                                     (const float (*)[4])t, out);
                        if (s_gpu.alpha_test && !alpha_test_pass(out[3]))
                            continue;
                        argb = pack_color(out);
                    } else {
                        argb = pack_color(col);
                        if (T->textured) {
                            uint32_t texel;
                            float tu, tv;
                            tu = (l0 * T->uv[0][0] + l1 * T->uv[1][0] + l2 * T->uv[2][0]) / pw;
                            tv = (l0 * T->uv[0][1] + l1 * T->uv[1][1] + l2 * T->uv[2][1]) / pw;
                            if (bilinear) {
                                uint32_t acc[4] = {0, 0, 0, 0}, n = 1, i;
                                float tap0[2] = {0.0f, 0.0f}, dtap[2] = {0.0f, 0.0f};
                                if (aniso) {
                                    float ux, vx, uy, vy, gx[2], gy[2];
                                    xf_uv_step(T, l0, l1, l2, 0, &ux, &vx);
                                    xf_uv_step(T, l0, l1, l2, 1, &uy, &vy);
                                    gx[0] = ux - tu; gx[1] = vx - tv;
                                    gy[0] = uy - tu; gy[1] = vy - tv;
                                    n = aniso_footprint(gx, gy, (uint32_t)aniso, tap0, dtap);
                                }
                                for (i = 0; i < n; i++)
                                    if (!bilinear_accum(tu + tap0[0] + (float)i * dtap[0],
                                                        tv + tap0[1] + (float)i * dtap[1], acc))
                                        break;
                                if (i == n)
                                    argb = modulate(filter_result(acc, n), col);
                            } else if (sample_texture((uint32_t)(int32_t)floorf(tu),
                                                      (uint32_t)(int32_t)floorf(tv), &texel))
                                argb = modulate(texel, col);
                        }
                        if (s_gpu.alpha_test
                            && !alpha_test_pass((float)(argb >> 24) / 255.0f))
                            continue;
                    }
                }
                if (sp)
                    *sp = stencil_result(&T->st, fate, *sp);
                if (fate != XF_PASSES)
                    continue;
                if (zp && s_gpu.depth_mask)
                    *zp = z;
                if (s_gpu.zpass_enable)
                    cnt->zpass++;
                if (!(s_gpu.color_mask & 0x01010101u))
                    continue;              /* colour writes off: depth only */
                cnt->pixels++;
            }
            if (put_pixel_at(T->bpp, x, y, argb)) {
                cnt->written++;
                note_pixel_max(&cnt->max, argb);
            }
        }
    }
}

/* Worker threads for big triangles.
 *
 * The rasteriser is a software GPU, and a Burnout 3 frame is dominated by a
 * handful of full-screen passes -- composites, blurs, the menu backdrops --
 * each two triangles of 300,000 pixels through the register combiners. Those
 * split cleanly by row: every pixel reads only its own depth and colour, so
 * interleaved rows on N threads need no locking. Small triangles stay on the
 * executor thread, where waking workers would cost more than it saves.
 * RECOMP_RASTER_THREADS=<n> sets the count (1 = off); the default leaves a
 * few cores for the title and the host.
 * Each worker counts its pixels in its own XfCount (put_pixel_at), folded
 * into s_gpu once the batch is done. */
#define NV_RASTER_MAX_THREADS 16
#define NV_RASTER_MT_MIN_PIXELS 8192

/* Worker k owns the rows y with y % n == k, for every triangle of the run,
 * in submission order. Each pixel therefore sees its triangles in the order
 * the title drew them, whichever thread draws it. */
static void xf_rows_owned(const XfTri *tris, int ntris, int k, int n,
                          XfCount *cnt)
{
    int i;
    for (i = 0; i < ntris; i++) {
        int y0 = tris[i].miny + ((k - tris[i].miny) % n + n) % n;
        xf_rows(&tris[i], y0, n, cnt);
    }
}

/* Workers that actually drew in the most recent batch, and the configured
 * pool size. Diagnostics, and the only way a test can tell a pool that ran
 * from a pool that was merely created -- tests/nv2a_raster_posix_pool. */
static int s_raster_last_workers = 1;
int nv2a_raster_last_workers(void) { return s_raster_last_workers; }

/* Pixels written so far, as the [GPU] report counts them: for a test that
 * the pool's workers lose none. */
uint64_t nv2a_raster_pixels_written(void) { return s_gpu.pixels; }

#if defined(_WIN32)
static struct {
    int n;                                  /* threads incl. the caller */
    HANDLE start[NV_RASTER_MAX_THREADS], done;
    volatile LONG pending;
    const XfTri *tris;
    int ntris;
    XfCount cnt[NV_RASTER_MAX_THREADS];
} s_pool;

static DWORD WINAPI raster_worker(LPVOID arg)
{
    int k = (int)(intptr_t)arg;
    for (;;) {
        WaitForSingleObject(s_pool.start[k], INFINITE);
        {
            /* Counted on the stack and stored once: the workers' slots in
             * s_pool.cnt share cache lines. */
            XfCount mine = {0, 0, 0, 0, 0};
            xf_rows_owned(s_pool.tris, s_pool.ntris, k, s_pool.n, &mine);
            s_pool.cnt[k] = mine;
        }
        if (InterlockedDecrement(&s_pool.pending) == 0)
            SetEvent(s_pool.done);
    }
    return 0;
}

static int raster_pool_size(void)
{
    static int init;
    if (!init) {
        const char *e = getenv("RECOMP_RASTER_THREADS");
        SYSTEM_INFO si;
        int n, k;
        init = 1;
        GetSystemInfo(&si);
        n = e ? atoi(e) : (int)si.dwNumberOfProcessors - 4;
        if (n < 1) n = 1;
        if (n > NV_RASTER_MAX_THREADS) n = NV_RASTER_MAX_THREADS;
        s_pool.n = n;
        if (n > 1) {
            s_pool.done = CreateEventA(NULL, FALSE, FALSE, NULL);
            for (k = 0; k < n - 1; k++) {
                s_pool.start[k] = CreateEventA(NULL, FALSE, FALSE, NULL);
                CloseHandle(CreateThread(NULL, 0, raster_worker,
                                         (LPVOID)(intptr_t)k, 0, NULL));
            }
        }
    }
    return s_pool.n;
}

static void xf_rows_parallel(const XfTri *T, int ntris, long px,
                             XfCount *total)
{
    int n = raster_pool_size(), k;

    if (n <= 1 || px < NV_RASTER_MT_MIN_PIXELS) {
        s_raster_last_workers = 1;
        for (k = 0; k < ntris; k++)
            xf_rows(&T[k], T[k].miny, 1, total);
        return;
    }
    s_pool.tris = T;
    s_pool.ntris = ntris;
    s_pool.pending = n - 1;
    for (k = 0; k < n - 1; k++)
        SetEvent(s_pool.start[k]);
    {
        XfCount mine = {0, 0, 0, 0, 0};
        xf_rows_owned(T, ntris, n - 1, n, &mine);
        WaitForSingleObject(s_pool.done, INFINITE);
        xf_count_add(total, &mine);
    }
    {
        int ran = 1;                          /* the caller always draws */
        for (k = 0; k < n - 1; k++) {
            if (s_pool.cnt[k].pixels) ran++;
            xf_count_add(total, &s_pool.cnt[k]);
        }
        s_raster_last_workers = ran;
    }
}
#else
/* The same pool on pthreads. One mutex and two conditions rather than a
 * per-worker event: a generation counter, bumped under the lock, is what a
 * worker waits on, so a batch that starts and finishes before a worker reaches
 * its wait is still seen -- a plain signal there would be lost and the batch
 * would hang on the join. */
static struct {
    int n;                                  /* threads incl. the caller */
    pthread_mutex_t lock;
    pthread_cond_t start, done;
    unsigned long generation;
    int pending;
    const XfTri *tris;
    int ntris;
    XfCount cnt[NV_RASTER_MAX_THREADS];
} s_pool;

static void *raster_worker(void *arg)
{
    int k = (int)(intptr_t)arg;
    unsigned long seen = 0;
    for (;;) {
        pthread_mutex_lock(&s_pool.lock);
        while (s_pool.generation == seen)
            pthread_cond_wait(&s_pool.start, &s_pool.lock);
        seen = s_pool.generation;
        pthread_mutex_unlock(&s_pool.lock);

        {
            /* Counted on the stack and stored once: the workers' slots in
             * s_pool.cnt share cache lines. */
            XfCount mine = {0, 0, 0, 0, 0};
            xf_rows_owned(s_pool.tris, s_pool.ntris, k, s_pool.n, &mine);
            s_pool.cnt[k] = mine;
        }

        pthread_mutex_lock(&s_pool.lock);
        if (--s_pool.pending == 0)
            pthread_cond_signal(&s_pool.done);
        pthread_mutex_unlock(&s_pool.lock);
    }
    return NULL;
}

static int raster_pool_size(void)
{
    static int init;
    if (!init) {
        const char *e = getenv("RECOMP_RASTER_THREADS");
        long cpus = sysconf(_SC_NPROCESSORS_ONLN);
        int n, k;
        init = 1;
        /* Same policy as the Windows branch: leave a few cores for the title
         * and the host unless the variable says otherwise. */
        n = e ? atoi(e) : (int)(cpus > 0 ? cpus : 1) - 4;
        if (n < 1) n = 1;
        if (n > NV_RASTER_MAX_THREADS) n = NV_RASTER_MAX_THREADS;
        s_pool.n = n;
        if (n > 1) {
            pthread_mutex_init(&s_pool.lock, NULL);
            pthread_cond_init(&s_pool.start, NULL);
            pthread_cond_init(&s_pool.done, NULL);
            for (k = 0; k < n - 1; k++) {
                pthread_t t;
                if (pthread_create(&t, NULL, raster_worker,
                                   (void *)(intptr_t)k) != 0) {
                    /* Short pool rather than no drawing: the rows this worker
                     * would have owned must still be drawn by someone, so fall
                     * back to the size that did start. */
                    s_pool.n = k + 1;
                    break;
                }
                pthread_detach(t);
            }
        }
    }
    return s_pool.n;
}

static void xf_rows_parallel(const XfTri *T, int ntris, long px,
                             XfCount *total)
{
    int n = raster_pool_size(), k;

    if (n <= 1 || px < NV_RASTER_MT_MIN_PIXELS) {
        s_raster_last_workers = 1;
        for (k = 0; k < ntris; k++)
            xf_rows(&T[k], T[k].miny, 1, total);
        return;
    }

    pthread_mutex_lock(&s_pool.lock);
    s_pool.tris = T;
    s_pool.ntris = ntris;
    s_pool.pending = n - 1;
    s_pool.generation++;
    pthread_cond_broadcast(&s_pool.start);
    pthread_mutex_unlock(&s_pool.lock);

    {
        XfCount mine = {0, 0, 0, 0, 0};
        xf_rows_owned(T, ntris, n - 1, n, &mine);   /* the caller's share */
        pthread_mutex_lock(&s_pool.lock);
        while (s_pool.pending != 0)
            pthread_cond_wait(&s_pool.done, &s_pool.lock);
        pthread_mutex_unlock(&s_pool.lock);
        xf_count_add(total, &mine);
    }

    {
        int ran = 1;                          /* the caller always draws */
        for (k = 0; k < n - 1; k++) {
            if (s_pool.cnt[k].pixels) ran++;
            xf_count_add(total, &s_pool.cnt[k]);
        }
        s_raster_last_workers = ran;
    }
}
#endif

int nv2a_raster_pool_size(void) { return raster_pool_size(); }

/* Triangles waiting for the end of their batch.
 *
 * A level is thousands of small triangles, each far below the size worth
 * waking the pool for, so they all drew on the executor thread while the
 * workers slept: Fallout: Brotherhood of Steel's first level ran at 5 fps
 * with the executor at 100% and every worker idle. Queuing a batch's
 * triangles and handing the whole run over at once costs one wake per batch.
 * GPU state cannot change inside a batch, so drawing later reads the same
 * state. The vertices are copied: near-plane clipping passes stack locals.
 * ponytail: a fixed-size queue flushed when full; 2048 covers a typical
 * batch, and a bigger one just splits into several runs. */
#define XF_QUEUE_MAX 2048
typedef struct { XfTri t; Nv2aVshOutput v[3]; } XfQueued;
static XfQueued *s_xfq;
static XfTri s_xfq_tris[XF_QUEUE_MAX];
static int s_xfq_n;
static long s_xfq_px;

static void xf_queue_flush(void)
{
    XfCount cnt = {0, 0, 0, 0, 0};
    int i;

    if (!s_xfq_n)
        return;
    for (i = 0; i < s_xfq_n; i++)
        s_xfq_tris[i] = s_xfq[i].t;
    {
        /* The same test xf_rows_parallel makes. */
        int pooled = s_xfq_px >= NV_RASTER_MT_MIN_PIXELS && raster_pool_size() > 1;
        uint64_t t0 = xbox_HostNowNs();
        xf_rows_parallel(s_xfq_tris, s_xfq_n, s_xfq_px, &cnt);
        t0 = xbox_HostNowNs() - t0;
        if (pooled) {
            s_gpu_time.px_pooled += t0;
            s_gpu_time.pooled_runs++;
        } else {
            s_gpu_time.px_serial += t0;
            s_gpu_time.serial_runs++;
        }
    }
    s_gpu.xf_depth_fail += cnt.depth_fail;
    s_gpu.xf_pixels += cnt.pixels;
    s_gpu.zpass_count += cnt.zpass;
    s_gpu.pixels += cnt.written;
    note_pixel_max(&s_gpu.pixel_max, cnt.max);
    s_xfq_n = 0;
    s_xfq_px = 0;
}

static void xf_queue_push(const XfTri *T)
{
    XfQueued *q;

    if (!s_xfq && !(s_xfq = (XfQueued *)malloc(XF_QUEUE_MAX * sizeof *s_xfq))) {
        XfCount cnt = {0, 0, 0, 0, 0};
        xf_rows_parallel(T, 1, 0, &cnt);
        s_gpu.pixels += cnt.written;
        note_pixel_max(&s_gpu.pixel_max, cnt.max);
        return;
    }
    if (s_xfq_n == XF_QUEUE_MAX)
        xf_queue_flush();
    q = &s_xfq[s_xfq_n++];
    q->t = *T;
    q->v[0] = *T->va; q->v[1] = *T->vb; q->v[2] = *T->vc;
    q->t.va = &q->v[0]; q->t.vb = &q->v[1]; q->t.vc = &q->v[2];
    q->t.a = q->v[0].pos; q->t.b = q->v[1].pos; q->t.c = q->v[2].pos;
    s_xfq_px += (long)(T->maxx - T->minx) * (T->maxy - T->miny);
}

/* While a line is drawn: it, and the box around it in surface pixels. */
static const Nv2aLine *s_xf_line;
static float s_xf_line_box[4];           /* left, top, right, bottom */

static void xf_push_line(XfTri *T);

static void raster_xf_triangle(const Nv2aVshOutput *va, const Nv2aVshOutput *vb,
                               const Nv2aVshOutput *vc)
{
    XfTri T;
    XfCount cnt = {0, 0, 0, 0, 0};
    const Nv2aVshOutput *v[3];
    const float *a, *b, *c;
    float area, su = 1.0f, sv = 1.0f;
    int k;
    static int no_rc = -1;

    if (no_rc < 0)
        no_rc = xbox_EnvOn("RECOMP_NO_COMBINERS");
    memset(&T, 0, sizeof T);
    T.mem = (uint8_t *)xbox_GetMemoryOffset();
    T.bpp = surface_bpp();
    T.textured = s_gpu.texs[0].valid && !s_xf_no_tex;
    T.use_rc = s_gpu.rc_seen && !no_rc;
    T.cuts = T.use_rc && (stage_cuts(0) | stage_cuts(1) | stage_cuts(2) | stage_cuts(3));
    T.zmax = ((s_gpu.format >> 4) & 0xF) == 1 ? 65535.0f : 16777215.0f;
    T.va = va; T.vb = vb; T.vc = vc;

    v[0] = va; v[1] = vb; v[2] = vc;
    a = va->pos; b = vb->pos; c = vc->pos;
    T.a = a; T.b = b; T.c = c;
    T.zlo = fminf(a[2], fminf(b[2], c[2]));
    T.zhi = fmaxf(a[2], fmaxf(b[2], c[2]));
    if (T.bpp != 4 && T.bpp != 2 && !(backend_draws() && depth_only()))
        return;
    if (backend_clips_homogeneous()) {
        /* The back end clips behind the eye itself: keep the signed w, drop
         * only a vertex it cannot invert. */
        if (fabsf(a[3]) <= 1e-6f || fabsf(b[3]) <= 1e-6f || fabsf(c[3]) <= 1e-6f) {
            s_gpu.tris_behind++;
            return;
        }
    } else if (a[3] <= 0.0f || b[3] <= 0.0f || c[3] <= 0.0f) {
        s_gpu.tris_behind++;
        return;
    }
    area = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
    if (area == 0.0f || area != area) {
        s_gpu.xf_degenerate++;
        return;
    }
    if (backend_draws()) {                     /* a back end rasterises */
        Nv2aVertex *o = backend_slot();
        if (o) {
            backend_from_xf(va, &o[0]);
            backend_from_xf(vb, &o[1]);
            backend_from_xf(vc, &o[2]);
            if (s_bex) {
                if (!s_bcount)
                    backend_pipeline_sync();
                backend_ex_from_xf(va, &s_bex[s_bcount]);
                backend_ex_from_xf(vb, &s_bex[s_bcount + 1]);
                backend_ex_from_xf(vc, &s_bex[s_bcount + 2]);
            }
            s_bcount += 3;
        }
        return;
    }
    for (k = 0; k < 3; k++) {
        if (!s_gpu.xf_seeded)
            s_gpu.xf_min[k] = s_gpu.xf_max[k] = a[k];
        if (a[k] < s_gpu.xf_min[k]) s_gpu.xf_min[k] = a[k];
        if (a[k] > s_gpu.xf_max[k]) s_gpu.xf_max[k] = a[k];
    }
    s_gpu.xf_seeded = 1;
    if (!surface_begin_batch(T.mem))
        return;
    if ((T.sb = stencil_begin(&T.st)) != NULL)
        xf_own_edges(a, b, c, area, T.own);
    if (s_gpu.depth_test || s_gpu.depth_mask) {
        uint8_t *sb;
        T.zb = zbuf_current(&sb);
    }
    if (tex_size_from_format(s_gpu.texs[0].color)) {
        su = (float)s_gpu.texs[0].width;
        sv = (float)s_gpu.texs[0].height;
    }
    for (k = 0; k < 3; k++) {
        T.iw[k] = 1.0f / v[k]->pos[3];
        T.uv[k][0] = v[k]->tex[0][0] * su * T.iw[k];
        T.uv[k][1] = v[k]->tex[0][1] * sv * T.iw[k];
    }
    if (T.use_rc) {
        int st, j;
        for (k = 0; k < 3; k++) {
            for (st = 0; st < 4; st++)
                for (j = 0; j < 4; j++)
                    T.stc[k][st][j] = v[k]->tex[st][j] * T.iw[k];
            T.vfog[k] = fog_factor(v[k]->fog[0]);
        }
        /* FOG_COLOR is R in bits 0-7, the reverse of a D3DCOLOR. */
        nv2a_rc_unpack(s_gpu.fog_color, T.fogc);
        { float r = T.fogc[2]; T.fogc[2] = T.fogc[0]; T.fogc[0] = r; }
    }

    T.minx = (int)floorf(fminf(a[0], fminf(b[0], c[0])));
    T.maxx = (int)ceilf (fmaxf(a[0], fmaxf(b[0], c[0])));
    T.miny = (int)floorf(fminf(a[1], fminf(b[1], c[1])));
    T.maxy = (int)ceilf (fmaxf(a[1], fmaxf(b[1], c[1])));
    if (s_xf_line) {
        T.line = *s_xf_line;
        T.is_line = 1;
        T.minx = (int)floorf(s_xf_line_box[0]);
        T.miny = (int)floorf(s_xf_line_box[1]);
        T.maxx = (int)ceilf(s_xf_line_box[2]);
        T.maxy = (int)ceilf(s_xf_line_box[3]);
    }
    if (T.minx < (int)s_gpu.clip_x) T.minx = (int)s_gpu.clip_x;
    if (T.miny < (int)s_gpu.clip_y) T.miny = (int)s_gpu.clip_y;
    if (T.maxx > (int)(s_gpu.clip_x + s_gpu.clip_w)) T.maxx = (int)(s_gpu.clip_x + s_gpu.clip_w);
    if (T.maxy > (int)(s_gpu.clip_y + s_gpu.clip_h)) T.maxy = (int)(s_gpu.clip_y + s_gpu.clip_h);
    if (T.maxx > NV_ZBUF_W) T.maxx = NV_ZBUF_W;
    if (T.maxy > NV_ZBUF_H) T.maxy = NV_ZBUF_H;
    if (s_xf_point) {
        if (T.maxx > s_xf_point[0]) T.maxx = s_xf_point[0];
        if (T.maxy > s_xf_point[1]) T.maxy = s_xf_point[1];
    }
    if (T.minx >= T.maxx || T.miny >= T.maxy) {
        s_gpu.tris_skipped_offscreen++;
        s_gpu.xf_offscreen++;
        return;
    }
    s_gpu.xf_drawn++;
    T.inv_area = 1.0f / area;
    T.zstage = T.use_rc ? depth_replacing_stage() : 0;
    T.wbuf = w_buffer_on();
    if (T.wbuf) {
        T.zlo = fminf(a[3], fminf(b[3], c[3]));
        T.zhi = fmaxf(a[3], fmaxf(b[3], c[3]));
    }
    T.wmin = reg_f(0x0394);                  /* SET_CLIP_MIN, _MAX */
    T.wmax = reg_f(0x0398);
    if (T.wmax > T.wmin)                     /* SET_ZMIN_MAX_CONTROL: clamp or cut */
        T.wclip = s_reg[0x1D78 / 4] & 0x10 ? 2 : 1;
    /* The edge functions are linear, so a barycentric moves by a constant per
     * pixel step. l0 = w1/area, l1 = w2/area, l2 = w0/area as in xf_rows. */
    T.dl[0][0] = -(c[1] - b[1]) * T.inv_area;  T.dl[0][1] = (c[0] - b[0]) * T.inv_area;
    T.dl[1][0] = -(a[1] - c[1]) * T.inv_area;  T.dl[1][1] = (a[0] - c[0]) * T.inv_area;
    T.dl[2][0] = -(b[1] - a[1]) * T.inv_area;  T.dl[2][1] = (b[0] - a[0]) * T.inv_area;
    /* Polygon offset for filled triangles (shadow maps use it so a surface
     * does not shadow itself): SCALE_FACTOR times the steeper of the depth
     * slopes per pixel, plus BIAS depth steps. Depth here is in the buffer's
     * own units, so one step is 1 for Z16 and Z24 alike. */
    if (s_reg[(s_xf_point ? 0x0330 : 0x0338) / 4] & 1) {     /* SET_POLY_OFFSET_POINT_ENABLE, _FILL_ */
        double dzdx = T.dl[0][0] * (double)a[2] + T.dl[1][0] * (double)b[2]
                    + T.dl[2][0] * (double)c[2];
        double dzdy = T.dl[0][1] * (double)a[2] + T.dl[1][1] * (double)b[2]
                    + T.dl[2][1] * (double)c[2];
        double m = fmax(fabs(dzdx), fabs(dzdy));
        if (w_buffer_on()) {
            const float px[3] = { a[0], b[0], c[0] }, py[3] = { a[1], b[1], c[1] };
            m = nv2a_wbuffer_slope(px, py, T.iw, T.minx, T.miny, T.maxx, T.maxy);
        }
        T.zoff = (float)(reg_f(0x0384) * m + reg_f(0x0388));  /* SCALE_FACTOR, BIAS */
    }

    if (T.is_line)
        xf_push_line(&T);
    else
        xf_queue_push(&T);
    (void)cnt;
    s_gpu.tris_drawn++;
    note_drawn();
}


/* Near-plane clipping.
 *
 * A triangle with a vertex behind the eye (w <= 0) used to be dropped whole.
 * That is invisible for distant geometry and ruinous close up: in a chase
 * view the road under the camera is exactly the set of triangles that reach
 * behind it, so the bottom of the frame showed a hole -- a quarter of every
 * race frame's triangles went this way.
 *
 * Clipping has to happen in clip space, but the D3D epilogue has already
 * divided x, y and z by w and applied the viewport, leaving w alone. Each
 * vertex is taken to (x*w, y*w, z*w, w): screen = clip / w * scale + offset
 * makes that an affine image of clip space, so clipping and interpolating
 * there is exact without knowing the scale. That matters: the viewport is
 * the title's own business -- c[58]/c[59] for most, but SSX 3's programs
 * keep it elsewhere and c[58] reads 0, which turned every clipped triangle
 * into a point. Everything else the vertex carries -- colours, fog, texture
 * coordinates -- is linear in clip space and is interpolated directly.
 *
 * The polygon is clipped against w = NV_CLIP_W and then the near plane
 * z = 0 (Sutherland-Hodgman), divided back by w, and fanned. The near plane
 * is screen z = the viewport's z offset (s_xf_o[2], 0 for D3D). Clipping at
 * w alone let geometry between the eye and the near plane through at huge
 * screen coordinates: torn streaks at the frame's edges. RECOMP_CLIP_NEAR_Z=0
 * clips at w only.
 * ponytail: near planes only; x/y/far fall to the rasteriser's bounds
 * check, which is correct, just slower for huge off-screen triangles. */
#define NV_CLIP_W 1e-3f

/* The z offset of the current batch's screen-space transform (the near
 * plane, see above), scaled like the vertices. Set by xf_set_viewport(). */
static float s_xf_o[3];

/* a * s + b * t, each weight computed on its own: with a vertex at 1e26 and
 * t a hair under 1, a + (b - a) * t rounds t to 1 and cancels to 0, which put
 * a clipped corner at the screen's origin. */
static void xf_lerp(const Nv2aVshOutput *a, const Nv2aVshOutput *b, float s,
                    float t, Nv2aVshOutput *out)
{
    const float *pa = (const float *)a, *pb = (const float *)b;
    float *po = (float *)out;
    size_t i, n = sizeof(Nv2aVshOutput) / sizeof(float);
    for (i = 0; i < n; i++)
        po[i] = pa[i] * s + pb[i] * t;
}

/* Signed distance of a vertex in (x*w, y*w, z*w, w) to clip plane `pl`:
 * 0 is w = NV_CLIP_W, 1 the near plane, which a w-buffer does not have. */
static float xf_clip_dist(const Nv2aVshOutput *v, int pl)
{
    if (pl == 1 && w_buffer_on())
        return 1.0f;
    return pl == 0 ? v->pos[3] - NV_CLIP_W : v->pos[2] - s_xf_o[2] * v->pos[3];
}

/* Sutherland-Hodgman: clip polygon in[0..n) against plane pl into out. */
static int xf_clip_poly(const Nv2aVshOutput *in, int n, int pl,
                        Nv2aVshOutput *out)
{
    int i, m = 0;
    for (i = 0; i < n; i++) {
        const Nv2aVshOutput *p = &in[i], *q = &in[(i + 1) % n];
        float dp = xf_clip_dist(p, pl), dq = xf_clip_dist(q, pl);
        if (dp >= 0.0f)
            out[m++] = *p;
        if ((dp >= 0.0f) != (dq >= 0.0f)) {
            Nv2aVshOutput *v = &out[m++];
            xf_lerp(p, q, dq / (dq - dp), dp / (dp - dq), v);
            /* Exactly on the plane: at w in the 1e4s the lerp's rounding is
             * bigger than NV_CLIP_W, and a w <= 0 divides to inf/NaN. */
            if (pl == 0)
                v->pos[3] = NV_CLIP_W;
            else
                v->pos[2] = s_xf_o[2] * v->pos[3];
        }
    }
    return m;
}

/* How many of the planes above to clip against. */
static int xf_clip_planes(void)
{
    static int near_z = -1;

    if (near_z < 0) {
        const char *e = getenv("RECOMP_CLIP_NEAR_Z");
        near_z = !(e && e[0] == '0');
    }
    return near_z ? 2 : 1;
}

/* Points.
 *
 * A point is a square of SET_POINT_SIZE eighths of a pixel around its position,
 * one colour all over. With SET_POINT_PARAMS_ENABLE the size is a vertex
 * program's oPts, or the fixed function's
 *   range * (1 / sqrt(A + B * d + C * d^2) + bias) + least
 * between least and least + range, with d the distance from the eye. With
 * SET_POINT_SMOOTH_ENABLE, a point sprite, the fourth texture stage's
 * coordinate runs from 0 to 1 across and down the square, also where the
 * texture is one addressed in texels; the other stages keep the vertex's.
 *
 * All of it, down to which pixels a size covers, is what a console draws: the
 * pictures published with nxdk_pgraph_tests ("Point size", "Point params" and
 * "Point sprite"). tests/nv2a_points has the sizes read off them.
 *
 * ponytail: triangles drawn as points (SET_FRONT_POLYGON_MODE) are still
 * filled, and lines are not drawn. */
#define POINT_SIZE_MAX (0x1FF / 8.0f)

static int batch_uses_program(void);

static float point_size(uint32_t index, const Nv2aVshOutput *v)
{
    float size;

    if (!(s_reg[0x0318 / 4] & 1))                /* SET_POINT_PARAMS_ENABLE */
        return (float)s_reg[0x043C / 4] / 8.0f;  /* SET_POINT_SIZE */
    if (batch_uses_program()) {
        size = v->pts;
    } else {
        const float *mv = (const float *)&s_reg[0x0480 / 4];   /* the model view matrix */
        float range = reg_f(0x0A3C), least = reg_f(0x0A4C), p[4], q, d2 = 0.0f;
        int i;

        if (!vertex_input(0, index, p))
            return 0.0f;
        for (i = 0; i < 3; i++) {
            float e = mv[4 * i] * p[0] + mv[4 * i + 1] * p[1] + mv[4 * i + 2] * p[2]
                    + mv[4 * i + 3];
            d2 += e * e;
        }
        /* SCALE_FACTOR_A, B, C; nothing to divide by is endlessly large */
        q = reg_f(0x0A30) + reg_f(0x0A34) * sqrtf(d2) + reg_f(0x0A38) * d2;
        size = q > 0.0f ? range * (1.0f / sqrtf(q) + reg_f(0x0A48)) : range * 1e6f;
        /* The console's product is a hair low and has seven significant bits:
         * 16 comes out as 15.875, 64 as 63.5. */
        if (size > 0.0f) {
            uint32_t bits;
            memcpy(&bits, &size, 4);
            bits = (bits - 1) & ~0x1FFFFu;
            memcpy(&size, &bits, 4);
        }
        size = fminf(fmaxf(size + least, least), least + range);
    }
    size = floorf(size * 8.0f) / 8.0f;
    return size < POINT_SIZE_MAX ? size : POINT_SIZE_MAX;
}

/* The pixels from *lo to *hi (not included) that a point of `size` around `at`
 * covers on one axis, and where its low edge is. */
static void point_span(float at, float size, int *lo, int *hi, float *edge)
{
    int e;

    at = floorf(at * 16.0f) / 16.0f;             /* positions have four bits after the point */
    *edge = at - size * 0.5f;
    /* Pixels with their middle in the square. A middle on the far edge counts
     * too, except for a size of 1, 2, 4, 8, 16 or 32. */
    *lo = (int)ceilf(*edge - 0.5f);
    *hi = (int)floorf(at + size * 0.5f - 0.5f) + 1;
    if (frexpf(size, &e) == 0.5f)
        *hi = (int)ceilf(at + size * 0.5f - 0.5f);
}

static void raster_xf_point(uint32_t index, const Nv2aVshOutput *v)
{
    Nv2aVshOutput c[4];
    float size = point_size(index, v), sx, sy, edge[2];
    int box[4], i;

    if (!(v->pos[3] >= NV_CLIP_W)
        || (xf_clip_planes() > 1 && !(v->pos[2] >= s_xf_o[2]))
        || !(fabsf(v->pos[0]) < 1e6f) || !(fabsf(v->pos[1]) < 1e6f)) {
        s_gpu.tris_behind++;
        return;
    }
    /* A pixel is this many of an anti-aliased surface's samples. */
    sx = size * aa_scale_x();
    sy = size * aa_scale_y();
    point_span(v->pos[0], sx, &box[0], &box[2], &edge[0]);
    point_span(v->pos[1], sy, &box[1], &box[3], &edge[1]);
    if (size == 0.0f && !(s_reg[0x0318 / 4] & 1)) {
        /* SET_POINT_SIZE 0 draws the one pixel the point is in. */
        box[2] = (box[0] = (int)floorf(v->pos[0])) + 1;
        box[3] = (box[1] = (int)floorf(v->pos[1])) + 1;
    }
    if (box[0] >= box[2] || box[1] >= box[3])
        return;
    /* A back end is given the two halves of the square and draws no pixel on
     * the line between them twice. The rasteriser here would, so it is given one
     * triangle twice the square's width and height, cut to the square. */
    for (i = 0; i < 4; i++) {
        int far_x = i == 1 || i == 2, far_y = i >= 2, twice = backend_draws() ? 1 : 2;

        c[i] = *v;
        c[i].pos[0] = (float)(box[0] + far_x * twice * (box[2] - box[0]));
        c[i].pos[1] = (float)(box[1] + far_y * twice * (box[3] - box[1]));
        if (s_reg[0x031C / 4] & 1) {             /* SET_POINT_SMOOTH_ENABLE */
            c[i].tex[3][0] = sx > 0.0f ? (c[i].pos[0] - edge[0]) / sx : 0.0f;
            c[i].tex[3][1] = sy > 0.0f ? (c[i].pos[1] - edge[1]) / sy : 0.0f;
            c[i].tex[3][2] = 0.0f;
            c[i].tex[3][3] = 1.0f;
        }
    }
    s_xf_point = &box[2];
    if (backend_draws()) {
        raster_xf_triangle(&c[0], &c[1], &c[2]);
        raster_xf_triangle(&c[0], &c[2], &c[3]);
    } else {
        raster_xf_triangle(&c[0], &c[1], &c[3]);
    }
    s_xf_point = NULL;
}

static void raster_xf_clipped(const Nv2aVshOutput *a, const Nv2aVshOutput *b,
                              const Nv2aVshOutput *c)
{
    const Nv2aVshOutput *in[3];
    Nv2aVshOutput p0[8], p1[8];
    int n = 3, i, j, pl, planes = xf_clip_planes(), inside = 1;

    in[0] = a; in[1] = b; in[2] = c;
    for (i = 0; i < 3; i++) {
        p0[i] = *in[i];
        for (j = 0; j < 3; j++)
            p0[i].pos[j] = in[i]->pos[j] * in[i]->pos[3];
        for (pl = 0; pl < planes; pl++) {
            float d = xf_clip_dist(&p0[i], pl);
            if (d != d || d - d != 0.0f)
                return;                       /* not finite: no position at all */
            if (d < 0.0f)
                inside = 0;
        }
    }
    if (inside || backend_clips_homogeneous()) {   /* a back end clips for itself */
        raster_xf_triangle(a, b, c);
        return;
    }
    n = xf_clip_poly(p0, n, 0, p1);
    if (planes > 1 && n)
        n = xf_clip_poly(p1, n, 1, p0);
    else
        memcpy(p0, p1, sizeof p1);
    if (n < 3) {
        s_gpu.tris_behind++;                  /* wholly clipped away */
        return;
    }
    /* Back to screen space: divide by the (now positive) w. */
    for (i = 0; i < n; i++)
        for (j = 0; j < 3; j++)
            p0[i].pos[j] /= p0[i].pos[3];
    for (i = 1; i + 1 < n; i++)
        raster_xf_triangle(&p0[0], &p0[i], &p0[i + 1]);
}

/* About 10 MB, so allocated by the first batch that transforms rather than
 * carried in every build that never turns the executor on. */
static Nv2aVshOutput *s_xf;

/* RECOMP_VSH_BATCH=1 runs a batch's vertex program for NV2A_VSH_GROUP vertices
 * at a time (nv2a_vsh_group_run) instead of one, and once for an index that
 * occurs again. The vertices come out the same. */
static int s_vsh_batch = -1;

#define EACH_VERTEX for (i = 0; i < NV2A_VSH_GROUP; i++)

/* Attribute a of a group's vertices as fetch_attr reads it, a row for each
 * channel. The elements' words are collected first, inside bounds checked once
 * for all of them, so that converting them is a plain loop. */
static void fetch_attr_group(const VertexAttr *a, const uint32_t *idx,
                             float (*out)[NV2A_VSH_GROUP])
{
    const uint32_t words = (attr_elem_bytes(a) + 3) / 4;
    const uint32_t n = a->type == 0 ? 4 : a->type == 6 ? 3 : a->size < 4 ? a->size : 4;
    uint32_t w[4][NV2A_VSH_GROUP], lo = idx[0], hi = idx[0], i, k;
    const uint8_t *p;
    uint64_t at, bytes;

    EACH_VERTEX {
        lo = idx[i] < lo ? idx[i] : lo;
        hi = idx[i] > hi ? idx[i] : hi;
    }
    at = (uint64_t)a->offset + (uint64_t)lo * a->stride;
    bytes = (uint64_t)(hi - lo) * a->stride + words * 4;
    if (s_gpu.inline_active || !a->offset || !a->stride || a->type == 3 || a->type > 6
        || bytes > XBOX_CONTIG_SIZE || !guest_span_ok(at, (uint32_t)bytes)) {
        EACH_VERTEX {                         /* no array in memory, or not all of it */
            float v[4];
            fetch_attr(a, idx[i], v);
            for (k = 0; k < 4; k++)
                out[k][i] = v[k];
        }
        return;
    }
    p = (const uint8_t *)xbox_GetMemoryOffset() + at;
    for (k = 0; k < words; k++)
        EACH_VERTEX
            memcpy(&w[k][i], p + (size_t)(idx[i] - lo) * a->stride + k * 4, 4);
    for (k = 0; k < 4; k++) {
        float *o = out[k];
        const uint32_t *v = w[a->type == 2 ? k : k / 2];

        if (k >= n) {
            EACH_VERTEX o[i] = k == 3 ? 1.0f : 0.0f;
        } else if (a->type == 2) {
            memcpy(o, v, sizeof *out);
        } else if (a->type == 0 || a->type == 4) {
            const uint32_t shift = a->type == 0 && k < 3 ? 16 - k * 8 : k * 8;
            EACH_VERTEX o[i] = (float)(int)(w[0][i] >> shift & 255) / 255.0f;
        } else if (a->type == 6) {
            const uint32_t shift = k == 0 ? 21 : k == 1 ? 10 : 0;
            const uint32_t keep = k == 2 ? 22 : 21;
            const float most = k == 2 ? 511.0f : 1023.0f;
            EACH_VERTEX o[i] = (float)((int32_t)(w[0][i] << shift) >> keep) / most;
        } else {
            const uint32_t shift = k & 1 ? 0 : 16;
            const float most = a->type == 1 ? 32767.0f : 1.0f;
            EACH_VERTEX o[i] = (float)((int32_t)(v[i] << shift) >> 16) / most;
        }
    }
}

/* Vertices at[0] to at[n - 1] of the batch, into s_xf. */
static void vsh_batch_group(const uint32_t *at, uint32_t n, uint32_t inputs)
{
    Nv2aVshOutput *out[NV2A_VSH_GROUP];
    uint32_t idx[NV2A_VSH_GROUP], a, i, k;

    EACH_VERTEX {                             /* the last one again to the end */
        out[i] = &s_xf[at[i < n ? i : n - 1]];
        idx[i] = s_gpu.idx[at[i < n ? i : n - 1]];
    }
    for (a = 0; a < NV2A_VSH_INPUTS; a++) {
        float (*in)[NV2A_VSH_GROUP] = nv2a_vsh_group_input(a);

        if (!(inputs >> a & 1))
            continue;
        if (s_gpu.attr[a].size)
            fetch_attr_group(&s_gpu.attr[a], idx, in);
        else                                  /* as in transform_vertex */
            for (k = 0; k < 4; k++)
                EACH_VERTEX in[k][i] = s_gpu.imm_attr[a][k];
    }
    nv2a_vsh_group_run(n, out);
}
#undef EACH_VERTEX

/* Is `out`, a vertex in s_xf, done? The first one of a batch runs them all. */
static int vsh_batch(const Nv2aVshOutput *out)
{
    static uint32_t first[1024], from[NV_MAX_INDICES];
    static int ran;
    const uint32_t *idx = s_gpu.idx;
    uint32_t at[NV2A_VSH_GROUP], i, m = 0, inputs;

    if (out != s_xf)
        return ran;
    if (s_vsh_batch < 0) {
        const char *e = getenv("RECOMP_VSH_BATCH");
        s_vsh_batch = e && e[0] && e[0] != '0';
    }
    ran = s_vsh_batch && nv2a_vsh_group_begin(s_gpu.idx_count, &inputs);
    if (!ran)
        return 0;
    for (i = 0; i < s_gpu.idx_count; i++) {
        /* Where such an index was last, in this batch or an older one: only a
         * hint. from[i] is the vertex before i with the same index, or i. */
        uint32_t *hint = &first[idx[i] % 1024];

        from[i] = (*hint < i && idx[*hint] == idx[i]) ? *hint : i;
        if (from[i] != i)
            continue;
        at[m++] = *hint = i;
        if (m == NV2A_VSH_GROUP) {
            vsh_batch_group(at, m, inputs);
            m = 0;
        }
    }
    if (m)
        vsh_batch_group(at, m, inputs);
    for (i = 0; i < s_gpu.idx_count; i++)
        if (from[i] != i)
            s_xf[i] = s_xf[from[i]];
    return 1;
}

/* Does this batch run the title's vertex program? RECOMP_NO_VSH turns the
 * interpreter off (the batch then falls to the screen-space heuristics). */
static int batch_uses_program(void)
{
    static int no_vsh = -1;

    if (no_vsh < 0)
        no_vsh = xbox_EnvOn("RECOMP_NO_VSH");
    return (s_gpu.xf_mode & 3) == 2 && !no_vsh;
}

/* A vertex used more than once in a batch is transformed once.
 *
 * Indexed meshes name most vertices several times (a grid vertex sits in six
 * triangles; a strip of an indexed mesh repeats each one two or three times),
 * and the transform of one index is the same every time within a batch: the
 * batch is transformed at END, after its last index arrived, so every vertex
 * sees the same program, constants, matrices and current values; its inputs
 * come from the same vertex memory; and the interpreter starts each vertex
 * from the same registers. So the first output of an index is copied for the
 * later ones -- the same bytes, without running the program again.
 *
 * The one exception is a program that writes c[] (_PROGRAM_CXT_WRITE_EN):
 * there each vertex sees what the ones before it wrote, so every index is run
 * every time, as before.
 *
 * Direct-mapped by the low bits of the index; an entry belongs to one batch
 * (stamp) and points at that batch's output in s_xf, which lives until the
 * next batch. */
#define XF_REUSE_SLOTS 1024u
static struct {
    uint32_t index, stamp;
    const Nv2aVshOutput *out;
} s_xf_reuse[XF_REUSE_SLOTS];
static uint32_t s_xf_stamp;

/* A new batch: forget the last one's outputs. */
static void xf_reuse_begin(void)
{
    if (++s_xf_stamp == 0) {                   /* wrapped: no stale stamp may match */
        memset(s_xf_reuse, 0, sizeof s_xf_reuse);
        s_xf_stamp = 1;
    }
}

/* Vertices handed to transform_vertex since start-up, and how many of them
 * were copies of an earlier one in their batch: the [GPU] report, and tests. */
static uint64_t s_xf_asked, s_xf_reused;

void nv2a_vertex_reuse_counts(uint64_t *asked, uint64_t *reused)
{
    *asked = s_xf_asked;
    *reused = s_xf_reused;
}

static int transform_vertex_run(uint32_t index, Nv2aVshOutput *out);

static int transform_vertex(uint32_t index, Nv2aVshOutput *out)
{
    uint32_t slot = index & (XF_REUSE_SLOTS - 1u);
    int reuse = !(batch_uses_program() && nv2a_vsh_cxt_write());

    s_xf_asked++;
    if (reuse && s_xf_reuse[slot].stamp == s_xf_stamp
        && s_xf_reuse[slot].index == index) {
        *out = *s_xf_reuse[slot].out;
        s_xf_reused++;
        return 1;
    }
    if (!transform_vertex_run(index, out))
        return 0;
    if (reuse) {
        s_xf_reuse[slot].index = index;
        s_xf_reuse[slot].stamp = s_xf_stamp;
        s_xf_reuse[slot].out = out;
    }
    return 1;
}

static int transform_vertex_run(uint32_t index, Nv2aVshOutput *out)
{
    float in[NV2A_VSH_INPUTS][4];
    uint32_t a;

    if (batch_uses_program() && vsh_batch(out))
        goto placed;
    if (!batch_uses_program())
        return ffp_skin_mode() ? ffp_skinned_vertex(index, out) : ffp_vertex(index, out);
    for (a = 0; a < NV2A_VSH_INPUTS; a++)
        vertex_input(a, index, in[a]);
    if (!nv2a_vsh_run((const float (*)[4])in, out))
        return 0;
placed:
    /* oPos.w == 0 comes from a program that never divided by w: x, y and z
     * are already surface units. The hardware draws such a vertex (xemu
     * clamps w away from zero, in front of the eye), but raster_xf_clipped
     * would count it behind the eye. w = 1 draws it at the same place and
     * keeps 1/w finite. -0 stays behind the eye and is clipped, as on xemu.
     * +inf is the reciprocal of a pre-transformed vertex's 0 RHW (2D quads,
     * movies) and is drawn at w = 1 too; xemu clamps it to 2^64, the same
     * result when a triangle's corners share one w. */
    if ((out->pos[3] == 0.0f || isinf(out->pos[3])) && !signbit(out->pos[3]))
        out->pos[3] = 1.0f;
    /* The program's viewport is in logical pixels; the surface may be larger
     * (anti-aliasing). */
    out->pos[0] *= s_gpu.aa_sx;
    out->pos[1] *= s_gpu.aa_sy;
    return 1;
}

/* One of a batch's triangles, by its vertices' places in s_xf. `odd` says its
 * order is a strip's odd one, wound the other way from the strip itself.
 *
 * With SET_TWO_SIDE_LIGHT_EN a triangle that faces away takes its vertices' back
 * colours, the lighting unit's or a program's oB0 and oB1. Facing is decided as
 * the hardware does, from the projected positions: y points down, so a positive
 * area is clockwise. A vertex behind the eye mirrors its projection, which the
 * product of the w's puts right, so this can come before the clipping. */
static void raster_xf_emit(uint32_t i0, uint32_t i1, uint32_t i2, int odd)
{
    const Nv2aVshOutput *v[3] = { &s_xf[i0], &s_xf[i1], &s_xf[i2] };

    if (s_reg[0x17C4 / 4] && ffp_lighting()) {
        const float *a = v[0]->pos, *b = v[1]->pos, *c = v[2]->pos;
        float area = (b[0] - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (b[1] - a[1]);
        int flip = odd;

        flip ^= (a[3] < 0.0f) ^ (b[3] < 0.0f) ^ (c[3] < 0.0f);
        flip ^= s_reg[0x03A0 / 4] == 0x901u;               /* SET_FRONT_FACE: CCW */
        if (flip ? area > 0.0f : area < 0.0f) {
            Nv2aVshOutput back[3];
            int k;

            for (k = 0; k < 3; k++) {
                back[k] = *v[k];
                memcpy(back[k].d0, v[k]->b0, sizeof back[k].d0);
                memcpy(back[k].d1, v[k]->b1, sizeof back[k].d1);
            }
            raster_xf_clipped(&back[0], &back[1], &back[2]);
            return;
        }
    }
    raster_xf_clipped(v[0], v[1], v[2]);
}

static void xf_set_viewport(void)
{
    const float *of = nv2a_vsh_constant(59);

    s_xf_o[0] = of[0] * s_gpu.aa_sx;
    s_xf_o[1] = of[1] * s_gpu.aa_sy;
    s_xf_o[2] = of[2];
}

/* ---- Flat shading (RECOMP_FLAT_SHADING=1) --------------------------------
 *
 * SET_SHADE_MODE on "flat": a primitive has one vertex's colours, diffuse and
 * specular, all over. SET_FLAT_SHADE_OP says which: 0 the last, 1 the first, and
 * in a fan the first is the one after the hub. Quads and polygons do not care:
 * theirs are the last and the first. So it is in pictures of a console
 * (nxdk_pgraph_tests, "Shade model"). Off, everything is shaded smoothly.
 * ponytail: lines and outlines stay smooth. */
static int batch_is_flat(void)
{
    static int on = -1;

    if (on < 0) {
        const char *e = getenv("RECOMP_FLAT_SHADING");
        on = e && *e && *e != '0';
    }
    return on && s_reg[0x037C / 4] == 0x1D00 && s_gpu.prim != NV_PRIM_POINTS;
}

static void raster_xf_flat(const Nv2aVshOutput *a, const Nv2aVshOutput *b,
                           const Nv2aVshOutput *c, const Nv2aVshOutput *from)
{
    Nv2aVshOutput v[3];
    int i;

    v[0] = *a; v[1] = *b; v[2] = *c;
    for (i = 0; i < 3; i++) {
        memcpy(v[i].d0, from->d0, sizeof v[i].d0);
        memcpy(v[i].d1, from->d1, sizeof v[i].d1);
    }
    raster_xf_clipped(&v[0], &v[1], &v[2]);
}

static void raster_flat_batch(const Nv2aVshOutput *v, uint32_t n)
{
    int first = s_reg[0x09FC / 4] & 1;
    uint32_t i;

    switch (s_gpu.prim) {
    case NV_PRIM_TRIANGLES:
        for (i = 0; i + 2 < n; i += 3)
            raster_xf_flat(&v[i], &v[i + 1], &v[i + 2], &v[first ? i : i + 2]);
        break;
    case NV_PRIM_TRIANGLE_STRIP:
        for (i = 0; i + 2 < n; i++) {
            int swap = (i & 1) && strip_alt_winding();
            raster_xf_flat(&v[i + swap], &v[i + !swap], &v[i + 2], &v[first ? i : i + 2]);
        }
        break;
    case NV_PRIM_TRIANGLE_FAN:
    case NV_PRIM_POLYGON:
        for (i = 1; i + 1 < n; i++)
            raster_xf_flat(&v[0], &v[i], &v[i + 1],
                           &v[s_gpu.prim == NV_PRIM_POLYGON ? 0 : first ? i : i + 1]);
        break;
    case NV_PRIM_QUADS:
        for (i = 0; i + 3 < n; i += 4) {
            raster_xf_flat(&v[i], &v[i + 1], &v[i + 2], &v[i + 3]);
            raster_xf_flat(&v[i], &v[i + 2], &v[i + 3], &v[i + 3]);
        }
        break;
    case NV_PRIM_QUAD_STRIP:
        for (i = 0; i + 3 < n; i += 2) {
            raster_xf_flat(&v[i], &v[i + 1], &v[i + 3], &v[i + 3]);
            raster_xf_flat(&v[i], &v[i + 3], &v[i + 2], &v[i + 3]);
        }
        break;
    default:
        break;
    }
}

static void raster_batch_program(void)
{
    uint32_t i, n = s_gpu.idx_count;
    uint64_t t0;

    if (!s_xf && !(s_xf = (Nv2aVshOutput *)calloc(NV_MAX_INDICES, sizeof *s_xf)))
        return;
    t0 = xbox_HostNowNs();
    for (i = 0; i < n; i++)
        if (!transform_vertex(s_gpu.idx[i], &s_xf[i]))
            return;                                    /* no program loaded */
    s_gpu_time.vertex += xbox_HostNowNs() - t0;
    xf_set_viewport();
    window_clip_begin();
    {
        const VertexAttr *tc = texcoord_attr();
        s_xf_no_tex = !batch_uses_program() && !(tc->offset && tc->stride);
    }
    if (batch_uses_program()) {
        s_gpu.batches_program++;
        s_gpu.verts_program += n;
    } else {
        static int ftrace = -1;

        s_gpu.batches_ffp++;
        /* RECOMP_FFP_TRACE: the matrix and the first vertices of the first few
         * fixed-function batches, raw and transformed -- the one view that
         * tells a wrong matrix layout from wrong vertex data. */
        if (ftrace < 0)
            ftrace = xbox_EnvOn("RECOMP_FFP_TRACE");
        if (ftrace && s_gpu.batches_ffp <= 4) {
            const float *m = s_gpu.composite;
            float in[4];

            fprintf(stderr, "  [FFP] batch %u prim %u n %u mode 0x%X"
                            " clip %ux%u+%u+%u aa %gx%g\n"
                            "  [FFP]   M = %g %g %g %g | %g %g %g %g |"
                            " %g %g %g %g | %g %g %g %g\n",
                    s_gpu.batches_ffp, s_gpu.prim, n, s_gpu.xf_mode,
                    s_gpu.clip_w, s_gpu.clip_h, s_gpu.clip_x, s_gpu.clip_y,
                    s_gpu.aa_sx, s_gpu.aa_sy,
                    m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7],
                    m[8], m[9], m[10], m[11], m[12], m[13], m[14], m[15]);
            for (i = 0; i < n && i < 4; i++) {
                fetch_attr(&s_gpu.attr[0], s_gpu.idx[i], in);
                fprintf(stderr, "  [FFP]   v%u (%g %g %g %g) -> (%g %g %g, w %g)\n",
                        s_gpu.idx[i], in[0], in[1], in[2], in[3],
                        s_xf[i].pos[0], s_xf[i].pos[1], s_xf[i].pos[2],
                        s_xf[i].pos[3]);
            }
        }
    }
    if (s_gpu.blend_enable) {
        uint32_t pair = s_gpu.blend_sfactor << 16 | (s_gpu.blend_dfactor & 0xFFFF);
        int j;
        for (j = 0; j < s_gpu.blend_npairs && s_gpu.blend_pairs[j] != pair; j++)
            ;
        if (j == s_gpu.blend_npairs && j < 16)
            s_gpu.blend_pairs[s_gpu.blend_npairs++] = pair;
    }
    {
        /* RECOMP_VSH_TRACE=<n>: print n program batches -- attribute setup,
         * raw inputs, key constants, and what came out. */
        static int left = -1;
        if (left < 0) {
            const char *t = getenv("RECOMP_VSH_TRACE");
            left = t ? atoi(t) : 0;
        }
        /* Spread out: one every 20000 program batches, so a run that spends
         * its first half in menus still traces the 3D scene. */
        if (left > 0 && n >= 3 && s_gpu.batches_program % 20000 == 0) {
            float in[4];
            left--;
            fprintf(stderr, "[VTRACE] prim %u n %u idx %u %u %u\n", s_gpu.prim,
                    n, s_gpu.idx[0], s_gpu.idx[1], s_gpu.idx[2]);
            for (i = 0; i < NV_VERTEX_ATTRS; i++) {
                const VertexAttr *at = &s_gpu.attr[i];
                if (!at->size)
                    continue;
                fetch_attr(at, s_gpu.idx[0], in);
                fprintf(stderr, "[VTRACE]   v%u off %08X type %u size %u"
                        " stride %u = %g %g %g %g\n", i, at->offset, at->type,
                        at->size, at->stride, in[0], in[1], in[2], in[3]);
            }
            {
                static const uint32_t cs[] = {58, 59, 96, 97, 112, 113, 114, 115};
                for (i = 0; i < 8; i++) {
                    const float *c = nv2a_vsh_constant(cs[i]);
                    fprintf(stderr, "[VTRACE]   c[%u] %g %g %g %g%c", cs[i],
                            c[0], c[1], c[2], c[3], 10);
                }
            }
            for (i = 0; i < 3; i++)
                fprintf(stderr, "[VTRACE]   out%u pos %g %g %g %g\n", i,
                        s_xf[i].pos[0], s_xf[i].pos[1], s_xf[i].pos[2],
                        s_xf[i].pos[3]);
        }
    }
    for (i = 0; i < NV2A_VSH_INPUTS; i++) {
        const VertexAttr *at = &s_gpu.attr[i];
        uint32_t f = at->type | (at->size << 4) | (i << 8), j;
        if (!at->size || !at->stride)
            continue;
        for (j = 0; j < (uint32_t)s_gpu.xf_nfmt && s_gpu.xf_fmt[j] != f; j++)
            ;
        if (j == (uint32_t)s_gpu.xf_nfmt && s_gpu.xf_nfmt < 16)
            s_gpu.xf_fmt[s_gpu.xf_nfmt++] = f;
    }
    if (s_gpu.texs[0].valid)
        note_texture_use();
    if (batch_has_lines() || batch_is_flat()) {
        if (batch_has_lines())
            raster_xf_lines(s_xf, n);
        else
            raster_flat_batch(s_xf, n);
        xf_queue_flush();
        if (backend_draws())
            backend_flush(!s_xf_no_tex);
        return;
    }

    switch (s_gpu.prim) {
    case NV_PRIM_POINTS:
        for (i = 0; i < n && draws_points(); i++)
            raster_xf_point(s_gpu.idx[i], &s_xf[i]);
        break;
    case NV_PRIM_TRIANGLES:
        for (i = 0; i + 2 < n; i += 3)
            raster_xf_emit(i, i + 1, i + 2, 0);
        break;
    case NV_PRIM_TRIANGLE_STRIP:
        for (i = 0; i + 2 < n; i++) {
            if ((i & 1) && strip_alt_winding())
                raster_xf_emit(i + 1, i, i + 2, 0);
            else
                raster_xf_emit(i, i + 1, i + 2, i & 1);
        }
        break;
    case NV_PRIM_TRIANGLE_FAN:
    case NV_PRIM_POLYGON:
        for (i = 1; i + 1 < n; i++)
            raster_xf_emit(0, i, i + 1, 0);
        break;
    case NV_PRIM_QUADS:
        for (i = 0; i + 3 < n; i += 4) {
            raster_xf_emit(i, i + 1, i + 2, 0);
            raster_xf_emit(i, i + 2, i + 3, 0);
        }
        break;
    case NV_PRIM_QUAD_STRIP:
        for (i = 0; i + 3 < n; i += 2) {
            raster_xf_emit(i, i + 1, i + 3, 0);
            raster_xf_emit(i, i + 3, i + 2, 0);
        }
        break;
    default:
        break;
    }
    /* The batch's triangles, all at once (see xf_queue_push). */
    xf_queue_flush();
    if (backend_draws())
        backend_flush(!s_xf_no_tex);
}

/* ---- Lines (RECOMP_LINES=1) --------------------------------------------
 *
 * Which pixels a line covers is in nv2a_line.h. Colours and texture coordinates
 * run along it and are the same across it. Width 0 draws nothing. With
 * SET_FRONT_POLYGON_MODE or _BACK_ on "line" a triangle, quad or polygon is its
 * outline.
 *
 * ponytail: no smooth lines (SET_LINE_SMOOTH_ENABLE), no edge flags. An edge cut
 * at the near plane ends there; the cut itself is not drawn. Polygons drawn
 * as points stay filled. Batches outside the two transform paths (positions
 * already in pixels, no matrix) have no lines. */
static uint32_t s_line_width = 8;            /* SET_LINE_WIDTH */

static int draws_lines(void)
{
    static int on = -1;

    if (on < 0) {
        const char *e = getenv("RECOMP_LINES");
        on = e && e[0] && e[0] != '0';
    }
    return on;
}

/* Queue the line T stands for in pieces along its longer axis: the box around
 * a long slanted line is nearly all empty. */
static void xf_push_line(XfTri *T)
{
    const Nv2aLine *ln = &T->line;
    int steep = fabs(ln->dy / ln->sy) > fabs(ln->dx / ln->sx);
    /* in surface pixels: where the line starts, and its run */
    double at0 = steep ? ln->y / ln->sy : ln->x / ln->sx, run0 = steep ? ln->dy / ln->sy : ln->dx / ln->sx;
    double at1 = steep ? ln->x / ln->sx : ln->y / ln->sy, run1 = steep ? ln->dx / ln->sx : ln->dy / ln->sy;
    double slope = run1 / run0;
    /* `across` changes by this much per pixel of the shorter axis */
    double reach = ln->half / (steep ? fabs(ln->dy) * ln->sx : fabs(ln->dx) * ln->sy) + 1.0;
    int lo = steep ? T->miny : T->minx, hi = steep ? T->maxy : T->maxx, k;

    /* Polygon offset has a switch of its own for lines. */
    T->zoff = 0.0f;
    if (s_reg[0x0334 / 4] & 1)               /* SET_POLY_OFFSET_LINE_ENABLE */
        T->zoff = (float)(reg_f(0x0384)
                          * fabs((T->wbuf ? T->b[3] - T->a[3] : T->b[2] - T->a[2]) / run0)
                          + reg_f(0x0388));
    for (k = lo; k < hi; k += 32) {
        XfTri P = *T;
        int end = k + 32 < hi ? k + 32 : hi;
        double m0 = at1 + (k - at0) * slope, m1 = at1 + (end - at0) * slope;
        double least = fmin(m0, m1) - reach, most = fmax(m0, m1) + reach;
        int *min = steep ? &P.minx : &P.miny, *max = steep ? &P.maxx : &P.maxy;

        if (least > *min) *min = least < *max ? (int)floor(least) : *max;
        if (most  < *max) *max = most  > *min ? (int)ceil(most)   : *min;
        if (steep) { P.miny = k; P.maxy = end; }
        else       { P.minx = k; P.maxx = end; }
        if (P.minx < P.maxx && P.miny < P.maxy)
            xf_queue_push(&P);
    }
}

static void raster_xf_line(const Nv2aVshOutput *a, const Nv2aVshOutput *b)
{
    static int planes = -1;
    Nv2aVshOutput v[4];
    Nv2aLine ln;
    double len, nx, ny;
    int i, j, pl;

    if (planes < 0) {
        const char *e = getenv("RECOMP_CLIP_NEAR_Z");   /* as for triangles */
        planes = e && e[0] == '0' ? 1 : 2;
    }
    if (!s_line_width)
        return;
    v[0] = *a; v[1] = *b;
    for (i = 0; i < 2; i++)
        for (j = 0; j < 3; j++)
            v[i].pos[j] *= v[i].pos[3];
    for (pl = 0; pl < planes; pl++) {
        float d0 = xf_clip_dist(&v[0], pl), d1 = xf_clip_dist(&v[1], pl);

        if (!(d0 - d0 == 0.0f) || !(d1 - d1 == 0.0f))
            return;                                     /* not finite */
        if (d0 < 0.0f && d1 < 0.0f) {
            s_gpu.tris_behind++;
            return;
        }
        if (d0 < 0.0f || d1 < 0.0f) {
            Nv2aVshOutput cut;
            xf_lerp(&v[0], &v[1], d1 / (d1 - d0), d0 / (d0 - d1), &cut);
            if (pl == 0)
                cut.pos[3] = NV_CLIP_W;
            else
                cut.pos[2] = s_xf_o[2] * cut.pos[3];
            v[d0 < 0.0f ? 0 : 1] = cut;
        }
    }
    for (i = 0; i < 2; i++)
        for (j = 0; j < 3; j++)
            v[i].pos[j] /= v[i].pos[3];

    if (!nv2a_line_set(&ln, v[0].pos, v[1].pos, s_line_width, aa_scale_x(), aa_scale_y())) {
        s_gpu.xf_degenerate++;
        return;
    }
    v[0].pos[0] = (float)(ln.x / ln.sx);
    v[0].pos[1] = (float)(ln.y / ln.sy);
    v[1].pos[0] = (float)((ln.x + ln.dx) / ln.sx);
    v[1].pos[1] = (float)((ln.y + ln.dy) / ln.sy);

    /* Half the width as a step sideways, in surface pixels. */
    len = ln.half / ln.len2;
    nx = -ln.dy * len / ln.sx;
    ny = ln.dx * len / ln.sy;
    if (backend_draws()) {
        /* The rectangle as two triangles, whole: nothing is drawn twice on
         * the line between them where the back end has a fill rule. */
        v[2] = v[1]; v[3] = v[0];
        v[0].pos[0] -= (float)nx; v[0].pos[1] -= (float)ny;
        v[1].pos[0] -= (float)nx; v[1].pos[1] -= (float)ny;
        v[2].pos[0] += (float)nx; v[2].pos[1] += (float)ny;
        v[3].pos[0] += (float)nx; v[3].pos[1] += (float)ny;
        raster_xf_triangle(&v[0], &v[1], &v[2]);
        raster_xf_triangle(&v[0], &v[2], &v[3]);
        return;
    }
    /* A triangle with the line as one side and a right angle at its start: what
     * is interpolated over it changes along the line only. Which pixels are
     * drawn comes from `ln`. */
    v[2] = v[0];
    v[2].pos[0] += (float)(-ln.dy / ln.sx);
    v[2].pos[1] += (float)(ln.dx / ln.sy);
    s_xf_line_box[0] = fminf(v[0].pos[0], v[1].pos[0]) - (float)fabs(nx);
    s_xf_line_box[1] = fminf(v[0].pos[1], v[1].pos[1]) - (float)fabs(ny);
    s_xf_line_box[2] = fmaxf(v[0].pos[0], v[1].pos[0]) + (float)fabs(nx);
    s_xf_line_box[3] = fmaxf(v[0].pos[1], v[1].pos[1]) + (float)fabs(ny);
    s_xf_line = &ln;
    raster_xf_triangle(&v[0], &v[1], &v[2]);
    s_xf_line = NULL;
}

#define NV_POLYGON_LINE 0x1B01u

/* One polygon of a batch whose front or back faces are outlines. Nothing later
 * can tell which way it faced, so it is culled here. `flip`: every second
 * triangle of a strip winds the other way. */
static void raster_xf_polygon(const Nv2aVshOutput *const *v, int n, int flip)
{
    float area = 0.0f;
    int i, front;

    for (i = 0; i < n; i++) {
        const float *p = v[i]->pos, *q = v[(i + 1) % n]->pos;
        area += (p[0] - v[0]->pos[0]) * (q[1] - v[0]->pos[1])
              - (q[0] - v[0]->pos[0]) * (p[1] - v[0]->pos[1]);
    }
    if (flip)
        area = -area;
    /* y grows downwards, so an area above 0 is clockwise: GL_CW, 0x900 */
    front = (area > 0.0f) == (s_reg[0x03A0 / 4] == 0x0900);       /* SET_FRONT_FACE */
    if (s_reg[0x0308 / 4] & 1) {                                 /* SET_CULL_FACE_ENABLE */
        uint32_t face = s_reg[0x039C / 4];                       /* SET_CULL_FACE */
        if (face == 0x0408 || face == (front ? 0x0404u : 0x0405u))
            return;
    }
    if (s_reg[(front ? 0x038C : 0x0390) / 4] == NV_POLYGON_LINE) {
        for (i = 0; i < n; i++)
            raster_xf_line(v[i], v[(i + 1) % n]);
    } else {
        for (i = 1; i + 1 < n; i++)
            raster_xf_clipped(v[0], v[i], v[i + 1]);
    }
}

/* Does this batch have lines in it? */
static int batch_has_lines(void)
{
    if (!draws_lines())
        return 0;
    if (s_gpu.prim >= NV_PRIM_LINES && s_gpu.prim <= NV_PRIM_LINE_STRIP)
        return 1;
    return s_gpu.prim >= NV_PRIM_TRIANGLES && s_gpu.prim <= NV_PRIM_POLYGON
        && (s_reg[0x038C / 4] == NV_POLYGON_LINE || s_reg[0x0390 / 4] == NV_POLYGON_LINE);
}

/* The batch's transformed vertices xf[0..n), when batch_has_lines(). */
static void raster_xf_lines(const Nv2aVshOutput *xf, uint32_t n)
{
    const Nv2aVshOutput *v[4];
    uint32_t i, k;

    switch (s_gpu.prim) {
    case NV_PRIM_LINES:
        for (i = 0; i + 1 < n; i += 2)
            raster_xf_line(&xf[i], &xf[i + 1]);
        break;
    case NV_PRIM_LINE_LOOP:
    case NV_PRIM_LINE_STRIP:
        for (i = 0; i + 1 < n; i++)
            raster_xf_line(&xf[i], &xf[i + 1]);
        if (s_gpu.prim == NV_PRIM_LINE_LOOP && n > 2)
            raster_xf_line(&xf[n - 1], &xf[0]);
        break;
    case NV_PRIM_TRIANGLES:
    case NV_PRIM_TRIANGLE_STRIP:
    case NV_PRIM_TRIANGLE_FAN:
        for (i = 0; i + 2 < n; i += s_gpu.prim == NV_PRIM_TRIANGLES ? 3 : 1) {
            v[0] = &xf[s_gpu.prim == NV_PRIM_TRIANGLE_FAN ? 0 : i];
            v[1] = &xf[i + 1];
            v[2] = &xf[i + 2];
            raster_xf_polygon(v, 3, s_gpu.prim == NV_PRIM_TRIANGLE_STRIP && (i & 1));
        }
        break;
    case NV_PRIM_QUADS:
    case NV_PRIM_QUAD_STRIP:
        for (i = 0; i + 3 < n; i += s_gpu.prim == NV_PRIM_QUADS ? 4 : 2) {
            int strip = s_gpu.prim == NV_PRIM_QUAD_STRIP;
            v[0] = &xf[i];
            v[1] = &xf[i + 1];
            v[2] = &xf[i + (strip ? 3 : 2)];
            v[3] = &xf[i + (strip ? 2 : 3)];
            raster_xf_polygon(v, 4, 0);
        }
        break;
    case NV_PRIM_POLYGON: {
        const Nv2aVshOutput **all;

        if (n < 3 || !(all = (const Nv2aVshOutput **)malloc(n * sizeof *all)))
            break;
        for (k = 0; k < n; k++)
            all[k] = &xf[k];
        raster_xf_polygon(all, (int)n, 0);
        free((void *)all);
        break;
    }
    default:
        break;
    }
}

/* ── Vertex programs on the GPU ─────────────────────────────────────────
 *
 * With NV2A_BACKEND_GPU_VERTEX_PROGRAMS the back end runs the program itself,
 * so none of the per-vertex CPU work above is needed for these batches: the
 * executor expands the primitive into an indexed triangle list, gathers each
 * distinct vertex's program inputs once (only the inputs the microcode
 * reads), and passes the microcode and the constants along (Nv2aVpBatch in
 * nv2a_backend.h). Anything it cannot express (no program loaded, vertex
 * indices past 64 K) takes the CPU route unchanged. */
typedef struct {
    float *attrs;
    uint32_t *idx;
    uint32_t mask, floats, nv, ni;
    int overflow;
} GvpCtx;

#define GVP_MAX_IDX (NV_MAX_INDICES * 3)
static float    *s_gvp_attrs;                    /* allocated on first use */
static uint32_t *s_gvp_idx;
static uint32_t *s_gvp_slot_gen, *s_gvp_slot;
static uint32_t  s_gvp_gen;

static void gvp_add(GvpCtx *c, uint32_t index)
{
    if (index >= NV_MAX_INDICES) {
        c->overflow = 1;
        return;
    }
    if (s_gvp_slot_gen[index] != s_gvp_gen) {
        float *dst = c->attrs + (size_t)c->nv * c->floats;
        uint32_t a;
        for (a = 0; a < NV_VERTEX_ATTRS; a++)
            if (c->mask & (1u << a)) {
                /* As transform_vertex reads them: an attribute with no
                 * array is its current value (SET_VERTEX_DATA*). */
                if (!s_gpu.attr[a].size)
                    memcpy(dst, s_gpu.imm_attr[a], 4 * sizeof(float));
                else
                    fetch_attr(&s_gpu.attr[a], index, dst);
                dst += 4;
            }
        s_gvp_slot_gen[index] = s_gvp_gen;
        s_gvp_slot[index] = c->nv++;
    }
    c->idx[c->ni++] = s_gvp_slot[index];
}

static void gvp_tri(GvpCtx *c, uint32_t i0, uint32_t i1, uint32_t i2)
{
    if (c->ni + 3 > GVP_MAX_IDX) {
        c->overflow = 1;
        return;
    }
    gvp_add(c, i0);
    gvp_add(c, i1);
    gvp_add(c, i2);
}

/* The batch's primitive as triangles, in the order the CPU route draws them. */
static void gvp_expand(GvpCtx *c)
{
    const uint32_t *ix = s_gpu.idx;
    uint32_t i, n = s_gpu.idx_count;

    switch (s_gpu.prim) {
    case NV_PRIM_TRIANGLES:
        for (i = 0; i + 2 < n; i += 3)
            gvp_tri(c, ix[i], ix[i + 1], ix[i + 2]);
        break;
    case NV_PRIM_TRIANGLE_STRIP:
        for (i = 0; i + 2 < n; i++) {
            if ((i & 1) && strip_alt_winding())
                gvp_tri(c, ix[i + 1], ix[i], ix[i + 2]);
            else
                gvp_tri(c, ix[i], ix[i + 1], ix[i + 2]);
        }
        break;
    case NV_PRIM_TRIANGLE_FAN:
    case NV_PRIM_POLYGON:
        for (i = 1; i + 1 < n; i++)
            gvp_tri(c, ix[0], ix[i], ix[i + 1]);
        break;
    case NV_PRIM_QUADS:
        for (i = 0; i + 3 < n; i += 4) {
            gvp_tri(c, ix[i], ix[i + 1], ix[i + 2]);
            gvp_tri(c, ix[i], ix[i + 2], ix[i + 3]);
        }
        break;
    case NV_PRIM_QUAD_STRIP:
        for (i = 0; i + 3 < n; i += 2) {
            gvp_tri(c, ix[i], ix[i + 1], ix[i + 3]);
            gvp_tri(c, ix[i], ix[i + 3], ix[i + 2]);
        }
        break;
    default:
        break;
    }
}

/* Length of the program in slots (through the FINAL instruction; 0 if there
 * is none) and which inputs v[i] it reads. Each instruction has one
 * input-register field, shared by whichever of its sources select "input". */
static uint32_t gvp_scan(uint32_t *mask)
{
    const uint32_t (*prog)[4] = nv2a_vsh_program_slots();
    uint32_t pc, len = 0, m = 0;

    for (pc = nv2a_vsh_start_slot(); pc < NV2A_VSH_SLOTS; pc++) {
        const uint32_t *t = prog[pc];
        /* source A, B, C mux == 2 (input); register field in dword 1 bits 9-12 */
        if (((t[2] >> 26) & 3u) == 2 || ((t[2] >> 11) & 3u) == 2 || ((t[3] >> 28) & 3u) == 2)
            m |= 1u << ((t[1] >> 9) & 0xFu);
        len++;
        if (t[3] & 1)
            break;
        if (pc + 1 == NV2A_VSH_SLOTS)
            return 0;                             /* no FINAL: nothing to run */
    }
    *mask = m;
    return len;
}

static uint32_t gvp_hash(const void *p, size_t bytes)
{
    const uint32_t *w = (const uint32_t *)p;
    uint32_t h = 2166136261u;
    size_t i;

    for (i = 0; i < bytes / 4; i++)
        h = (h ^ w[i]) * 16777619u;
    return h ? h : 1u;
}

static int backend_batch_gpu_vp(void)
{
    Nv2aSurface surf;
    Nv2aRenderState rs;
    Nv2aVpBatch vb;
    GvpCtx c;
    uint32_t len, mask = 0, k;

    if (!s_gvp_attrs) {
        s_gvp_attrs = (float *)malloc((size_t)NV_MAX_INDICES * NV_VERTEX_ATTRS * 4 * sizeof(float));
        s_gvp_idx = (uint32_t *)malloc(GVP_MAX_IDX * sizeof(uint32_t));
        s_gvp_slot_gen = (uint32_t *)calloc(NV_MAX_INDICES, sizeof(uint32_t));
        s_gvp_slot = (uint32_t *)calloc(NV_MAX_INDICES, sizeof(uint32_t));
        if (!s_gvp_attrs || !s_gvp_idx || !s_gvp_slot_gen || !s_gvp_slot) {
            free(s_gvp_attrs); free(s_gvp_idx); free(s_gvp_slot_gen); free(s_gvp_slot);
            s_gvp_attrs = NULL; s_gvp_idx = s_gvp_slot_gen = s_gvp_slot = NULL;
            return 0;
        }
    }
    len = gvp_scan(&mask);
    if (!len)
        return 0;
    memset(&c, 0, sizeof c);
    c.attrs = s_gvp_attrs;
    c.idx = s_gvp_idx;
    c.mask = mask;
    for (k = 0; k < NV_VERTEX_ATTRS; k++)
        c.floats += (mask >> k & 1u) ? 4u : 0u;
    if (++s_gvp_gen == 0) {
        memset(s_gvp_slot_gen, 0, NV_MAX_INDICES * sizeof(uint32_t));
        s_gvp_gen = 1;
    }
    gvp_expand(&c);
    if (c.overflow)
        return 0;                                 /* the CPU route handles it */
    if (!c.ni)
        return 1;                                 /* nothing to draw is still handled */

    backend_pipeline_sync();
    backend_comb();
    current_surface(&surf);
    current_render_state(&rs);
    rs.zpass_id = zpass_draw_id();
    memset(&vb, 0, sizeof vb);
    vb.vertex_count = c.nv;
    vb.attrs = c.attrs;
    vb.index_count = c.ni;
    vb.indices = c.idx;
    vb.attr_mask = mask;
    vb.program_len = len;
    vb.program = (const uint32_t (*)[4])&nv2a_vsh_program_slots()[nv2a_vsh_start_slot()];
    vb.program_gen = gvp_hash(vb.program, (size_t)len * 16u);
    vb.constants = nv2a_vsh_constants();
    vb.constants_gen = gvp_hash(vb.constants, sizeof(float) * 4u * NV2A_VSH_CONSTANTS);
    vb.aa_sx = s_gpu.aa_sx;
    vb.aa_sy = s_gpu.aa_sy;
    vb.specular_on = 1;                           /* the CPU path uses oD1 as the program writes it */
    vb.fog_enable = s_gpu.fog_enable;
    vb.fog_mode = s_gpu.fog_mode;
    vb.fog_p0 = s_gpu.fog_param[0];
    vb.fog_p1 = s_gpu.fog_param[1];
    for (k = 0; k < 4; k++) {
        vb.tex_scale[k][0] = vb.tex_scale[k][1] = 1.0f;
        if (s_stage_on[k] && !tex_size_from_format(s_stage_tex[k].color)
            && !rc_is_dot_mode(rc_stage_mode(k))) {
            vb.tex_scale[k][0] = 1.0f / (float)s_stage_tex[k].width;
            vb.tex_scale[k][1] = 1.0f / (float)s_stage_tex[k].height;
        }
        vb.stages[k] = s_stage_on[k] ? &s_stage_tex[k] : NULL;
    }
    vb.state = &rs;
    vb.comb = &s_comb;
    s_gpu.batches_program++;
    s_gpu.verts_program += c.nv;
    if (s_gpu.texs[0].valid)
        note_texture_use();
    s_backend->draw_vp(&surf, &vb);
    s_gpu.tris_drawn += c.ni / 3;
    note_drawn();
    return 1;
}

static int gpu_vp_wanted(void)
{
    return s_backend && s_backend->draw_vp
        && (s_backend->flags & NV2A_BACKEND_GPU_VERTEX_PROGRAMS)
        && s_gpu.prim != NV_PRIM_POINTS          /* sized and cut out by raster_xf_point */
        && !batch_has_lines()                    /* made into rectangles by raster_xf_line */
        && !batch_is_flat()                      /* a vertex has another colour in each primitive */
        && batch_uses_program();
}

static void raster_batch(void)
{
    uint32_t i;
    uint32_t before = s_gpu.tris_drawn;
    /* One line is two vertices, which the rest of this takes for nothing. */
    if (s_gpu.idx_count == 2 && batch_has_lines()
        && (batch_uses_program() || batch_is_ffp())) {
        xf_reuse_begin();
        raster_batch_program();
        return;
    }
    int textured = 0;

    if (s_gpu.idx_count < (s_gpu.prim == NV_PRIM_POINTS && draws_points() ? 1u : 3u))
        return;
    if (gpu_vp_wanted() && backend_batch_gpu_vp())
        return;
    if (batch_uses_program() || batch_is_ffp()) {
        xf_reuse_begin();
        raster_batch_program();
        return;
    }
    if (!batch_is_screen_space()) {
        s_gpu.batches_untransformed++;
        return;
    }

    window_clip_begin();

    /* Count why, once per batch: the texture stage cannot change inside one. */
    {
        const VertexAttr *tc = texcoord_attr();

        if (!(tc->offset && tc->stride))
            s_gpu.batches_no_uv++;
        else if (!s_gpu.texs[0].valid)
            s_gpu.batches_no_tex++;
        else {
            s_gpu.batches_textured++;
            textured = 1;
            note_texture_use();
        }
    }

    switch (s_gpu.prim) {
    case NV_PRIM_TRIANGLES:
        for (i = 0; i + 2 < s_gpu.idx_count; i += 3)
            raster_indexed(s_gpu.idx[i], s_gpu.idx[i+1], s_gpu.idx[i+2],
                           vertex_color(s_gpu.idx[i]));
        break;
    case NV_PRIM_TRIANGLE_STRIP:
        for (i = 0; i + 2 < s_gpu.idx_count; i++) {
            if ((i & 1) && strip_alt_winding())
                raster_indexed(s_gpu.idx[i+1], s_gpu.idx[i], s_gpu.idx[i+2],
                               vertex_color(s_gpu.idx[i]));
            else
                raster_indexed(s_gpu.idx[i], s_gpu.idx[i+1], s_gpu.idx[i+2],
                               vertex_color(s_gpu.idx[i]));
        }
        break;
    case NV_PRIM_TRIANGLE_FAN:
    case NV_PRIM_POLYGON:
        for (i = 1; i + 1 < s_gpu.idx_count; i++)
            raster_indexed(s_gpu.idx[0], s_gpu.idx[i], s_gpu.idx[i+1],
                           vertex_color(s_gpu.idx[0]));
        break;
    case NV_PRIM_QUADS:
        /* Independent quads, four vertices each. A batch of eight is two
         * quads, not one six-triangle fan around the first vertex; with
         * exactly four the two agreed, which is why sharing the fan arm
         * looked right. */
        for (i = 0; i + 3 < s_gpu.idx_count; i += 4) {
            raster_indexed(s_gpu.idx[i], s_gpu.idx[i+1], s_gpu.idx[i+2],
                           vertex_color(s_gpu.idx[i]));
            raster_indexed(s_gpu.idx[i], s_gpu.idx[i+2], s_gpu.idx[i+3],
                           vertex_color(s_gpu.idx[i]));
        }
        break;
    case NV_PRIM_QUAD_STRIP:
        /* Each vertex pair past the first closes another quad against the
         * pair before it. */
        for (i = 0; i + 3 < s_gpu.idx_count; i += 2) {
            raster_indexed(s_gpu.idx[i], s_gpu.idx[i+1], s_gpu.idx[i+3],
                           vertex_color(s_gpu.idx[i]));
            raster_indexed(s_gpu.idx[i], s_gpu.idx[i+3], s_gpu.idx[i+2],
                           vertex_color(s_gpu.idx[i]));
        }
        break;
    default:
        break;                             /* lines: not yet; points: see raster_xf_point */
    }
    if (backend_draws())
        backend_flush(textured);

    if (s_gpu.tris_drawn && (s_gpu.tris_drawn % 500) == 0)
        fprintf(stderr, "  [GPU] %u triangles rasterised\n", s_gpu.tris_drawn);

    /* Capture the surface while the geometry is still on it.
     *
     * The periodic report dumps too, but a title clears every frame and draws
     * in only some of them, so a report almost always lands on a surface that
     * was wiped a moment ago -- which reads as "nothing was drawn" when the
     * triangles went down correctly just before it. A few frames that actually
     * contain geometry are worth more than any number of clears. */
    if (s_gpu.tris_drawn != before && s_drawn_dumps < FB_DUMP_AFTER_DRAW
        && !s_flip_dumping) {
        s_drawn_dumps++;
        dump_surface_synced();
    }
}

/* What a batch actually contains. Before anything can be rasterised, the
 * question is what space attribute 0 arrives in: a title running a vertex
 * program hands over object-space positions that mean nothing without running
 * it, while pre-transformed screen-space coordinates can be drawn directly. */
/* RECOMP_FRAME_TRACE=<flag file>: once the file exists, log every batch of
 * the next whole frame (flip to flip) -- where it drew, with what texture,
 * blend and depth state, and how many pixels it actually wrote. "The frame
 * is black" has many causes and this is what tells them apart. */

static void frame_trace_flip(void)
{
    static const char *flag = (const char *)-1;
    if (flag == (const char *)-1)
        flag = getenv("RECOMP_FRAME_TRACE");
    if (!flag)
        return;
    if (s_ftrace == 3) {
        /* Deleting the flag file re-arms the trace for the next time it
         * appears, so one run can trace several moments. */
        FILE *f = fopen(flag, "rb");
        if (f)
            fclose(f);
        else
            s_ftrace = 0;
        return;
    }
    if (s_ftrace == 2) {
        s_ftrace = 3;
        fprintf(stderr, "[FTRACE] end of frame\n");
        return;
    }
    if (s_ftrace == 0) {
        FILE *f = fopen(flag, "rb");
        if (!f)
            return;
        fclose(f);
        s_ftrace = 2;
        fprintf(stderr, "[FTRACE] frame begins (flip %u)\n", s_gpu.flips);
    }
}

/* Read once: asked for every method and every draw, and a getenv searches the
 * whole environment. */
static int exec_verbose(void)
{
    static int on = -1;

    if (on < 0)
        on = xbox_EnvOn("RECOMP_PB_EXEC_VERBOSE");
    return on;
}

static void draw_primitive(void)
{
    float v[4];
    uint32_t i;

    if (!s_gpu.prim || !s_gpu.idx_count)
        return;
    s_gpu.draws++;
    if ((s_gpu.draws % 200) == 0)
        fprintf(stderr, "  [GPU] draw #%u\n", s_gpu.draws);
    s_gpu.verts += s_gpu.idx_count;

    /* How many batches carry coordinates at all, and what range they span.
     * A pipeline that decodes perfectly and draws nothing is indistinguishable
     * from one that never ran, unless the vertices themselves are measured. */
    {
        float p[4];
        if (fetch_attr(&s_gpu.attr[0], s_gpu.idx[0], p)) {
            if (p[0] != 0.0f || p[1] != 0.0f || p[2] != 0.0f) {
                s_gpu.nonzero_draws++;
                if (p[0] < s_gpu.min_x) s_gpu.min_x = p[0];
                if (p[0] > s_gpu.max_x) s_gpu.max_x = p[0];
                if (p[1] < s_gpu.min_y) s_gpu.min_y = p[1];
                if (p[1] > s_gpu.max_y) s_gpu.max_y = p[1];
            }
        }
    }

    {
        uint32_t t0 = s_gpu.tris_drawn;
        uint64_t p0 = s_gpu.pixels, ns = xbox_HostNowNs();
        raster_batch();
        s_gpu_time.draw += xbox_HostNowNs() - ns;
        if (s_ftrace == 2) {
            fprintf(stderr, "[FTRACE] %s prim %u n %u surf %08X %ux%u+%u+%u"
                    " pitch %u | tex %s %08X %ux%u fmt %02X | blend %u %X/%X"
                    " eq %X | z test %u func %X mask %u | tris %u px %llu\n",
                    (s_gpu.xf_mode & 3) == 2 ? "PRG" : "FIX", s_gpu.prim,
                    s_gpu.idx_count, s_gpu.color_offset, s_gpu.clip_w,
                    s_gpu.clip_h, s_gpu.clip_x, s_gpu.clip_y, s_gpu.pitch,
                    s_gpu.texs[0].valid ? "on" : "off", s_gpu.texs[0].offset,
                    s_gpu.texs[0].width, s_gpu.texs[0].height, s_gpu.texs[0].color,
                    s_gpu.blend_enable, s_gpu.blend_sfactor,
                    s_gpu.blend_dfactor, s_gpu.blend_equation,
                    s_gpu.depth_test, s_gpu.depth_func, s_gpu.depth_mask,
                    s_gpu.tris_drawn - t0,
                    (unsigned long long)(s_gpu.pixels - p0));
            if ((s_gpu.xf_mode & 3) == 2 && s_xf)
                fprintf(stderr, "[FTRACE]     v0 %g %g %g %g  v1 %g %g  v2 %g %g%c",
                        s_xf[0].pos[0], s_xf[0].pos[1], s_xf[0].pos[2],
                        s_xf[0].pos[3], s_xf[1].pos[0], s_xf[1].pos[1],
                        s_xf[2].pos[0], s_xf[2].pos[1], 10);
            if (s_gpu.rc_seen) {
                int st;
                fprintf(stderr, "[FTRACE]     rc stages %u ctl %08X prog %05X fin %08X %08X",
                        s_gpu.rc.control & 0xFF, s_gpu.rc.control,
                        s_gpu.rc.stage_program, s_gpu.rc.final0, s_gpu.rc.final1);
                for (st = 0; st < 4; st++)
                    if ((s_gpu.rc.stage_program >> (st * 5)) & 0x1F)
                        fprintf(stderr, " | t%d %08X %ux%u fmt %02X%s", st,
                                s_gpu.texs[st].offset, s_gpu.texs[st].width,
                                s_gpu.texs[st].height, s_gpu.texs[st].color,
                                s_gpu.texs[st].valid ? "" : " (invalid)");
                fputc(10, stderr);
                for (st = 0; st < (int)(s_gpu.rc.control & 0xFF) && st < 8; st++)
                    fprintf(stderr, "[FTRACE]       s%d icw %08X %08X ocw %08X %08X c %08X %08X%c",
                            st, s_gpu.rc.color_icw[st], s_gpu.rc.alpha_icw[st],
                            s_gpu.rc.color_ocw[st], s_gpu.rc.alpha_ocw[st],
                            s_gpu.rc.factor0[st], s_gpu.rc.factor1[st], 10);
            }
            if ((s_gpu.xf_mode & 3) == 2) {
                uint32_t r;
                for (r = 112; r < 116; r++) {
                    const float *c = nv2a_vsh_constant(r);
                    fprintf(stderr, "[FTRACE]     c[%u] %g %g %g %g%c", r,
                            c[0], c[1], c[2], c[3], 10);
                }
            }
        }
    }

    if (exec_verbose()) {
        static int shown;
        if (shown++ < 6) {
            fprintf(stderr, "  [GPU] prim %u, %u indices, pos attr:"
                            " off 0x%08X type %u size %u stride %u\n",
                    s_gpu.prim, s_gpu.idx_count, s_gpu.attr[0].offset,
                    s_gpu.attr[0].type, s_gpu.attr[0].size, s_gpu.attr[0].stride);
            /* The texture stage, for either kind of batch. This used to print
             * only for inline batches, which meant a title drawing through
             * vertex arrays -- Half-Life 2's menu, for one -- showed no
             * texture state at all, and the reason a quad sampled flat was
             * invisible. */
            fprintf(stderr, "  [GPU]   tex: off 0x%08X %ux%u pitch %u"
                            " colour 0x%02X swizzled %d valid %d\n",
                    s_gpu.texs[0].offset, s_gpu.texs[0].width, s_gpu.texs[0].height,
                    s_gpu.texs[0].pitch, s_gpu.texs[0].color,
                    d3d8_format_is_swizzled(s_gpu.texs[0].color), s_gpu.texs[0].valid);
            {
                uint32_t k;
                for (k = 0; k < s_gpu.idx_count && k < 3; k++) {
                    float t[2];
                    if (fetch_texcoord(s_gpu.idx[k], t))
                        fprintf(stderr, "  [GPU]   uv[%u] = %.3f %.3f\n",
                                k, t[0], t[1]);
                }
            }
            /* An inline batch has no guest buffer to go and look at -- the
             * vertices are the payload -- so print the payload too. */
            if (s_gpu.inline_active) {
                uint32_t k;
                fprintf(stderr, "  [GPU]   inline %u dwords:", s_gpu.inline_count);
                for (k = 0; k < s_gpu.inline_count && k < 16; k++)
                    fprintf(stderr, " %08X", s_gpu.inline_buf[k]);
                fprintf(stderr, "\n");
                for (k = 0; k < s_gpu.idx_count && k < 4; k++) {
                    float t[2];
                    if (fetch_texcoord(s_gpu.idx[k], t))
                        fprintf(stderr, "  [GPU]   uv[%u] = %.3f %.3f\n",
                                k, t[0], t[1]);
                }
                fprintf(stderr, "  [GPU]   tex: off 0x%08X %ux%u pitch %u"
                                " colour 0x%02X valid %d\n",
                        s_gpu.texs[0].offset, s_gpu.texs[0].width, s_gpu.texs[0].height,
                        s_gpu.texs[0].pitch, s_gpu.texs[0].color, s_gpu.texs[0].valid);
            }
            {
                /* Every attribute the batch has, not just position. If the
                 * other streams carry data and position does not, the problem
                 * is one buffer rather than the whole vertex path. */
                const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
                uint32_t a, k;
                for (a = 0; a < NV_VERTEX_ATTRS; a++) {
                    const VertexAttr *at = &s_gpu.attr[a];
                    uint32_t nz = 0;
                    if (!at->offset || !at->size)
                        continue;
                    for (k = 0; k < 64; k++)
                        if (mem[at->offset + k]) nz++;
                    fprintf(stderr, "  [GPU]   attr%-2u off 0x%08X type %u"
                                    " size %u stride %-3u  %u/64 bytes set\n",
                            a, at->offset, at->type, at->size, at->stride, nz);
                }
            }
            {
                /* Raw bytes at the array, in case the values read as zero:
                 * that looks the same whether the offset is wrong or the
                 * buffer genuinely has not been filled yet. */
                const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
                uint32_t k;
                fprintf(stderr, "  [GPU]   bytes @0x%08X:", s_gpu.attr[0].offset);
                for (k = 0; k < 32; k++)
                    fprintf(stderr, " %02X", mem[s_gpu.attr[0].offset + k]);
                fprintf(stderr, "\n");
                fprintf(stderr, "  [GPU]   indices:");
                for (k = 0; k < s_gpu.idx_count && k < 8; k++)
                    fprintf(stderr, " %u", s_gpu.idx[k]);
                fprintf(stderr, "\n");
            }
            for (i = 0; i < s_gpu.idx_count && i < 3; i++) {
                if (fetch_attr(&s_gpu.attr[0], s_gpu.idx[i], v))
                    fprintf(stderr, "  [GPU]   v[%u] = %.3f %.3f %.3f %.3f\n",
                            s_gpu.idx[i], v[0], v[1], v[2], v[3]);
            }
        }
    }
}

/* Draw the vertices the title wrote straight into the pushbuffer.
 *
 * INLINE_ARRAY carries no offsets and no indices: the dwords between BEGIN and
 * END *are* the vertex buffer, packed in attribute order using the same
 * SET_VERTEX_DATA_ARRAY_FORMAT registers an ordinary array would use. So the
 * whole batch is describable as a vertex array whose base happens to be that
 * payload, which means synthesising the layout and handing it to the existing
 * path -- rather than a second copy of the topology and rasterisation code.
 *
 * The title's own attribute table is saved and put back: these offsets and
 * strides are ours, and it has not stopped using its.
 *
 * Every attribute starts on a dword and takes its own size rounded up to one:
 * two signed shorts are 4 bytes, three are 8. The rounding only matters for a
 * size that is no whole dword (one or three shorts, up to three bytes). No
 * title has shown one of those yet, so there it is an assumption.
 */
static void draw_inline_array(void)
{
    VertexAttr saved[NV_VERTEX_ATTRS];
    uint32_t off = 0, a, i, vsize, count;

    memcpy(saved, s_gpu.attr, sizeof saved);

    for (a = 0; a < NV_VERTEX_ATTRS; a++) {
        if (!s_gpu.attr[a].size)
            continue;
        s_gpu.attr[a].offset = off;
        off += (attr_elem_bytes(&s_gpu.attr[a]) + 3u) & ~3u;
    }
    vsize = off;
    if (!vsize)
        goto out;

    count = (s_gpu.inline_count * 4) / vsize;
    if (count < 3 || count > NV_MAX_INDICES)
        goto out;
    for (a = 0; a < NV_VERTEX_ATTRS; a++)
        if (s_gpu.attr[a].size)
            s_gpu.attr[a].stride = vsize;

    for (i = 0; i < count; i++)
        s_gpu.idx[i] = i;
    s_gpu.idx_count = count;

    s_gpu.inline_active = 1;
    draw_primitive();
    s_gpu.inline_active = 0;

out:
    memcpy(s_gpu.attr, saved, sizeof saved);
    s_gpu.idx_count = 0;
}

/* Draw the vertices SET_VERTEX3F/4F completed.
 *
 * Same trick as draw_inline_array: rather than a second copy of the topology
 * and rasterisation code, describe what was accumulated as an ordinary vertex
 * array and hand it to the existing path. The layout is ours and fixed, so
 * the attribute table is written out here rather than derived from the
 * title's format registers.
 *
 * The title's own table is saved and put back -- it has not stopped using it.
 *
 * ponytail: position, diffuse and texcoord0 only. That is what a 2D quad
 * carries and what this rasteriser samples; a second texcoord set or a normal
 * would need the D3D11 translator, not more slots here.
 */
static void draw_immediate(void)
{
    VertexAttr saved[NV_VERTEX_ATTRS];
    uint32_t i;

    if (s_gpu.imm_count < 3)
        return;

    memcpy(saved, s_gpu.attr, sizeof saved);
    memset(s_gpu.attr, 0, sizeof s_gpu.attr);
    /* Offsets are byte offsets into inline_buf here, not guest addresses --
     * fetch_attr reads them that way while inline_active is set, which is
     * also why 0 is a legal offset for position. Every attribute is a float4;
     * the ones the batch never set carry their standing values, as on the
     * GPU. */
    for (i = 0; i < NV_VERTEX_ATTRS; i++) {
        s_gpu.attr[i].type = 2;
        s_gpu.attr[i].size = 4;
        s_gpu.attr[i].offset = i * 16;
        s_gpu.attr[i].stride = IMM_VERTEX_DWORDS * 4;
    }

    for (i = 0; i < s_gpu.imm_count && i < NV_MAX_INDICES; i++)
        s_gpu.idx[i] = i;
    s_gpu.idx_count = i;

    /* fetch_attr bounds-checks against inline_count dwords. */
    s_gpu.inline_count = s_gpu.imm_count * IMM_VERTEX_DWORDS;
    s_gpu.inline_active = 1;
    draw_primitive();
    s_gpu.inline_active = 0;

    memcpy(s_gpu.attr, saved, sizeof saved);
    s_gpu.idx_count = 0;
    s_gpu.inline_count = 0;
}

/* A vertex is complete: append all 16 attributes in the layout
 * draw_immediate describes. */
static void imm_emit_vertex(void)
{
    uint32_t at = s_gpu.imm_count * IMM_VERTEX_DWORDS;

    if (!s_gpu.prim || at + IMM_VERTEX_DWORDS > NV_MAX_INLINE)
        return;
    memcpy(&s_gpu.inline_buf[at], s_gpu.imm_attr, sizeof s_gpu.imm_attr);
    s_gpu.imm_count++;
}

/* The immediate-mode writes. Returns 1 if `method` was one of them.
 *
 * Split out because it is a range test against five separate bases, and that
 * reads better than five more cases in an already long switch.
 */
/* The immediate-mode attribute methods (xemu pgraph.c SET_VERTEX_DATA*).
 * Each sets an attribute's current value; completing attribute 0 -- the
 * position -- emits a vertex carrying every attribute as it stands. This used
 * to keep position, diffuse and texcoord 0 only, which dropped any quad with
 * a second texture coordinate: Burnout 3 composites its whole 3D scene into
 * the frame with exactly such a quad, and the frame never got the scene. */
static int imm_vertex_method(uint32_t method, uint32_t param)
{
    union { uint32_t u; float f; } v;
    uint32_t attr, c;
    float *a;
    v.u = param;

    if (method >= NV097_SET_VERTEX4F && method < NV097_SET_VERTEX4F + 16) {
        c = (method - NV097_SET_VERTEX4F) / 4;
        s_gpu.imm_attr[0][c] = v.f;
        s_gpu.imm_used |= 1;
        if (c == 3)
            imm_emit_vertex();
        return 1;
    }
    if (method >= NV097_SET_VERTEX3F && method < NV097_SET_VERTEX3F + 12) {
        c = (method - NV097_SET_VERTEX3F) / 4;
        s_gpu.imm_attr[0][c] = v.f;
        s_gpu.imm_used |= 1;
        if (c == 2) {
            s_gpu.imm_attr[0][3] = 1.0f;
            imm_emit_vertex();
        }
        return 1;
    }
    if (method >= NV097_SET_VERTEX_DATA2F_M
            && method < NV097_SET_VERTEX_DATA2F_M + NV_VERTEX_ATTRS * 8) {
        attr = (method - NV097_SET_VERTEX_DATA2F_M) / 8;
        c = ((method - NV097_SET_VERTEX_DATA2F_M) % 8) / 4;
        a = s_gpu.imm_attr[attr];
        a[c] = v.f;
        if (c == 1) {
            a[2] = 0.0f; a[3] = 1.0f;
        }
        s_gpu.imm_used |= (uint16_t)(1u << attr);
        if (attr == 0 && c == 1)
            imm_emit_vertex();
        return 1;
    }
    if (method >= NV097_SET_VERTEX_DATA4F_M
            && method < NV097_SET_VERTEX_DATA4F_M + NV_VERTEX_ATTRS * 16) {
        attr = (method - NV097_SET_VERTEX_DATA4F_M) / 16;
        c = ((method - NV097_SET_VERTEX_DATA4F_M) % 16) / 4;
        s_gpu.imm_attr[attr][c] = v.f;
        s_gpu.imm_used |= (uint16_t)(1u << attr);
        if (attr == 0 && c == 3)
            imm_emit_vertex();
        return 1;
    }
    if (method >= NV097_SET_VERTEX_DATA2S
            && method < NV097_SET_VERTEX_DATA2S + NV_VERTEX_ATTRS * 4) {
        attr = (method - NV097_SET_VERTEX_DATA2S) / 4;
        a = s_gpu.imm_attr[attr];
        a[0] = (float)(int16_t)(param & 0xFFFF);
        a[1] = (float)(int16_t)(param >> 16);
        a[2] = 0.0f; a[3] = 1.0f;
        s_gpu.imm_used |= (uint16_t)(1u << attr);
        if (attr == 0)
            imm_emit_vertex();
        return 1;
    }
    if (method >= NV097_SET_VERTEX_DATA4UB
            && method < NV097_SET_VERTEX_DATA4UB + NV_VERTEX_ATTRS * 4) {
        /* Bytes in register order, x from the low byte (xemu). */
        attr = (method - NV097_SET_VERTEX_DATA4UB) / 4;
        a = s_gpu.imm_attr[attr];
        a[0] = (float)( param        & 0xFF) / 255.0f;
        a[1] = (float)((param >>  8) & 0xFF) / 255.0f;
        a[2] = (float)((param >> 16) & 0xFF) / 255.0f;
        a[3] = (float)( param >> 24        ) / 255.0f;
        s_gpu.imm_used |= (uint16_t)(1u << attr);
        if (attr == 0)
            imm_emit_vertex();
        return 1;
    }
    if (method >= NV097_SET_VERTEX_DATA4S_M
            && method < NV097_SET_VERTEX_DATA4S_M + NV_VERTEX_ATTRS * 8) {
        attr = (method - NV097_SET_VERTEX_DATA4S_M) / 8;
        c = ((method - NV097_SET_VERTEX_DATA4S_M) % 8) / 4;
        a = s_gpu.imm_attr[attr];
        a[c * 2]     = (float)(int16_t)(param & 0xFFFF);
        a[c * 2 + 1] = (float)(int16_t)(param >> 16);
        s_gpu.imm_used |= (uint16_t)(1u << attr);
        if (attr == 0 && c == 1)
            imm_emit_vertex();
        return 1;
    }
    return 0;
}
/* The texture stage registers, all four stages. Stage i's registers are
 * 0x1B00 + 0x40*i onwards; only stage 0 used to be decoded, which was
 * enough for menus drawn one texture at a time and not for a 3D frame that
 * composites its scene through a second stage. */
static void tex_stage_method(uint32_t method, uint32_t param)
{
    uint32_t stage = (method - NV_TEX_FIRST) / 0x40;
    uint32_t reg = NV_TEX_FIRST + ((method - NV_TEX_FIRST) & 0x3F);
    Texture *t = &s_gpu.texs[stage];

    switch (reg) {
    case NV097_SET_TEXTURE_OFFSET:
        /* A DMA-object offset like a surface's: physical, reached through
         * the contiguous window when it names contiguous memory. */
        t->offset = dma_resolve(param);
        break;
    case NV097_SET_TEXTURE_FORMAT:
        t->color = (param >> 8) & 0xFF;
        t->cube = (param >> 2) & 1;
        t->border_color = (param >> 3) & 1;    /* BORDER_SOURCE: colour */
        t->levels = (param >> 16) & 0xF;
        /* A swizzled texture carries its own dimensions here, as log2 in
         * BASE_SIZE_U/V. It has to: IMAGE_RECT describes a linear image, and
         * a title that only uses swizzled textures never sends one. */
        if (tex_size_from_format(t->color)) {
            t->width  = 1u << ((param >> 20) & 0xF);
            t->height = 1u << ((param >> 24) & 0xF);
        }
        t->depth = (param >> 4 & 0xF) == 3 ? 1u << (param >> 28) : 0;   /* three dimensions */
        break;
    case NV097_SET_TEXTURE_PALETTE:
        /* The low six bits carry the DMA context and the entry count. */
        t->palette = dma_resolve(param & ~0x3Fu);
        t->palette_len = 256u >> ((param >> 2) & 3);
        break;
    case NV097_SET_TEXTURE_ADDRESS:
        /* Four bits per axis: 1 wrap, 2 mirror, 3 clamp-to-edge, 4 border
         * (the border colour when FORMAT selects it, else clamped). */
        t->addr_u =  param        & 0xF;
        t->addr_v = (param >>  8) & 0xF;
        t->addr_w = (param >> 16) & 0xF;
        break;
    case NV097_SET_TEXTURE_CONTROL1:
        t->pitch = param >> 16;          /* linear formats only */
        break;
    case NV097_SET_TEXTURE_IMAGE_RECT:
        t->width  = param >> 16;
        t->height = param & 0xFFFF;
        break;
    case 0x1B14:                                  /* SET_TEXTURE_FILTER */
        t->filter = param;
        break;
    case 0x1B24:                                  /* SET_TEXTURE_BORDER_COLOR */
        t->border = param;
        break;
    case 0x1B28: case 0x1B2C: case 0x1B30: case 0x1B34: /* SET_TEXTURE_SET_BUMP_ENV_MAT */
    case 0x1B38:                                  /* SET_TEXTURE_SET_BUMP_ENV_SCALE */
    case 0x1B3C:                                  /* SET_TEXTURE_SET_BUMP_ENV_OFFSET */
        memcpy(&t->bump[(reg - 0x1B28) / 4], &param, 4);
        break;
    default:
        break;
    }
    tex_update_valid(t);
    if (stage == 0)
        record_tex_reg(method, param);
}

/* The flip hold (nv2a_flip_hold.h). The executor arms it at FLIP_STALL; the
 * ack loop in xbox_memory_layout.c polls it each pass and, while it holds,
 * walks nothing, leaves DMA_GET behind PUT and the PFB flush unacknowledged.
 * Both run on the ack thread, so the state needs no lock. */
static XboxFlipHold s_flip_hold;
static uint32_t s_vbl_count;        /* the vblank count last seen to move */
static uint64_t s_vbl_moved_ns;
/* The vblank count when the walk that reaches a FLIP_STALL began, which is
 * close to when the title submitted the segment holding its Swap. Sampled
 * at the FLIP_STALL instead, the segment's own draw time (several ms) moved
 * a frame the title swapped just before a vblank past it; the title's next
 * frame then counted as a second flip in the same vblank and was held for
 * most of a frame. */
static uint32_t s_walk_vbl;

void nv2a_pb_exec_walk_begin(void)
{
    s_walk_vbl = xbox_VblankCount();
}

/* Flips the title has made: its own frame count, which a pad movie
 * (usb_gamepad.c) is keyed by. Read without a lock from another thread; a
 * stale read is a frame late, which the movie tolerates anyway. */
uint32_t nv2a_pb_exec_flip_count(void)
{
    return *(volatile uint32_t *)&s_gpu.flips;
}

/* Frame times for the periodic [GPU] report: host time between the flips
 * the executor reaches, the longest since the last report, and how many
 * went past 50, 100 and 250 ms. A frame rate that looks fine as an average
 * can hide single frames that stall for a quarter of a second; this line
 * shows them. Written by the executor thread, read and reset by the report;
 * a torn read is a diagnostic one report off, nothing more. */
static const uint64_t k_frame_over_ns[3] = {
    50000000ull, 100000000ull, 250000000ull
};
static struct {
    uint64_t last_ns, longest_ns;
    uint32_t over[3];
} s_frame_time;

/* Draws and vertices in each of the last frames, with the time each
 * finished: under RECOMP_SKIP_MOVIES=hold, kernel_bridge.c asks whether the
 * picture changed while A was held. A menu over a background movie redraws
 * when A selects something (another screen: other text, other counts); a
 * cutscene goes on as it was. One writer (the executor, at each flip) fills
 * a slot and then counts it; the guest's thread reads. A slot read while it
 * is rewritten, 128 frames on, gives one wrong frame, which can only make
 * the answer "changed" once. No Interlocked: tests link the executor
 * without the platform layer. */
#define FRAME_DRAWS_RING 128u
static struct {
    volatile uint64_t at_ns;
    volatile uint32_t draws, verts;
} s_fd[FRAME_DRAWS_RING];
static volatile uint32_t s_fd_next;

void nv2a_frame_draws_note(uint64_t now_ns, uint32_t draws, uint32_t verts)
{
    uint32_t i = s_fd_next;
    s_fd[i % FRAME_DRAWS_RING].draws = draws;
    s_fd[i % FRAME_DRAWS_RING].verts = verts;
    s_fd[i % FRAME_DRAWS_RING].at_ns = now_ns;
    s_fd_next = i + 1;
}

uint32_t nv2a_frame_draws_since(uint64_t since_ns, uint32_t lo_hi[4])
{
    uint32_t n = 0, i, k, d, v;
    uint32_t last = s_fd_next;

    lo_hi[0] = lo_hi[1] = lo_hi[2] = lo_hi[3] = 0;
    for (k = 0; k < FRAME_DRAWS_RING && k < last; k++) {
        i = (last - 1 - k) % FRAME_DRAWS_RING;
        if (s_fd[i].at_ns < since_ns)
            break;                          /* older than asked: done */
        d = s_fd[i].draws;
        v = s_fd[i].verts;
        if (!n || d < lo_hi[0]) lo_hi[0] = d;
        if (!n || d > lo_hi[1]) lo_hi[1] = d;
        if (!n || v < lo_hi[2]) lo_hi[2] = v;
        if (!n || v > lo_hi[3]) lo_hi[3] = v;
        n++;
    }
    return n;
}

static void frame_time_flip(uint64_t now_ns)
{
    if (s_frame_time.last_ns && now_ns > s_frame_time.last_ns) {
        uint64_t d = now_ns - s_frame_time.last_ns;
        int i;
        if (d > s_frame_time.longest_ns)
            s_frame_time.longest_ns = d;
        for (i = 0; i < 3; i++)
            s_frame_time.over[i] += d > k_frame_over_ns[i];
    }
    s_frame_time.last_ns = now_ns;
}

/* The longest frame since the last call and the frames over 50, 100 and
 * 250 ms, then reset. The frame still open counts towards the longest, so a
 * stall shows in the report it happens in rather than after it ends. */
void nv2a_pb_exec_frame_times(uint64_t *longest_ns, uint32_t over[3])
{
    uint64_t now = xbox_HostNowNs(), longest = s_frame_time.longest_ns;
    int i;

    if (s_frame_time.last_ns && now > s_frame_time.last_ns
        && now - s_frame_time.last_ns > longest)
        longest = now - s_frame_time.last_ns;
    *longest_ns = longest;
    for (i = 0; i < 3; i++) {
        over[i] = s_frame_time.over[i];
        s_frame_time.over[i] = 0;
    }
    s_frame_time.longest_ns = 0;
}

/* RECOMP_FLIP_PACING: unset or 0 off (flips complete at once and frame
 * counters are bumped on every flip, as before), edge (D3D's rule: a late
 * frame waits for the next vblank), anything else on. Opt-in: it holds the
 * title's GPU on the guest vblank clock, which only runs under RECOMP_VBLANK,
 * and a held flip is a stall a title's own pacing has never seen here.
 * The first caller can be the timer thread, a KeSetTimer caller (through
 * the vblank mode) or the ack thread. Two first callers read the same
 * variable and store the same values, the edge flag before the mode, so the
 * race costs at most a second log line. No Interlocked: tests link the
 * executor without the platform layer (tests/nv2a_ffp_backend). */
int nv2a_pb_exec_flip_pacing(void)
{
    static volatile int mode = -1;
    if (mode < 0) {
        const char *e = getenv("RECOMP_FLIP_PACING");
        int m = (!e || !*e || !strcmp(e, "0")) ? 0
                : !strcmp(e, "edge") ? 2 : 1;
        s_flip_hold.edge = m == 2;
        mode = m;
        if (e)
            fprintf(stderr, "  [GPU] flip pacing %s (RECOMP_FLIP_PACING=%s)\n",
                    m == 0 ? "off" : m == 2 ? "edge" : "on", e);
    }
    return mode;
}

/* The guest vblank count, and whether it is a running clock: vblanks are on
 * and the count moved within XBOX_FLIP_CLOCK_STALE_NS. Without it a hold
 * would only ever end on its timeout. */
static uint32_t flip_clock(uint64_t now_ns, int *ok)
{
    uint32_t c = xbox_VblankCount();
    if (c != s_vbl_count) {
        s_vbl_count = c;
        s_vbl_moved_ns = now_ns;
    }
    *ok = s_vbl_moved_ns && now_ns - s_vbl_moved_ns < XBOX_FLIP_CLOCK_STALE_NS;
    return c;
}

/* Once per pass of the ack loop: 1 while a flip is held. */
int nv2a_pb_exec_flip_poll(void)
{
    uint64_t now;
    uint32_t c;
    int ok;

    if (!s_flip_hold.held)
        return 0;
    now = xbox_HostNowNs();
    c = flip_clock(now, &ok);
    return xbox_FlipHoldPoll(&s_flip_hold, c, now, ok);
}

/* The hold's line in the periodic [GPU] report, then reset. */
static void flip_hold_report(void)
{
    XboxFlipHold *h = &s_flip_hold;
    if (nv2a_pb_exec_flip_pacing() == 0)
        return;
    fprintf(stderr, "[GPU] flip hold: holds %u held_ms %.1f hold_timeouts %u"
            " clock_stops %u iv0 %u iv1 %u iv2 %u iv3 %u nonop %u"
            " counters_owned %u\n", h->holds, h->held_ns / 1e6, h->timeouts,
            h->clock_stops, h->iv[0], h->iv[1], h->iv[2], h->iv[3], h->nonop,
            xbox_Nv2aFrameCountersOwned());
    h->holds = h->timeouts = h->clock_stops = h->nonop = 0;
    h->iv[0] = h->iv[1] = h->iv[2] = h->iv[3] = 0;
    h->held_ns = 0;
}

/* The time line of the periodic [GPU] report (see s_gpu_time), then reset.
 * "draws" holds vertices, pixels and the rest of a batch (clipping, triangle
 * setup, screen-space batches); "other" is the wall time outside draws and
 * clears. A draw-bound executor shows other near 0; a title the executor is
 * waiting on shows it near the wall time. */
static void gpu_time_report(void)
{
    uint64_t now = xbox_HostNowNs();

    if (s_gpu_time.since && now > s_gpu_time.since) {
        uint64_t wall = now - s_gpu_time.since;
        uint64_t px = s_gpu_time.px_serial + s_gpu_time.px_pooled;
        uint64_t busy = s_gpu_time.draw + s_gpu_time.clear;
        uint64_t rest = s_gpu_time.draw > s_gpu_time.vertex + px
                      ? s_gpu_time.draw - s_gpu_time.vertex - px : 0;
        uint64_t in_walk = busy + s_gpu_time.flip;
        uint64_t out = s_gpu_time.walk + s_gpu_time.report;
        fprintf(stderr, "[GPU] time %.0f ms: draws %.0f (vertices %.0f, pixels"
                        " %.0f on the executor in %u runs + %.0f pooled in %u,"
                        " rest %.0f), clears %.0f, other %.0f",
                wall / 1e6, s_gpu_time.draw / 1e6, s_gpu_time.vertex / 1e6,
                s_gpu_time.px_serial / 1e6, s_gpu_time.serial_runs,
                s_gpu_time.px_pooled / 1e6, s_gpu_time.pooled_runs, rest / 1e6,
                s_gpu_time.clear / 1e6, wall > busy ? (wall - busy) / 1e6 : 0.0);
        /* Without a driving thread's walk times (a test calling the
         * executor directly) the split is unknown, and the line ends here. */
        if (s_gpu_time.walk)
            fprintf(stderr, " (flips %.0f, methods %.0f, last report %.0f,"
                            " waiting for the title %.0f)",
                    s_gpu_time.flip / 1e6,
                    s_gpu_time.walk > in_walk ? (s_gpu_time.walk - in_walk) / 1e6 : 0.0,
                    s_gpu_time.report / 1e6,
                    wall > out ? (wall - out) / 1e6 : 0.0);
        fputc('\n', stderr);
    }
    memset(&s_gpu_time, 0, sizeof s_gpu_time);
    s_gpu_time.since = now;
}

/* What gpu_time_report would print, for tests: ns[] is draw, vertex, pixels
 * on the executor, pixels pooled, clear; runs[] executor, pooled. */
void nv2a_gpu_time(uint64_t ns[5], uint32_t runs[2])
{
    ns[0] = s_gpu_time.draw;      ns[1] = s_gpu_time.vertex;
    ns[2] = s_gpu_time.px_serial; ns[3] = s_gpu_time.px_pooled;
    ns[4] = s_gpu_time.clear;
    runs[0] = s_gpu_time.serial_runs; runs[1] = s_gpu_time.pooled_runs;
}

/* The rest of the split, for tests: flips, walks, the last report. */
void nv2a_gpu_time_walk(uint64_t ns[3])
{
    ns[0] = s_gpu_time.flip; ns[1] = s_gpu_time.walk; ns[2] = s_gpu_time.report;
}

/* From the thread that drives the executor: one walk of the pushbuffer took
 * walk_ns, and a report report_ns (0 when it made none). A report resets the
 * totals, so its own time goes into the next one, as "last report". Called
 * on the executor's own thread, like everything that adds to s_gpu_time. */
void nv2a_pb_exec_walk_time(uint64_t walk_ns, uint64_t report_ns)
{
    s_gpu_time.walk += walk_ns;
    s_gpu_time.report += report_ns;
}

static int s_exec_inited;

/* SET_TRANSFORM_CONSTANT(i), 0x0B80..0x0BFC on the 3D subchannel, without
 * the general dispatch. A title that skins or animates on the GPU uploads
 * these by the hundred thousand a frame -- most of its pushbuffer words --
 * and each one went through every early check in nv2a_pb_exec_method and the
 * whole range ladder of its default case before reaching the constant store.
 * The dispatcher does exactly three things with such a word: its one-time
 * setup, the register file, and nv2a_vsh_constant_word. This does the last
 * two, and leaves the word to the dispatcher (returns 0) until the setup has
 * run. RECOMP_PB_CONST_FAST=0 sends every word through the dispatcher. */
int nv2a_pb_exec_constant_word(uint32_t method, uint32_t param)
{
    static int on = -1;

    if (on < 0) {
        const char *e = getenv("RECOMP_PB_CONST_FAST");
        on = !(e && e[0] == '0');
    }
    if (!on || !s_exec_inited)
        return 0;
    s_reg[(method & 0x1FFCu) / 4] = param;
    nv2a_vsh_constant_word(param);
    return 1;
}

/* A run of one method's words, without the general dispatch: the indices and
 * inline vertices of a draw, most of what a title sends. The same is done with
 * each of them as below. 0: not such a method, nothing done. */
int nv2a_pb_exec_run(uint32_t method, const uint32_t *p, uint32_t n)
{
    uint32_t i;

    if (!s_exec_inited || !n
            || (method != NV097_ARRAY_ELEMENT16 && method != 0x1808
                && method != NV097_INLINE_ARRAY))
        return 0;
    s_reg[method / 4] = p[n - 1];
    if (!s_gpu.prim)
        return 1;
    switch (method) {
    case NV097_ARRAY_ELEMENT16:
        for (i = 0; i < n && s_gpu.idx_count + 2 <= NV_MAX_INDICES; i++) {
            s_gpu.idx[s_gpu.idx_count++] = p[i] & 0xFFFF;
            s_gpu.idx[s_gpu.idx_count++] = p[i] >> 16;
        }
        break;
    case 0x1808:                            /* ARRAY_ELEMENT32 */
        for (i = 0; i < n && s_gpu.idx_count < NV_MAX_INDICES; i++)
            s_gpu.idx[s_gpu.idx_count++] = p[i];
        break;
    default:
        for (i = 0; i < n && s_gpu.inline_count < NV_MAX_INLINE; i++)
            s_gpu.inline_buf[s_gpu.inline_count++] = p[i];
        break;
    }
    return 1;
}

/* ---- The 2D engine's copy -------------------------------------------- */

/* D3D's CopyRects is not a draw: it goes to the 2D engine, as
 * NV_CONTEXT_SURFACES_2D (0x62: both surfaces) and NV_IMAGE_BLIT (0x9F: the
 * rectangle), which the XDK's D3D binds to subchannels 3 and 2. A title that
 * copies its finished scene, draws a glow from the copy and paints the two
 * back over the screen shows a black world when the copy is not made.
 *
 * RECOMP_IMAGE_BLIT=1 makes it, off by default: without it these methods are
 * counted as unhandled, as before. The offsets and values are nv2a_regs.h's.
 *
 * Only SRCCOPY is done; the blending operation stays unhandled. A source that
 * was drawn as a depth buffer is copied as guest memory has it, and so is one
 * that only a registered back end drew, unless it is the surface its
 * present_sync writes back. */
#define SUBCH_IMAGE_BLIT    2u
#define SUBCH_SURFACES_2D   3u
#define NV062_SET_COLOR_FORMAT      0x0300
#define NV062_SET_PITCH             0x0304
#define NV062_SET_OFFSET_SOURCE     0x0308
#define NV062_SET_OFFSET_DESTIN     0x030C
#define NV09F_SET_OPERATION         0x02FC
#define NV09F_CONTROL_POINT_IN      0x0300
#define NV09F_CONTROL_POINT_OUT     0x0304
#define NV09F_SIZE                  0x0308
#define NV09F_OPERATION_SRCCOPY     3u

static struct {
    uint32_t format, pitch, src, dst;       /* NV_CONTEXT_SURFACES_2D */
    uint32_t op, in, out;                   /* NV_IMAGE_BLIT */
} s_blit = { 0, 0, 0, 0, NV09F_OPERATION_SRCCOPY, 0, 0 };

/* Bytes per pixel of a SET_COLOR_FORMAT; 0 for one that is not known. */
static uint32_t blit_bpp(uint32_t format)
{
    if (format == 0x01)
        return 1;                           /* Y8 */
    if (format >= 0x02 && format <= 0x04)
        return 2;                           /* X1R5G5B5, R5G6B5 */
    if (format >= 0x05 && format <= 0x0B)
        return 4;                           /* X8R8G8B8, A8R8G8B8, Y32 */
    return 0;
}

/* The guest address of a surface's pixel `at` (y << 16 | x), or 0 when the
 * rectangle from there is not all guest memory the GPU may use. */
static uint32_t blit_rect(uint32_t offset, uint32_t pitch, uint32_t at, uint32_t bpp,
                          uint32_t w, uint32_t h)
{
    uint64_t first = (uint64_t)(at >> 16) * pitch + (uint64_t)(at & 0xFFFF) * bpp;
    uint64_t bytes = (uint64_t)(h - 1) * pitch + (uint64_t)w * bpp;
    uint32_t base = dma_resolve(offset);

    if (!offset || first + bytes > XBOX_CONTIG_SIZE
        || surface_hits_image(base, (uint32_t)(first + bytes)))
        return 0;
    return base + (uint32_t)first;
}

static int image_blit(uint32_t size)
{
    uint8_t *mem = (uint8_t *)xbox_GetMemoryOffset();
    uint32_t w = size & 0xFFFF, h = size >> 16, bpp = blit_bpp(s_blit.format);
    uint32_t src_pitch = s_blit.pitch & 0xFFFF, dst_pitch = s_blit.pitch >> 16;
    uint32_t src, dst, y;

    if (!w || !h)
        return 1;
    if (!bpp || s_blit.op != NV09F_OPERATION_SRCCOPY)
        return 0;
    src = blit_rect(s_blit.src, src_pitch, s_blit.in, bpp, w, h);
    dst = blit_rect(s_blit.dst, dst_pitch, s_blit.out, bpp, w, h);
    if (!src || !dst)
        return 0;
    if (s_backend_present_sync)
        s_backend_present_sync();
    /* Down the rows, or up them when the destination starts inside the source
     * and a row would be overwritten before it is read. */
    for (y = 0; y < h; y++) {
        uint32_t r = dst > src ? h - 1 - y : y;
        memmove(mem + dst + (size_t)r * dst_pitch, mem + src + (size_t)r * src_pitch, (size_t)w * bpp);
    }
    return 1;
}

static int image_blit_on(void)
{
    static int on = -1;

    if (on < 0) {
        const char *e = getenv("RECOMP_IMAGE_BLIT");
        on = e && e[0] && e[0] != '0';
    }
    return on;
}

/* A method of the 2D engine; 0 when it is not one that is modelled. */
static int blit_method(uint32_t subch, uint32_t method, uint32_t param)
{
    if (!image_blit_on())
        return 0;
    if (subch == SUBCH_SURFACES_2D) {
        switch (method) {
        case NV062_SET_COLOR_FORMAT:  s_blit.format = param; return 1;
        case NV062_SET_PITCH:         s_blit.pitch = param;  return 1;
        case NV062_SET_OFFSET_SOURCE: s_blit.src = param;    return 1;
        case NV062_SET_OFFSET_DESTIN: s_blit.dst = param;    return 1;
        default: return 0;
        }
    }
    if (subch == SUBCH_IMAGE_BLIT) {
        switch (method) {
        case NV09F_SET_OPERATION:     s_blit.op = param;     return 1;
        case NV09F_CONTROL_POINT_IN:  s_blit.in = param;     return 1;
        case NV09F_CONTROL_POINT_OUT: s_blit.out = param;    return 1;
        case NV09F_SIZE:              return image_blit(param);
        default: return 0;
        }
    }
    return 0;
}

void nv2a_pb_exec_method(uint32_t subch, uint32_t method, uint32_t param)
{
    /* BACK_END_WRITE_SEMAPHORE_RELEASE. The title's pointer already names the
     * semaphore word; SET_SEMAPHORE_OFFSET is not added (one title left it
     * at 0xFF000000 at times, which put the write outside guest memory). */
    if (subch == 0 && method == 0x1D70) {
        uint32_t va = s_sem_va ? s_sem_va : xbox_D3dSemaphoreVa();
        if (va) {
            uint8_t *mem = (uint8_t *)xbox_GetMemoryOffset();
            nv2a_pb_exec_walk_end();        /* reports before it come before it */
            *(volatile uint32_t *)(mem + va) = param;
            return;
        }
    }
    if (subch == 0 && method == 0x1D70) {
        uint32_t va = d3d_sem_va();
        if (va) {
            uint8_t *mem = (uint8_t *)xbox_GetMemoryOffset();
            *(volatile uint32_t *)(mem + va) = param;
            return;
        }
    }
    if (!s_exec_inited) {
        s_exec_inited = 1;
        s_gpu.aa_sx = s_gpu.aa_sy = 1.0f;
        /* Stencil state as the hardware resets it: GL_ALWAYS, masks 0xFF,
         * GL_KEEP, until the title says otherwise. */
        s_reg[0x0364 / 4] = 0x207u;                            /* FUNC */
        s_reg[0x0360 / 4] = s_reg[0x036C / 4] = 0xFFu;         /* MASK, FUNC_MASK */
        s_reg[0x0370 / 4] = s_reg[0x0374 / 4] = s_reg[0x0378 / 4] = 0x1E00u;
        s_gpu.color_mask = 0x01010101u;           /* all channels, as reset */
        {
            int i;
            for (i = 0; i < NV_VERTEX_ATTRS; i++)
                s_gpu.imm_attr[i][3] = 1.0f;
        }
        s_gpu.min_x = s_gpu.min_y = 1e30f;
        s_gpu.max_x = s_gpu.max_y = -1e30f;
    }
    /* The 3D class's register file. A SET_POINT_SIZE that does not fit the
     * hardware's nine bits changes nothing. */
    if (subch == 0 && ((method & 0x1FFCu) != 0x043C || param <= 0x1FF))
        s_reg[(method & 0x1FFCu) / 4] = param;
    /* Bring-up: the first parameters each surface method carries. A wrong
     * pitch or clip is indistinguishable from a method never arriving unless
     * the values are visible. */
    if (exec_verbose()) {
        static int shown[8];
        int slot = -1;
        switch (method) {
        case NV097_SET_SURFACE_CLIP_HORIZONTAL: slot = 0; break;
        case NV097_SET_SURFACE_CLIP_VERTICAL:   slot = 1; break;
        case NV097_SET_SURFACE_FORMAT:          slot = 2; break;
        case NV097_SET_SURFACE_PITCH:           slot = 3; break;
        case NV097_SET_SURFACE_COLOR_OFFSET:    slot = 4; break;
        case NV097_SET_COLOR_CLEAR_VALUE:       slot = 5; break;
        case NV097_CLEAR_SURFACE:               slot = 6; break;
        default: break;
        }
        if (slot >= 0 && shown[slot]++ < 4)
            fprintf(stderr, "  [GPU] subch %u method 0x%04X param 0x%08X\n",
                    subch, method, param);
    }

    if (s_ftrace == 2) {
        /* RECOMP_FRAME_TRACE_METHODS: every method of the traced frame,
         * less the bulk (vertex data, program and constant uploads). */
        static int all = -1;
        if (all < 0)
            all = xbox_EnvOn("RECOMP_FRAME_TRACE_METHODS");
        if (all && !(method >= 0x1800 && method < 0x1A00)
            && !(method >= 0x0B00 && method < 0x0C00))
            fprintf(stderr, "[FTRACE]   m %u:%04X = %08X%c", subch, method,
                    param, 10);
    }
    if (subch == 0 && method >= NV_TEX_FIRST && method <= NV_TEX_LAST) {
        tex_stage_method(method, param);
        return;
    }
    /* XDK D3D's KickOff (found in a title's statically linked D3D, which
     * reads it back; see d3d8ltcg-device-context.md) ends every kick with
     * method 0x0310 on subchannel 5:
     *
     *     ((pushbuffer_address * 8 | (fence & 0x1F)) << 2) | (wrap & 3)
     *
     * The GPU latches it into PGRAPH 0x400B10, and D3D waits there for the
     * kick's fence bits. Unmodelled, 0x400B10 read 0 and the wait ended only
     * when the semaphore happened to be a multiple of 32. (DMA_GET, which D3D
     * reads next, is published by the walk itself; see nv2a_pb_scan.c. The
     * marker's own address is behind the executor's read position, so it is
     * not used for that.)
     *
     * D3D compares the latch's fence bits with the semaphore, so the two have
     * to tell the same story. When a back end names the semaphore the
     * executor writes it from the title's own releases, and the marker agrees
     * with it. A project that mirrors the title's fence instead (the runtime
     * writes "everything submitted is consumed" into the word,
     * xbox_Nv2aMirrorFence) holds D3D's own submitted counter there, which
     * the marker's fence bits do not match, and D3D's wait then lasts for
     * ever: the title froze at the first screen whose walk was long enough to
     * enter it. So for a mirrored fence the latch carries the mirror's fence
     * bits and the marker's address, which is what a GPU that had consumed
     * everything would report. */
    if (method == 0x0310 && subch == 5 && nv2a_pb_dma_walk()) {
        volatile uint32_t *r = xbox_Nv2aRegPtr(0x400B10);

        if (!r)
            return;
        if (!s_sem_va && !s_d3d_fill) {
            uint32_t va = xbox_Nv2aFenceWordVa();

            if (va) {
                uint32_t sem = *(volatile uint32_t *)
                               ((uint8_t *)xbox_GetMemoryOffset() + va);
                param = (param & ~0x7Cu) | ((sem & 0x1Fu) << 2);
            }
        } else if (s_d3d_fill) {
            uint32_t sem_va = s_sem_va ? s_sem_va : d3d_sem_va();

            if (!sem_va)
                sem_va = xbox_Nv2aFenceWordVa();
            if (sem_va) {
                uint32_t sem = *(volatile uint32_t *)
                               ((uint8_t *)xbox_GetMemoryOffset() + sem_va);
                param = (param & ~0x7Cu) | ((sem & 0x1Fu) << 2);
            }
        }
        *r = param;
        return;
    }
    /* RECOMP_D3D_CAUGHT_UP_FILL=1: update the latch under every walker, so a
     * segment scan cannot leave 0x400B10 at zero and trap D3D's wait when the
     * semaphore's low five bits are non-zero. The opt-in switch keeps this off
     * the default path used by games that did not ask for it. */
    if (s_d3d_fill && method == 0x0310 && subch == 5) {
        volatile uint32_t *r = xbox_Nv2aRegPtr(0x400B10);
        uint32_t sem_va;

        if (!r)
            return;
        sem_va = s_sem_va ? s_sem_va : d3d_sem_va();
        if (!sem_va)
            sem_va = xbox_Nv2aFenceWordVa();
        if (sem_va) {
            uint32_t sem = *(volatile uint32_t *)
                           ((uint8_t *)xbox_GetMemoryOffset() + sem_va);
            param = (param & ~0x7Cu) | ((sem & 0x1Fu) << 2);
        }
        *r = param;
        return;
    }
    if (subch != 0) {                      /* 3D class lives on subchannel 0 */
        if (!blit_method(subch, method, param))
            note_unhandled(method, param);
        return;
    }
    switch (method) {
    case NV097_SET_SURFACE_CLIP_HORIZONTAL:
        s_gpu.clip_raw_h = param;
        surface_apply_clip();
        break;
    case NV097_SET_SURFACE_CLIP_VERTICAL:
        s_gpu.clip_raw_v = param;
        surface_apply_clip();
        break;
    case NV097_SET_SURFACE_FORMAT:
        s_gpu.format = param;
        surface_apply_clip();
        break;
    case 0x1D98:                       /* SET_CLEAR_RECT_HORIZONTAL */
        s_gpu.clear_rect_h = param;
        s_gpu.clear_rect_set |= 1;
        break;
    case 0x1D9C:                       /* SET_CLEAR_RECT_VERTICAL */
        s_gpu.clear_rect_v = param;
        s_gpu.clear_rect_set |= 2;
        break;
    case NV097_SET_SURFACE_PITCH:
        s_gpu.pitch = param & 0xFFFF;      /* colour pitch; zeta is the top half */
        break;
    case NV097_SET_SURFACE_COLOR_OFFSET:
        if (s_ftrace == 2)
            fprintf(stderr, "[FTRACE] color offset -> %08X%c", param, 10);
        s_gpu.color_offset = param;
        break;
    case NV097_SET_COLOR_CLEAR_VALUE:
        s_gpu.clear_color = param;
        break;
    case 0x0380:                                  /* SET_LINE_WIDTH */
        if (param <= NV2A_LINE_WIDTH_MAX)
            s_line_width = param;
        break;
    case NV097_SET_BLEND_ENABLE:
        s_gpu.blend_enable = param;
        break;
    case NV097_SET_BLEND_EQUATION:
        s_gpu.blend_equation = param;
        break;
    case 0x0358:                                  /* SET_COLOR_MASK */
        s_gpu.color_mask = param;
        break;

    /* Register combiners. */
    case 0x0288: s_gpu.rc.final0 = param; break;  /* SPECULAR_FOG_CW0 */
    case 0x028C: s_gpu.rc.final1 = param; break;  /* SPECULAR_FOG_CW1 */
    case 0x1E20: s_gpu.rc.final_c0 = param; break;/* SPECULAR_FOG_FACTOR */
    case 0x1E24: s_gpu.rc.final_c1 = param; break;
    case 0x1E60:                                  /* COMBINER_CONTROL */
        s_gpu.rc.control = param;
        s_gpu.rc_seen = 1;
        break;
    case 0x1E70: s_gpu.rc.stage_program = param; break;
    case 0x1E78: s_gpu.rc.other_stage_input = param; break;   /* SHADER_OTHER_STAGE_INPUT */
    case 0x17F8: s_gpu.rc.clip_plane_mode = param; break;

    /* Alpha test and fog. */
    case 0x0300: s_gpu.alpha_test = param; break;
    case 0x033C: s_gpu.alpha_func = param; break;
    case 0x0340: s_gpu.alpha_ref = param; break;
    case 0x02A4: s_gpu.fog_enable = param; break;
    case 0x02A8: s_gpu.fog_color = param; break;  /* R in bits 0-7 */
    case 0x029C: s_gpu.fog_mode = param; break;
    case 0x09C0: memcpy(&s_gpu.fog_param[0], &param, 4); break;
    case 0x09C4: memcpy(&s_gpu.fog_param[1], &param, 4); break;
    case 0x17C8:                                  /* CLEAR_REPORT_VALUE */
        if (s_zp_n)
            zpass_push(ZP_CLEAR, 0, 0);
        else
            s_gpu.zpass_count = 0;
        break;
    case 0x17CC:                                  /* SET_ZPASS_PIXEL_COUNT_ENABLE */
        s_gpu.zpass_enable = param;
        break;
    case 0x17D0: {                                /* GET_REPORT */
        /* The GPU's answer to a visibility test: 16 bytes at the report
         * DMA offset -- a timestamp, the pixel count, and 0 for "done".
         * Never written, a title polling it (D3D's GetVisibilityTestResult
         * starts the slot at 0xFFFFFFFF) sees every test incomplete. Burnout
         * 3 culls its world with these, so the race's main view drew only
         * the sky while the cube-map passes, which do not test, drew it all.
         * The report DMA object starts at physical 0 here, as D3D sets it. */
        uint32_t at = dma_resolve(param & 0x00FFFFFFu);
        uint64_t stamp = (uint64_t)s_gpu.reports++ * 1000u;
        if (s_zp_n)
            zpass_push(ZP_REPORT, at, stamp);
        else
            zpass_write(at, stamp);
        break;
    }
    case NV097_SET_BLEND_COLOR:
        s_gpu.blend_color = param;
        break;
    case NV097_SET_BLEND_FUNC_SFACTOR:
        s_gpu.blend_sfactor = param;
        break;
    case NV097_SET_BLEND_FUNC_DFACTOR:
        s_gpu.blend_dfactor = param;
        break;
    case NV097_CLEAR_SURFACE: {
        uint64_t ns = xbox_HostNowNs();
        if (s_ftrace == 2)
            fprintf(stderr, "[FTRACE] clear %X surf %08X %ux%u colour %08X%c",
                    param, s_gpu.color_offset, s_gpu.clip_w, s_gpu.clip_h,
                    s_gpu.clear_color, 10);
        if ((param & 0x02) && cpu_stencil())
            stencil_clear();
        clear_surface(param);
        if ((param & 0x01) && zbuf_clear_rect())
            param &= ~0x01u;
        if (param & 0x01)                         /* Z */
            zbuf_clear();
        s_gpu_time.clear += xbox_HostNowNs() - ns;
        break;
    }

    case NV097_SET_BEGIN_END:
        if (param) {
            s_gpu.prim = param;
            s_gpu.idx_count = 0;
            s_gpu.inline_count = 0;
            s_gpu.imm_count = 0;
        } else {
            /* Three ways a batch can have arrived, and only one is in use at
             * a time: vertices completed by SET_VERTEX4F, a payload written
             * with INLINE_ARRAY, or indices into the title's own arrays. */
            if (s_gpu.imm_count)
                draw_immediate();
            else if (s_gpu.inline_count)
                draw_inline_array();
            else
                draw_primitive();
            s_gpu.prim = 0;
            s_gpu.inline_count = 0;
            s_gpu.imm_count = 0;
        }
        break;

    case NV097_INLINE_ARRAY:
        /* Vertex data, not a pointer to it. Buffered rather than decoded here
         * because the format is only fully known at END. */
        if (s_gpu.prim && s_gpu.inline_count < NV_MAX_INLINE)
            s_gpu.inline_buf[s_gpu.inline_count++] = param;
        break;

    case NV097_DRAW_ARRAYS: {
        /* The method this title actually draws with, and the reason the
         * executor reported zero draws while geometry was being submitted the
         * whole time: BEGIN_END arrived, END arrived, and in between came a
         * run description rather than the index list the draw path wanted, so
         * every batch ended with idx_count == 0 and was dropped in silence.
         *
         * Expanded into indices because that is what the rasteriser consumes,
         * and an implicit run is just the indices start..start+count-1. */
        uint32_t start = param & 0x00FFFFFFu;
        uint32_t count = ((param >> 24) & 0xFFu) + 1u;
        uint32_t i;

        if (!s_gpu.prim)
            break;
        for (i = 0; i < count && s_gpu.idx_count < NV_MAX_INDICES; i++)
            s_gpu.idx[s_gpu.idx_count++] = start + i;
        break;
    }

    case NV097_ARRAY_ELEMENT16:
        /* Two 16-bit indices per parameter word. */
        if (s_gpu.prim && s_gpu.idx_count + 2 <= NV_MAX_INDICES) {
            s_gpu.idx[s_gpu.idx_count++] = (uint16_t)(param & 0xFFFF);
            s_gpu.idx[s_gpu.idx_count++] = (uint16_t)(param >> 16);
        }
        break;

    case 0x1808:                            /* ARRAY_ELEMENT32: one index */
        if (s_gpu.prim && s_gpu.idx_count < NV_MAX_INDICES)
            s_gpu.idx[s_gpu.idx_count++] = param;
        break;
    case NV097_NO_OPERATION:
        /* Non-zero, it is one of D3D's software methods, which the GPU traps
         * to D3D's interrupt handler on the console. Only the swap's interval
         * matters here (nv2a_flip_hold.h); the rest stays a no-op.
         *
         * With RECOMP_PGRAPH_TRAP=1 the GPU traps it as the console does:
         * the method and value are latched, the graphics interrupt raised,
         * and this thread stops until the title's handler acknowledges.
         * XDK 3925 needs it: its flips are queued by that handler. */
        if (param && xbox_Nv2aPgraphRaise((subch << 16) | method, param))
            xbox_Nv2aPgraphWaitAck(100);
        if (!nv2a_pb_exec_flip_pacing()) {
            if (!imm_vertex_method(method, param))
                note_unhandled(method, param);   /* as before the hold */
            break;
        }
        if (param)
            xbox_FlipHoldSwap(&s_flip_hold, param);
        return;

    case NV097_SET_FLIP_READ:
        if (s_ftrace == 2)
            fprintf(stderr, "[FTRACE] P_READ %u%c", param, 10);
        s_gpu.flip_read = param;
        return;

    case NV097_SET_FLIP_WRITE:
        if (s_ftrace == 2)
            fprintf(stderr, "[FTRACE] P_WRITE %u%c", param, 10);
        s_gpu.flip_write = param;
        return;

    case NV097_SET_FLIP_MODULO:
        s_gpu.flip_modulo = param;
        return;

    case NV097_FLIP_INCREMENT_WRITE:
        s_gpu.flip_write = s_gpu.flip_modulo
                         ? (s_gpu.flip_write + 1) % s_gpu.flip_modulo
                         : s_gpu.flip_write + 1;
        s_gpu.flips++;
        frame_time_flip(xbox_HostNowNs());
        frame_trace_flip();
        return;

    case NV097_FLIP_STALL: {
        /* The flip is measured from the vblank the title swapped in (the
         * walk's start, s_walk_vbl); the hold's clock starts here, before
         * the present below: a vsynced present can hold this thread for a
         * host frame, and that time counts against the hold. */
        uint64_t stall_ns = xbox_HostNowNs();
        int clock_ok;
        uint32_t stall_vbl;
        (void)flip_clock(stall_ns, &clock_ok);
        stall_vbl = s_walk_vbl;
        if (s_ftrace == 2)
            fprintf(stderr, "[FTRACE] FLIP_STALL presenting %08X (color now %08X)%c",
                    s_gpu.drawn_offset, s_gpu.color_offset, 10);
        /* The stall ends when the buffer being read is the one just finished.
         * There is no scanout here to wait for, so that is now; when the
         * title may go on is the flip hold's (below). */
        s_gpu.flip_read = s_gpu.flip_write;
        /* And this is a completed swap, which is what a title's own swap
         * counter counts -- see xbox_Nv2aFrameCounterFlip. */
        xbox_Nv2aFrameCounterFlip();
        if (s_backend_present_sync)
            s_backend_present_sync();
        /* Hand the window a copy of the frame just finished.
         *
         * The buffer the title has finished is the one the last batch drew
         * into, which is what drawn_offset holds and why it exists: by the
         * flip, color_offset has already moved to the next buffer. Copying
         * here, rather than letting the window read guest memory on its own
         * clock, is what stops it showing a surface the rasteriser is still
         * writing. */
        {
            extern void xbox_FramebufferWindowFrameStats(uint32_t);
            static uint32_t draws_at_flip, verts_at_flip;
            xbox_FramebufferWindowFrameStats(s_gpu.draws - draws_at_flip);
            nv2a_frame_draws_note(xbox_HostNowNs(), s_gpu.draws - draws_at_flip,
                                  s_gpu.verts - verts_at_flip);
            draws_at_flip = s_gpu.draws;
            verts_at_flip = s_gpu.verts;
        }
        if (s_gpu.pitch) {
            extern void xbox_FramebufferWindowPresent(uint32_t, uint32_t);
            uint32_t done = s_gpu.drawn_offset ? s_gpu.drawn_offset
                                               : s_gpu.color_offset;
            uint32_t pitch = s_gpu.drawn_offset ? s_gpu.drawn_pitch
                                                : s_gpu.pitch;
            if (done) {
                xbox_FramebufferWindowSet(dma_resolve(done), pitch);
                xbox_FramebufferWindowSetAA(s_gpu.aa_sy > 1.5f ? 2 : 1);
                xbox_FramebufferWindowPresent(dma_resolve(done), pitch);
            }
        }
        {
            /* RECOMP_FB_DUMP_FLIPS: dump every presented frame, not one per
             * report -- a consecutive sequence, which is what a headless
             * recording (frames -> ffmpeg) needs. "1" dumps from boot; any
             * other value names a file, and frames are dumped while it
             * exists, so a capture can start mid-game without writing
             * gigabytes of menus first. */
            static const char *spec = (const char *)-1;
            if (spec == (const char *)-1)
                spec = getenv("RECOMP_FB_DUMP_FLIPS");
            if (spec) {
                int on = strcmp(spec, "1") == 0;
                if (!on) {
                    FILE *f = fopen(spec, "rb");
                    if (f) { fclose(f); on = 1; }
                }
                s_flip_dumping = on;
                if (on)
                    dump_surface_bmp();
            }
        }
        s_gpu.drawn_stale = 1;
        nv2a_pb_exec_walk_end();
        if (s_backend && s_backend->flip)
            s_backend->flip();
        s_gpu_time.flip += xbox_HostNowNs() - stall_ns;

        if (exec_verbose()) {
            static unsigned n;
            if (n++ < 8) {
                fprintf(stderr, "  [GPU] flip %u: read=%u write=%u\n",
                        s_gpu.flips, s_gpu.flip_read, s_gpu.flip_write);
                fflush(stderr);
            }
        }
        /* Arm the hold. Not inside a pushbuffer CALL: the subroutine's
         * return lives in this walk alone, so the hold could not resume
         * there; that flip completes at once and still sets the count the
         * next one is measured from. The swap above (frame counter,
         * present) is counted now, when the hold is armed, not at its
         * release: what the title waits on is GET and the PFB flush, and
         * a title polling its swap counter sees the flip up to a vblank
         * early. */
        if (nv2a_pb_exec_flip_pacing()) {
            extern int nv2a_pb_scan_in_call(void);
            xbox_FlipHoldStall(&s_flip_hold, stall_vbl, stall_ns,
                               clock_ok && !nv2a_pb_scan_in_call());
        }
        return;
    }

    /* Vertex programs and their constants: forwarded as they arrive. */
    case 0x1E94:                                  /* TRANSFORM_EXECUTION_MODE */
        s_gpu.xf_mode = param;
        break;
    case 0x1E98:                                  /* _PROGRAM_CXT_WRITE_EN */
        nv2a_vsh_set_cxt_write(param);
        break;
    case 0x1E9C:                                  /* _PROGRAM_LOAD */
        nv2a_vsh_set_load_slot(param);
        break;
    case 0x1EA0:                                  /* _PROGRAM_START */
        nv2a_vsh_set_start_slot(param);
        break;
    case 0x1EA4:                                  /* _CONSTANT_LOAD */
        nv2a_vsh_set_constant_load(param);
        break;

    /* Fixed-function transform: the composite matrix, 16 floats. The viewport
     * offset arrives in the constant file, above. */
    case 0x0680: case 0x0684: case 0x0688: case 0x068C:
    case 0x0690: case 0x0694: case 0x0698: case 0x069C:
    case 0x06A0: case 0x06A4: case 0x06A8: case 0x06AC:
    case 0x06B0: case 0x06B4: case 0x06B8: case 0x06BC:
        memcpy(&s_gpu.composite[(method - 0x0680) / 4], &param, 4);
        s_gpu.composite_set = 1;
        break;

    /* Depth. */
    case 0x030C: s_gpu.depth_test = param; break; /* DEPTH_TEST_ENABLE */
    case 0x0354: s_gpu.depth_func = param; break; /* DEPTH_FUNC */
    case 0x035C: s_gpu.depth_mask = param; break; /* DEPTH_MASK */
    case 0x0214: s_gpu.zeta_offset = param; break;/* SURFACE_ZETA_OFFSET */
    case 0x1D8C: {                        /* ZSTENCIL_CLEAR_VALUE */
        /* Latched in PGRAPH 0x401A88, where XDK 3925's software-method
         * handler reads the address of the buffer to flip to. */
        volatile uint32_t *r = xbox_Nv2aRegPtr(0x401A88);
        s_gpu.zstencil_clear = param;
        if (r)
            *r = param;
        break;
    }

    default:
        if (method >= 0x0260 && method < 0x0280) {         /* ALPHA_ICW(i) */
            s_gpu.rc.alpha_icw[(method - 0x0260) / 4] = param;
            break;
        }
        if (method >= 0x0AC0 && method < 0x0AE0) {         /* COLOR_ICW(i) */
            s_gpu.rc.color_icw[(method - 0x0AC0) / 4] = param;
            break;
        }
        if (method >= 0x1E40 && method < 0x1E60) {         /* COLOR_OCW(i) */
            s_gpu.rc.color_ocw[(method - 0x1E40) / 4] = param;
            break;
        }
        if (method >= 0x0AA0 && method < 0x0AC0) {         /* ALPHA_OCW(i) */
            s_gpu.rc.alpha_ocw[(method - 0x0AA0) / 4] = param;
            break;
        }
        if (method >= 0x0A60 && method < 0x0A80) {         /* FACTOR0(i) */
            s_gpu.rc.factor0[(method - 0x0A60) / 4] = param;
            break;
        }
        if (method >= 0x0A80 && method < 0x0AA0) {         /* FACTOR1(i) */
            s_gpu.rc.factor1[(method - 0x0A80) / 4] = param;
            break;
        }
        /* SET_VIEWPORT_OFFSET / _SCALE. The GPU keeps these in the constant
         * file, at c[59] and c[58] -- exactly where the D3D epilogue reads
         * them -- so they are constants that happen to arrive by method.
         * Dropped, every vertex program put its whole batch at the origin:
         * no 3D anywhere, and a black car on the garage screen. */
        if (method >= 0x0A20 && method < 0x0A30) {
            nv2a_vsh_constant_component(59, (method - 0x0A20) / 4, param);
            break;
        }
        if (method >= 0x0AF0 && method < 0x0B00) {
            nv2a_vsh_constant_component(58, (method - 0x0AF0) / 4, param);
            break;
        }
        /* The rest of the transform context that shares the constant file:
         * SET_FOG_PLANE is c[57] and SET_EYE_POSITION c[56]. Vertex programs
         * read them like any constant -- SSX 3's shadow-caster program takes
         * its colour from c[57] -- and dropped, they read whatever an earlier
         * constant upload left there: half its shadow maps came out opaque. */
        if (method >= 0x09D0 && method < 0x09E0) {         /* SET_FOG_PLANE */
            nv2a_vsh_constant_component(57, (method - 0x09D0) / 4, param);
            break;
        }
        if (method >= 0x0A50 && method < 0x0A60) {         /* SET_EYE_POSITION */
            nv2a_vsh_constant_component(56, (method - 0x0A50) / 4, param);
            break;
        }
        if (method >= 0x0B00 && method < 0x0B80) {    /* TRANSFORM_PROGRAM(i) */
            nv2a_vsh_program_word(param);
            break;
        }
        if (method >= 0x0B80 && method < 0x0C00) {    /* TRANSFORM_CONSTANT(i) */
            nv2a_vsh_constant_word(param);
            break;
        }
        if (method >= NV_TEX_FIRST && method <= NV_TEX_LAST)
            record_tex_reg(method, param);
        if (method >= NV097_SET_VERTEX_DATA_ARRAY_OFFSET
                && method < NV097_SET_VERTEX_DATA_ARRAY_OFFSET + NV_VERTEX_ATTRS * 4) {
            /* Resolved here, once, so every consumer -- the rasteriser's
             * attribute reads and the diagnostics alike -- sees the same
             * address. A vertex array offset is a DMA-object offset exactly
             * like a surface offset: physical, and addressable only through
             * the window when it names contiguous memory. */
            s_gpu.attr[(method - NV097_SET_VERTEX_DATA_ARRAY_OFFSET) / 4].offset =
                dma_resolve(param);
        } else if (method >= NV097_SET_VERTEX_DATA_ARRAY_FORMAT
                && method < NV097_SET_VERTEX_DATA_ARRAY_FORMAT + NV_VERTEX_ATTRS * 4) {
            VertexAttr *a = &s_gpu.attr[(method - NV097_SET_VERTEX_DATA_ARRAY_FORMAT) / 4];
            a->type   =  param        & 0x0F;
            a->size   = (param >> 4)  & 0x0F;
            if (a->size == 7)                   /* SIZE_3W */
                a->size = 3;
            a->stride = (param >> 8)  & 0xFF;
        } else if (!imm_vertex_method(method, param)) {
            note_unhandled(method, param);
        }
        break;
    }
}

/* Find where the title actually wrote its quad.
 *
 * The GPU is pointed at a buffer that stays zero, which says the data went
 * somewhere else -- and the only way to find somewhere else is to look for the
 * data. A screen-space quad for a 640x480 target contains 640.0f and 480.0f as
 * floats, which is a distinctive enough pair to search guest RAM for. Whatever
 * address that turns up is where the title's writes are landing, and the
 * difference from the programmed offset is the bug. */
static void find_quad_vertices(void)
{
    const uint32_t W = 0x44200000u;   /* 640.0f */
    const uint32_t H = 0x43F00000u;   /* 480.0f */
    const uint32_t *ram = (const uint32_t *)xbox_GetMemoryOffset();
    uint32_t i, hits = 0;

    fprintf(stderr, "[GPU] searching guest RAM for 640.0f/480.0f pairs...\n");
    for (i = 0x1000 / 4; i < (0x04000000u / 4) - 8 && hits < 12; i++) {
        if (ram[i] != W && ram[i] != H)
            continue;
        /* Both values within a few words of each other: a lone 640.0f is
         * common, the pair much less so. */
        {
            int has_w = 0, has_h = 0;
            uint32_t k;
            for (k = 0; k < 8; k++) {
                if (ram[i + k] == W) has_w = 1;
                if (ram[i + k] == H) has_h = 1;
            }
            if (!has_w || !has_h)
                continue;
        }
        hits++;
        fprintf(stderr, "  [GPU]   0x%08X:", i * 4);
        {
            uint32_t k;
            for (k = 0; k < 8; k++)
                fprintf(stderr, " %08X", ram[i + k]);
        }
        fprintf(stderr, "\n");
        i += 8;
    }
    if (!hits)
        fprintf(stderr, "  [GPU]   none found -- the quad is not in RAM in"
                        " that form\n");
    fflush(stderr);
}

/* Locate NaN-filled transform matrices in guest RAM.
 *
 * A matrix arriving as NaN says the maths went wrong somewhere upstream, and
 * the only way to find where is to find the matrix and watch who writes it.
 * Three consecutive real-indefinite values is a distinctive enough signature:
 * ordinary data does not contain runs of 0xFFC00000. */
static void find_nan_matrices(void)
{
    const uint32_t NAN_NEG = 0xFFC00000u;
    const uint32_t *ram = (const uint32_t *)xbox_GetMemoryOffset();
    uint32_t i, hits = 0;

    fprintf(stderr, "[GPU] searching guest RAM for NaN matrices...\n");
    for (i = 0x1000 / 4; i < (0x04000000u / 4) - 20 && hits < 10; i++) {
        if (ram[i] != NAN_NEG || ram[i + 1] != NAN_NEG || ram[i + 2] != NAN_NEG)
            continue;
        hits++;
        fprintf(stderr, "  [GPU]   0x%08X:", i * 4);
        {
            uint32_t k;
            for (k = 0; k < 16; k++)
                fprintf(stderr, " %08X", ram[i + k]);
        }
        fprintf(stderr, "\n");
        i += 16;
    }
    if (!hits)
        fprintf(stderr, "  [GPU]   none in RAM -- the NaNs are computed into"
                        " registers, not stored\n");
    fflush(stderr);
}

/* Print guest dwords named by RECOMP_PEEK, as hex and as float.
 *
 * Chasing a value backwards means reading it, and a value that is only wrong
 * for one frame in a thousand cannot be caught by stopping. Both
 * interpretations are printed because the question is usually "is this a
 * pointer or a number", and guessing wrong costs a run. */
static void peek_addresses(void)
{
    const char *spec = getenv("RECOMP_PEEK");
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    char buf[256];
    char *tok, *ctx = NULL;

    if (!spec)
        return;
    strncpy(buf, spec, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;
    for (tok = strtok_s(buf, ",", &ctx); tok; tok = strtok_s(NULL, ",", &ctx)) {
        uint32_t va = (uint32_t)strtoul(tok, NULL, 0);
        uint32_t v;
        float f;
        /* RAM, or contiguous memory: GPU semaphores and pushbuffers live
         * there, and they are what a stalled wait is usually reading. */
        if (va < 0x1000u || (va >= 0x04000000u && (va < XBOX_CONTIG_BASE
                || va > XBOX_CONTIG_BASE + XBOX_CONTIG_SIZE - 4u)))
            continue;
        v = *(const uint32_t *)(mem + va);
        memcpy(&f, &v, 4);
        fprintf(stderr, "  [PEEK] 0x%08X = %08X  (%g)\n", va, v, f);
    }
    fflush(stderr);
}

/* Walk a pointer chain and print every step.
 *
 * RECOMP_PEEK_CHAIN="0x1315A8,8,0x10,0" starts at that address, and for each
 * offset dereferences the current pointer and adds it. Following a chain by
 * hand costs one run per level; this costs one run for the whole chain, and
 * prints where it goes wrong when a level is null.
 */
static void peek_chain(void)
{
    const char *spec = getenv("RECOMP_PEEK_CHAIN");
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    char buf[256], *tok, *ctx = NULL;
    uint32_t cur = 0;
    int step = 0;

    if (!spec)
        return;
    strncpy(buf, spec, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;

    for (tok = strtok_s(buf, ",", &ctx); tok; tok = strtok_s(NULL, ",", &ctx)) {
        uint32_t off = (uint32_t)strtoul(tok, NULL, 0);
        if (step == 0) {
            cur = off;
            fprintf(stderr, "  [CHAIN] start 0x%08X\n", cur);
        } else {
            if (cur < 0x1000u || cur + 4 >= 0x04000000u) {
                fprintf(stderr, "  [CHAIN] step %d: 0x%08X is not a guest"
                                " pointer -- chain ends\n", step, cur);
                return;
            }
            cur = *(const uint32_t *)(mem + cur) + off;
            fprintf(stderr, "  [CHAIN] step %d: deref +0x%X -> 0x%08X\n",
                    step, off, cur);
        }
        step++;
    }
    if (cur >= 0x1000u && cur + 4 < 0x04000000u)
        fprintf(stderr, "  [CHAIN] final value at 0x%08X = 0x%08X\n",
                cur, *(const uint32_t *)(mem + cur));
    fflush(stderr);
}

void nv2a_pb_exec_report(void)
{
    report_begin();
    peek_addresses();
    peek_chain();
    if (xbox_EnvOn("RECOMP_FIND_NAN")) {
        /* Every report, not once: the matrix is fine early on and only turns
         * to NaN later, so a single scan at startup finds nothing and says
         * nothing. */
        find_nan_matrices();
    }
    if (xbox_EnvOn("RECOMP_FIND_QUAD")) {
        static int done;
        if (!done) { done = 1; find_quad_vertices(); }
    }
    int i, j;

    {
        /* Frames per second of host time, from flips between reports. Not
         * clock(): outside Windows that is the CPU time of every thread. */
        static uint32_t last_flips;
        static uint64_t last_ns;
        uint64_t now = xbox_HostNowNs();
        uint64_t longest;
        uint32_t over[3];
        nv2a_pb_exec_frame_times(&longest, over);
        if (last_ns && now > last_ns)
            fprintf(stderr, "[GPU] %.2f fps (%u flips); longest frame %.0f ms,"
                    " over 50/100/250 ms: %u/%u/%u%c",
                    (s_gpu.flips - last_flips) * 1e9 / (double)(now - last_ns),
                    s_gpu.flips, longest / 1e6, over[0], over[1], over[2], 10);
        last_flips = s_gpu.flips;
        last_ns = now;
    }
    flip_hold_report();
    gpu_time_report();
    fprintf(stderr, "[GPU] surface 0x%08X pitch %u clip %ux%u+%u+%u"
                    " clears %u | %u unhandled methods (%d distinct)\n",
            s_gpu.color_offset, s_gpu.pitch, s_gpu.clip_w, s_gpu.clip_h,
            s_gpu.clip_x, s_gpu.clip_y, s_gpu.clears,
            s_gpu.unhandled_total, s_unhandled_count);
    fprintf(stderr, "[GPU] draws %u (%u with coordinates), %u indices;"
                    " x %.1f..%.1f  y %.1f..%.1f\n",
            s_gpu.draws, s_gpu.nonzero_draws, s_gpu.verts,
            s_gpu.min_x, s_gpu.max_x, s_gpu.min_y, s_gpu.max_y);
    /* One picture per report rather than per clear: a title clears hundreds of
     * times a second and nobody wants that many files. */
    if (!s_flip_dumping)
        dump_surface_synced();

    /* Drawn and skipped separately: "nothing appeared" and "every batch needed
     * a vertex program we do not run" look identical on screen, and only one
     * of them means the rasteriser is broken. */
    fprintf(stderr, "[GPU] brightest pixel written 0x%08X\n", s_gpu.pixel_max);
    fprintf(stderr, "[GPU] %llu pixels written; draw surface 0x%08X"
                    " -> 0x%08X, clear surface 0x%08X -> 0x%08X\n",
            (unsigned long long)s_gpu.pixels, s_gpu.drawn_offset,
            dma_resolve(s_gpu.drawn_offset), s_gpu.color_offset,
            dma_resolve(s_gpu.color_offset));
    fprintf(stderr, "[GPU] rasterised %u triangles; %u batches skipped as not"
                    " screen-space, %u triangles fully off-surface\n",
            s_gpu.tris_drawn, s_gpu.batches_untransformed,
            s_gpu.tris_skipped_offscreen);
    fprintf(stderr, "[GPU] vertex programs: %u batches, %u vertices;"
                    " %u triangles dropped behind the eye\n",
            s_gpu.batches_program, s_gpu.verts_program, s_gpu.tris_behind);
    if (s_gpu.batches_ffp)
        fprintf(stderr, "[GPU] fixed-function transform: %u batches\n",
                s_gpu.batches_ffp);
    if (s_xf_asked)
        fprintf(stderr, "[GPU] vertices: %llu transformed, %llu copied from an"
                        " earlier use in the same batch\n",
                (unsigned long long)(s_xf_asked - s_xf_reused),
                (unsigned long long)s_xf_reused);
    fprintf(stderr, "[GPU]   of the rest: %u degenerate/NaN, %u off-surface,"
                    " %u drawn; pixels %llu written, %llu depth-failed;"
                    " x %.0f..%.0f y %.0f..%.0f z %g..%g\n",
            s_gpu.xf_degenerate, s_gpu.xf_offscreen, s_gpu.xf_drawn,
            (unsigned long long)s_gpu.xf_pixels,
            (unsigned long long)s_gpu.xf_depth_fail,
            s_gpu.xf_min[0], s_gpu.xf_max[0], s_gpu.xf_min[1], s_gpu.xf_max[1],
            s_gpu.xf_min[2], s_gpu.xf_max[2]);
    {
        fprintf(stderr, "[GPU]   blend pairs (src/dst):");
        for (j = 0; j < s_gpu.blend_npairs; j++)
            fprintf(stderr, " %X/%X", s_gpu.blend_pairs[j] >> 16,
                    s_gpu.blend_pairs[j] & 0xFFFF);
        fputc(10, stderr);
        fprintf(stderr, "[GPU]   program attribute formats (slot:type/size):");
        for (j = 0; j < s_gpu.xf_nfmt; j++)
            fprintf(stderr, " v%u:%u/%u", s_gpu.xf_fmt[j] >> 8,
                    s_gpu.xf_fmt[j] & 15, (s_gpu.xf_fmt[j] >> 4) & 15);
        fprintf(stderr, "\n");
    }

    /* And of the batches that did rasterise, how many sampled anything. A menu
     * that draws its background from one texture and its text from another
     * shows both as flat colour if either half is missing, so the split is
     * what says which half. */
    fprintf(stderr, "[GPU] batches: %u textured, %u with no texcoords,"
                    " %u with texcoords but no usable stage\n",
            s_gpu.batches_textured, s_gpu.batches_no_uv, s_gpu.batches_no_tex);
    for (i = 0; i < s_tex_use_count; i++)
        fprintf(stderr, "  [TEXUSE] 0x%08X %ux%u fmt 0x%02X%s: %u batches\n",
                s_tex_use[i].offset, s_tex_use[i].width, s_tex_use[i].height,
                s_tex_use[i].color,
                d3d8_format_dxt_block_bytes(s_tex_use[i].color) ? " dxt"
                    : d3d8_format_is_swizzled(s_tex_use[i].color) ? " swz" : " lin",
                s_tex_use[i].batches);

    if (xbox_EnvOn("RECOMP_TEX_STATE")) {
        uint32_t k;
        for (k = 0; k < sizeof s_tex_set / sizeof s_tex_set[0]; k++)
            if (s_tex_set[k])
                fprintf(stderr, "  [TEX] 0x%04X = 0x%08X\n",
                        (unsigned)(NV_TEX_FIRST + k * 4), s_tex_reg[k]);
    }

    /* Top ten by frequency: selection sort over a small table, once every few
     * seconds, is not worth a better algorithm.
     *
     * RECOMP_PB_UNHANDLED_ALL lists every one instead. Ten is the right
     * default -- the tail is a long list of state registers nobody needs to
     * read -- but when a title stops and the question is which method it
     * stopped on, the answer is as likely to be the one seen twice as the
     * one seen a thousand times, and ten hides it. */
    {
        int shown = xbox_EnvOn("RECOMP_PB_UNHANDLED_ALL") ? s_unhandled_count : 10;
    for (i = 0; i < shown && i < s_unhandled_count; i++) {
        int best = i;
        for (j = i + 1; j < s_unhandled_count; j++)
            if (s_unhandled[j].count > s_unhandled[best].count)
                best = j;
        if (best != i) {
            PbUnhandled t = s_unhandled[i];
            s_unhandled[i] = s_unhandled[best];
            s_unhandled[best] = t;
        }
        {
            /* The value as well as the count. A method nobody decoded is
             * a guess until you see what it carried: screen coordinates,
             * a 0..1 texcoord and a packed colour are told apart at a
             * glance, and that is what says which vertex encoding a title
             * is using. */
            union { uint32_t u; float f; } v;
            v.u = s_unhandled[i].last_param;
            fprintf(stderr, "  [GPU]   0x%04X x%-8u last=0x%08X (%.4f)\n",
                    s_unhandled[i].method, s_unhandled[i].count,
                    v.u, v.f);
        }
    }
    }
    for (i = 0; i < s_unhandled_count; i++)       /* the sort moved them */
        s_unhandled_slot[(s_unhandled[i].method & 0x1FFC) / 4] = (uint16_t)(i + 1);
    report_end();
}
