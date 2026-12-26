/**
 * Your own versions of the game's functions, and ICALL diagnostics
 *
 * This file provides:
 *   - your own functions      : each used in place of the generated one
 *   - recomp_lookup_manual()  : the same, for indirect calls only
 *   - recomp_icall_fail_log() : log when an indirect call target can't be resolved
 *
 * Common reasons to write your own version of a function:
 *   - Trace it to understand call flow (wrap the generated version)
 *   - Fix one the lifter translated incorrectly
 *   - Stub out one that crashes (return early, set eax to a safe value)
 *   - Redirect it to a native implementation (e.g., skip CRT init)
 *   - Intercept D3D/audio calls for custom rendering or sound
 */

#include <stdio.h>
#include <stdlib.h>

/* The guest's registers (g_eax, g_ecx, g_esp ...), its memory (MEM32 and the
 * like), recomp_func_t and the ICALL trace below. tools.recomp writes it into
 * src/recomp/gen, and the generated code includes the same one.
 *
 * Declare none of it by hand. The registers are thread-local: with a plain
 * `extern uint32_t g_eax;` this file compiles, and sets a g_eax that the game
 * never reads. And a definition is a duplicate symbol, because the runtime has
 * them already (src/kernel/xbox_memory_layout.c):
 *
 *   xbox_memory_layout.obj : error LNK2005: g_icall_count already defined
 *                            in recomp_manual.obj
 */
#include "recomp_types.h"

/* ── Your own functions ────────────────────────────────────── */

/*
 * Write a function here under its generated name, and every call in the game
 * reaches yours: tools.recomp reads this file (--exclude-manual, which start.py
 * gives it) and leaves the generated one out. So recompile after you add or
 * remove one. The line has to start with `void sub_XXXXXXXX(void)`.
 *
 * A call leaves its return address on the guest's stack, and the function takes
 * it off. End yours with the number that the generated function's last line has:
 * g_esp += 4 for a plain `ret`, g_esp += 12 for `ret 8`. With another number the
 * game crashes later, in a place that has nothing to do with it.
 *
 *   // Stub: skip a function entirely (return 0 in eax)
 *   void sub_XXXXXXXX(void)
 *   {
 *       g_eax = 0;
 *       g_esp += 4;
 *   }
 *
 *   // Fix: replace a broken lifted function with correct C
 *   void sub_XXXXXXXX(void)
 *   {
 *       // Read arguments from stack/registers per calling convention
 *       uint32_t self = g_ecx;
 *       uint32_t arg1 = MEM32(g_esp + 4);
 *       // ... correct implementation ...
 *       g_eax = result;
 *       g_esp += 8;    // this one is a `ret 4`
 *   }
 *
 *   // Trace wrapper: log entry/exit around the generated function, which is
 *   // then called sub_XXXXXXXX_gen and pops its own return address
 *   extern void sub_XXXXXXXX_gen(void);
 *   void sub_XXXXXXXX(void)
 *   {
 *       fprintf(stderr, "[TRACE] entered, eax=0x%08X\n", g_eax);
 *       sub_XXXXXXXX_gen();
 *       fprintf(stderr, "[TRACE] returned, eax=0x%08X\n", g_eax);
 *   }
 */

/* ── Overrides for indirect calls ──────────────────────────── */

/*
 * Return a function to call for the given Xbox VA, or NULL to fall through to
 * the auto-generated dispatch table (recomp_lookup).
 *
 * Only indirect calls ask (RECOMP_ICALL: a vtable, a function pointer). A
 * direct call is a plain C call that never comes by here, so to replace a
 * function for all its callers, write it under its generated name instead.
 *
 * This is called on every indirect call, so keep it fast. A chain of
 * if-statements on uint32_t compiles to a simple comparison sequence; for
 * large override tables, consider a sorted array with binary search.
 */
recomp_func_t recomp_lookup_manual(uint32_t xbox_va)
{
    /*
     * TODO: Add your overrides here. Example:
     *
     * if (xbox_va == 0x000ABCDE) return my_version;
     */

    (void)xbox_va;
    return (recomp_func_t)0;
}

/* ── ICALL failure logging ─────────────────────────────────── */

/*
 * Called when RECOMP_ICALL cannot resolve a target address.
 * This usually means one of:
 *   - A vtable dispatch to an address not in the dispatch table
 *   - A function pointer loaded from uninitialized or corrupt memory
 *   - A kernel thunk address that the bridge doesn't handle
 *
 * During early bring-up you will see many of these. Most are harmless
 * (the ICALL macro pops the dummy return address and continues).
 * Focus on the ones that cause crashes or incorrect behavior.
 */
void recomp_icall_fail_log(uint32_t va)
{
    fprintf(stderr, "[ICALL] Failed to resolve VA 0x%08X (total calls: %llu)\n",
            va, (unsigned long long)g_icall_count);

    /* The last 16 call targets, from the ring buffer that RECOMP_ICALL keeps */
    fprintf(stderr, "  Recent ICALL targets:\n");
    for (int i = 0; i < 16; i++) {
        int idx = (g_icall_trace_idx - 16 + i) & 15;
        if (g_icall_trace[idx])
            fprintf(stderr, "    [%2d] 0x%08X\n", i, g_icall_trace[idx]);
    }
    fflush(stderr);
}

/* An indirect call whose target is not code: a null or wild function pointer.
 *
 * Skipping these is right -- calling a data address is worse -- but skipping
 * them *silently* is not. They almost always arrive inside a loop, so the
 * symptom is a hang with no output rather than a diagnosable null vtable call.
 *
 * Rate-limited per address: a spin can produce millions of these, and the
 * useful information is which addresses occur, not how often.
 */
void recomp_icall_not_code_log(uint32_t va)
{
    enum { SLOTS = 16 };
    static uint32_t seen[SLOTS];
    static uint64_t hits[SLOTS];
    static int count;
    int i;

    for (i = 0; i < count; i++)
        if (seen[i] == va)
            break;
    if (i == count) {
        if (count == SLOTS)
            return;
        seen[count] = va;
        hits[count] = 0;
        count++;
    }
    hits[i]++;
    /* Report at 1, 10, 100, 1000 ... rather than once. A single line says a
     * wild pointer was skipped; the progression says it is being skipped in a
     * loop, which is the difference between a curiosity and the reason the
     * title is hung. */
    {
        uint64_t n = hits[i];
        while (n >= 10 && n % 10 == 0)
            n /= 10;
        if (n != 1)
            return;
    }
    fprintf(stderr, "[ICALL] target 0x%08X is not code -- skipped %llu time(s) "
                    "(null or wild function pointer, at call #%llu)\n",
            va, (unsigned long long)hits[i],
            (unsigned long long)g_icall_count);
    fflush(stderr);
}

/* ── Untranslated instructions ───────────────────────────────────────────
 *
 * The lifter emits RECOMP_UNIMPL(text, va) at every instruction it has no
 * translation for, in place of the bare comment it used to leave. The
 * instruction is still a no-op; this only stops the omission being silent.
 * RECOMP_UNIMPL_TRAP=1 aborts at the first hit, at the guest address of the
 * cause rather than wherever the damage surfaces. */
void recomp_unimpl(const char *text, uint32_t va)
{
    static int printed;
    const char *trap = getenv("RECOMP_UNIMPL_TRAP");
    int stop = trap && *trap && *trap != '0';

    if (printed < 50 || stop) {
        printed++;
        fprintf(stderr,
                "[UNIMPL] untranslated instruction REACHED: `%s` at 0x%08X"
                " (a no-op; set RECOMP_UNIMPL_TRAP=1 to stop here)\n",
                text, va);
        fflush(stderr);
    }
    if (stop) abort();
}
