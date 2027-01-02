/*
 * A title's own context switches (cooperative user-mode threads).
 *
 * A title can carry a switch routine of its own: save the callee-saved
 * registers on the old guest stack, swap esp for the new context's, pop its
 * registers and return. A recompiled function is a real C function, so that
 * last return goes back to the old caller's host frame instead of into the
 * new context, and the old caller runs on with another context's stack and
 * registers.
 *
 * recomp_guest_context_switch gives each guest context a host stack of its own
 * (a fiber on Windows, a ucontext elsewhere). A switch suspends the old host
 * frame and resumes the new one; the guest stack keeps what the title's
 * routine would have written. A new context starts at the address its saved
 * stack names.
 *
 * Nothing here runs unless a game calls it: point the switch routine's address
 * at a hand-written function (recomp_lookup_manual) that passes the routine's
 * own arguments on. It fits a routine that works like this one:
 *
 *   arguments   old and new context; ret 4, so 8 bytes leave the stack
 *   pushed      ebp, esi, edi, ebx, fs:[0]; then esp goes to [context + 0Ch]
 *   on entry    eax = the context now running, ecx = the one that switched to
 *               it, edx = the per-thread data pointer of that switch
 *
 * Limit: recomp_setjmp_slot keeps its buffers per thread, not per context, so
 * a longjmp in one context drops the buffers that others armed after its own.
 */
#if defined(__APPLE__)
#  define _XOPEN_SOURCE 700      /* ucontext.h asks for it */
#  define _DARWIN_C_SOURCE
#endif
#include "xbox_memory_layout.h"
#include "platform/env_switch.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <pthread.h>
#include <ucontext.h>
#endif
#if defined(__APPLE__)
#  pragma clang diagnostic ignored "-Wdeprecated-declarations"
#endif

extern ptrdiff_t g_xbox_mem_offset;
extern RECOMP_TLS uint32_t g_eax, g_ecx, g_edx, g_ebx, g_esi, g_edi, g_esp, g_ebp;
extern RECOMP_TLS uint32_t g_seh_ebp, g_fs_base;

typedef void (*recomp_ctx_entry_fn)(void);
typedef recomp_ctx_entry_fn (*recomp_ctx_lookup_fn)(uint32_t);

typedef struct recomp_ctx_rec {
    uint32_t ctx;
    uint32_t saved_sp;       /* [ctx+0Ch] last published by recomp_ctx_save */
    uint32_t resume_ctx;     /* context that switched here (ecx on entry) */
    uint32_t resume_ptd;     /* its TLS PTD (edx on entry) */
    int started;
    int finished;
    struct recomp_ctx_rec *parent;
#if defined(_WIN32)
    void *fiber;
    int fiber_owned;         /* 1 = CreateFiber, 0 = converted native thread */
#else
    ucontext_t uc;
    void *stack;             /* malloc'd stack for a created context */
#endif
} recomp_ctx_rec;

static RECOMP_TLS recomp_ctx_rec **s_recomp_ctxs = NULL;
static RECOMP_TLS int s_recomp_ctx_count = 0;
static RECOMP_TLS int s_recomp_ctx_cap = 0;
static RECOMP_TLS recomp_ctx_lookup_fn s_recomp_ctx_lookup = NULL;
static RECOMP_TLS recomp_ctx_rec *s_recomp_ctx_active = NULL;
#if defined(_WIN32)
static RECOMP_TLS int s_recomp_fiber_ready = 0;
#else
static RECOMP_TLS recomp_ctx_rec *s_recomp_ctx_pending = NULL;
#endif

static int recomp_ctx_log_on(void)
{
    static int on = -1;
    if (on < 0)
        on = xbox_EnvOn("RECOMP_CONTEXT_LOG");
    return on;
}

static uint32_t recomp_ctx_r32(uint32_t va)
{
    return *(volatile uint32_t *)((uintptr_t)va + g_xbox_mem_offset);
}

static void recomp_ctx_w32(uint32_t va, uint32_t value)
{
    *(volatile uint32_t *)((uintptr_t)va + g_xbox_mem_offset) = value;
}

/* Unlink a record from the per-thread table (order does not matter). */
static void recomp_ctx_detach(recomp_ctx_rec *rec)
{
    int i;
    for (i = 0; i < s_recomp_ctx_count; i++) {
        if (s_recomp_ctxs[i] == rec) {
            s_recomp_ctxs[i] = s_recomp_ctxs[--s_recomp_ctx_count];
            s_recomp_ctxs[s_recomp_ctx_count] = NULL;
            return;
        }
    }
}

/* Destroy a context record that is not the currently running fiber. */
static void recomp_ctx_destroy(recomp_ctx_rec *rec)
{
    int i;
    if (!rec || rec == s_recomp_ctx_active)
        return;
    for (i = 0; i < s_recomp_ctx_count; i++) {
        if (s_recomp_ctxs[i]->parent == rec)
            s_recomp_ctxs[i]->parent = NULL;
    }
    recomp_ctx_detach(rec);
#if defined(_WIN32)
    if (rec->fiber && rec->fiber_owned)
        DeleteFiber(rec->fiber);
    rec->fiber = NULL;
#else
    free(rec->stack);
    rec->stack = NULL;
#endif
    free(rec);
}

/* Find or create the record for a guest context address. A context object
 * recycled at the same address has a new saved stack pointer in [ctx+0Ch],
 * so its old fiber/stack record is retired instead of resumed. */
static recomp_ctx_rec *recomp_ctx_find(uint32_t ctx, int create)
{
    int i;
    recomp_ctx_rec *rec = NULL;

    for (i = 0; i < s_recomp_ctx_count; i++) {
        if (s_recomp_ctxs[i]->ctx == ctx) {
            rec = s_recomp_ctxs[i];
            break;
        }
    }
    if (rec) {
        int stale = rec->finished != 0;
        if (!stale && rec != s_recomp_ctx_active && rec->started &&
            rec->saved_sp != 0 &&
            recomp_ctx_r32(ctx + 0x0C) != rec->saved_sp)
            stale = 1;
        if (!stale)
            return rec;
        if (rec == s_recomp_ctx_active)
            return rec;   /* never destroy the running fiber's record */
        if (recomp_ctx_log_on())
            fprintf(stderr, "[CONTEXT] recycle ctx=0x%08X\n", ctx);
        recomp_ctx_destroy(rec);
    }
    if (!create)
        return NULL;
    if (s_recomp_ctx_count >= s_recomp_ctx_cap) {
        int new_cap = s_recomp_ctx_cap ? s_recomp_ctx_cap * 2 : 8;
        recomp_ctx_rec **grown = (recomp_ctx_rec **)realloc(
            s_recomp_ctxs, (size_t)new_cap * sizeof(*grown));
        if (!grown)
            return NULL;
        s_recomp_ctxs = grown;
        s_recomp_ctx_cap = new_cap;
    }
    rec = (recomp_ctx_rec *)calloc(1, sizeof(*rec));
    if (!rec)
        return NULL;
    rec->ctx = ctx;
    s_recomp_ctxs[s_recomp_ctx_count++] = rec;
    if (recomp_ctx_log_on())
        fprintf(stderr, "[CONTEXT] new ctx=0x%08X slots=%d\n", ctx,
                s_recomp_ctx_count);
    return rec;
}

/* Restore the guest state a title's context switch saved at [ctx+0Ch].
 * Returns the entry/continuation address the saved stack names. */
static uint32_t recomp_ctx_restore(recomp_ctx_rec *rec)
{
    uint32_t saved = recomp_ctx_r32(rec->ctx + 0x0C);
    uint32_t ret_va = recomp_ctx_r32(saved + 0x14);
    g_esp = saved + 0x1C;
    g_ebx = recomp_ctx_r32(saved + 0x04);
    g_edi = recomp_ctx_r32(saved + 0x08);
    g_esi = recomp_ctx_r32(saved + 0x0C);
    g_ebp = recomp_ctx_r32(saved + 0x10);
    g_seh_ebp = g_ebp;
    /* fs:[0]: the SEH chain head the switch pushed and popped. */
    recomp_ctx_w32(g_fs_base, recomp_ctx_r32(saved));
    return ret_va;
}

/* Save the old context the way the switch routine does: push ebp, esi, edi,
 * ebx and the fs:[0] head, then publish the resulting esp in [ctx+0Ch]. */
static void recomp_ctx_save(recomp_ctx_rec *rec)
{
    uint32_t sp = g_esp;
    sp -= 4; recomp_ctx_w32(sp, g_ebp);
    sp -= 4; recomp_ctx_w32(sp, g_esi);
    sp -= 4; recomp_ctx_w32(sp, g_edi);
    sp -= 4; recomp_ctx_w32(sp, g_ebx);
    sp -= 4; recomp_ctx_w32(sp, recomp_ctx_r32(g_fs_base));
    g_esp = sp;
    recomp_ctx_w32(rec->ctx + 0x0C, sp);
    rec->saved_sp = sp;
}

/* Reap child contexts whose top-level guest function has returned. They are
 * suspended inside their final switch to a parent, so their fiber/stack can
 * be released now. */
static void recomp_ctx_reap_finished(void)
{
    int i = 0;
    while (i < s_recomp_ctx_count) {
        recomp_ctx_rec *rec = s_recomp_ctxs[i];
        if (rec->finished && rec != s_recomp_ctx_active)
            recomp_ctx_destroy(rec);
        else
            i++;
    }
}

static void recomp_ctx_finish_current(recomp_ctx_rec *rec)
{
    int i;
    for (i = 0; i < s_recomp_ctx_count; i++) {
        if (s_recomp_ctxs[i]->parent == rec)
            s_recomp_ctxs[i]->parent = NULL;
    }
    recomp_ctx_detach(rec);
    s_recomp_ctx_active = NULL;
#if defined(_WIN32)
    free(rec);
#else
    /* The thread is ending while running on this context's stack. */
    (void)rec;
#endif
}

static void recomp_ctx_run_entry(recomp_ctx_rec *rec)
{
    uint32_t ret_va;
    recomp_ctx_entry_fn fn;

    s_recomp_ctx_active = rec;
    ret_va = recomp_ctx_restore(rec);
    g_eax = rec->ctx;
    g_ecx = rec->resume_ctx;
    g_edx = rec->resume_ptd;
    fn = (s_recomp_ctx_lookup && ret_va) ? s_recomp_ctx_lookup(ret_va) : NULL;
    if (recomp_ctx_log_on())
        fprintf(stderr, "[CONTEXT] enter ctx=0x%08X ret=0x%08X from=0x%08X ptd=0x%08X\n",
                rec->ctx, ret_va, rec->resume_ctx, rec->resume_ptd);
    if (!fn) {
        fprintf(stderr, "[CONTEXT] no recompiled entry for 0x%08X\n", ret_va);
        fflush(stderr);
    } else {
        fn();
    }
    rec->finished = 1;
    if (recomp_ctx_log_on())
        fprintf(stderr, "[CONTEXT] return ctx=0x%08X\n", rec->ctx);
    /* The root guest function returned. Return to the context that started
     * this one, if it is still live; otherwise end this native thread. */
    if (rec->parent && rec->parent != rec && !rec->parent->finished &&
#if defined(_WIN32)
        rec->parent->fiber
#else
        rec->parent->started
#endif
        ) {
        s_recomp_ctx_active = rec->parent;
#if defined(_WIN32)
        SwitchToFiber(rec->parent->fiber);
#else
        setcontext(&rec->parent->uc);
#endif
        /* A finished context must never be resumed; if it is, end the
         * thread rather than looping forever on stale state. */
    }
    recomp_ctx_finish_current(rec);
#if defined(_WIN32)
    ExitThread(0);
#else
    pthread_exit(NULL);
#endif
}

#if defined(_WIN32)
static VOID CALLBACK recomp_ctx_fiber_entry(LPVOID param)
{
    recomp_ctx_run_entry((recomp_ctx_rec *)param);
}
#else
static void recomp_ctx_fiber_entry_posix(void)
{
    recomp_ctx_rec *rec = s_recomp_ctx_pending;
    s_recomp_ctx_pending = NULL;
    recomp_ctx_run_entry(rec);
}
#endif

static void recomp_ctx_abort_switch(uint32_t old_ctx, uint32_t new_ctx,
                                    uint32_t ptd)
{
    /* Leave the caller's context selected and emulate ret 4 (the caller and
     * argument pushed by the title's call site) without a stack switch. */
    if (ptd)
        recomp_ctx_w32(ptd + 0x10, old_ctx);
    g_esp += 8;
    g_eax = new_ctx;
    g_ecx = old_ctx;
    g_edx = ptd;
}

void recomp_guest_context_switch(uint32_t old_ctx, uint32_t new_ctx,
                                 uint32_t ptd, recomp_ctx_lookup_fn lookup)
{
    recomp_ctx_rec *old_rec, *new_rec;

    if (!old_ctx || !new_ctx) {
        recomp_ctx_abort_switch(old_ctx, new_ctx, ptd);
        return;
    }
    if (recomp_ctx_log_on())
        fprintf(stderr, "[CONTEXT] switch old=0x%08X new=0x%08X ptd=0x%08X esp=0x%08X\n",
                old_ctx, new_ctx, ptd, g_esp);
    if (old_ctx == new_ctx) {
        /* The original routine pushes and pops the same five words; the
         * only visible effect is ret 4 plus the register results. */
        g_esp += 8;
        g_eax = new_ctx;
        g_ecx = old_ctx;
        g_edx = ptd;
        return;
    }

    old_rec = recomp_ctx_find(old_ctx, 1);
    new_rec = recomp_ctx_find(new_ctx, 1);
    if (!old_rec || !new_rec) {
        fprintf(stderr, "[CONTEXT] context table allocation failed\n");
        fflush(stderr);
        recomp_ctx_abort_switch(old_ctx, new_ctx, ptd);
        return;
    }
    s_recomp_ctx_lookup = lookup;
    if (s_recomp_ctx_active == NULL)
        s_recomp_ctx_active = old_rec;
    new_rec->resume_ctx = old_ctx;
    new_rec->resume_ptd = ptd;

#if defined(_WIN32)
    if (!s_recomp_fiber_ready) {
        LPVOID cur = IsThreadAFiber() ? GetCurrentFiber() : ConvertThreadToFiber(NULL);
        if (!cur) {
            fprintf(stderr, "[CONTEXT] ConvertThreadToFiber failed\n");
            fflush(stderr);
            recomp_ctx_abort_switch(old_ctx, new_ctx, ptd);
            return;
        }
        old_rec->fiber = cur;
        old_rec->fiber_owned = 0;
        old_rec->started = 1;
        s_recomp_fiber_ready = 1;
    }
    if (!old_rec->fiber) {
        old_rec->fiber = GetCurrentFiber();
        old_rec->fiber_owned = 0;
        old_rec->started = 1;
    }
    if (!new_rec->started) {
        LPVOID f;
        new_rec->parent = old_rec;
        f = CreateFiber(0, (LPFIBER_START_ROUTINE)recomp_ctx_fiber_entry, new_rec);
        if (!f) {
            fprintf(stderr, "[CONTEXT] CreateFiber failed (%lu)\n",
                    (unsigned long)GetLastError());
            fflush(stderr);
            new_rec->parent = NULL;
            recomp_ctx_abort_switch(old_ctx, new_ctx, ptd);
            return;
        }
        new_rec->fiber = f;
        new_rec->fiber_owned = 1;
        new_rec->started = 1;
    }
#else
    if (!old_rec->started)
        old_rec->started = 1;      /* native thread root: swapcontext saves uc */
    if (!new_rec->started) {
        size_t stack_size = 8u << 20;   /* as a main thread has; only touched pages count */
        new_rec->parent = old_rec;
        new_rec->stack = malloc(stack_size);
        if (!new_rec->stack || getcontext(&new_rec->uc) != 0) {
            fprintf(stderr, "[CONTEXT] native context create failed\n");
            fflush(stderr);
            free(new_rec->stack);
            new_rec->stack = NULL;
            new_rec->parent = NULL;
            recomp_ctx_abort_switch(old_ctx, new_ctx, ptd);
            return;
        }
        new_rec->uc.uc_stack.ss_sp = new_rec->stack;
        new_rec->uc.uc_stack.ss_size = stack_size;
        new_rec->uc.uc_link = NULL;
        makecontext(&new_rec->uc, recomp_ctx_fiber_entry_posix, 0);
        new_rec->started = 1;
    }
#endif

    recomp_ctx_save(old_rec);
    s_recomp_ctx_active = new_rec;
#if defined(_WIN32)
    SwitchToFiber(new_rec->fiber);
#else
    s_recomp_ctx_pending = new_rec;
    if (swapcontext(&old_rec->uc, &new_rec->uc) != 0) {
        s_recomp_ctx_pending = NULL;
        s_recomp_ctx_active = old_rec;
        fprintf(stderr, "[CONTEXT] swapcontext failed\n");
        fflush(stderr);
        /* The saved frame on old_ctx's stack restores and consumes ret 4. */
        recomp_ctx_restore(old_rec);
        g_eax = new_ctx;
        g_ecx = old_ctx;
        g_edx = ptd;
        return;
    }
#endif

    /* Back in the old context after another context switched to it. Its
     * resume fields hold the context and PTD of that switch. */
    s_recomp_ctx_active = old_rec;
    recomp_ctx_reap_finished();
    recomp_ctx_restore(old_rec);
    g_eax = old_rec->ctx;
    g_ecx = old_rec->resume_ctx;
    g_edx = old_rec->resume_ptd;
    if (recomp_ctx_log_on())
        fprintf(stderr, "[CONTEXT] resume ctx=0x%08X from=0x%08X ptd=0x%08X esp=0x%08X\n",
                old_rec->ctx, old_rec->resume_ctx, old_rec->resume_ptd, g_esp);
}
