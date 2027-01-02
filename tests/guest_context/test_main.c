/*
 * recomp_guest_context_switch: a title's cooperative threads keep a host stack
 * each.
 *
 * The main context starts two workers and goes round them. Every switch has to
 * come back to the C frame that made it, with that context's locals, guest
 * stack and registers; a worker that returns hands over to the context that
 * started it; and a context address used again starts afresh.
 */
#include "xbox_memory_layout.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef void (*recomp_func_t)(void);
void recomp_guest_context_switch(uint32_t old_ctx, uint32_t new_ctx, uint32_t ptd,
                                 recomp_func_t (*lookup)(uint32_t));

extern ptrdiff_t g_xbox_mem_offset;
extern RECOMP_TLS uint32_t g_eax, g_ecx, g_edx, g_ebx, g_esi, g_edi, g_esp, g_ebp;
extern RECOMP_TLS uint32_t g_fs_base;

static uint32_t s_ram[0x10000 / 4];
#define MEM(va) s_ram[(va) / 4]

#define TIB      0x0100u
#define PTD      0x0200u
#define MAIN_CTX 0x1000u
#define CTX(n)   (0x1100u + 0x100u * (n))
#define STACK(n) (0x4000u + 0x2000u * (n))      /* top */
#define WORKER   0x9000u                         /* "guest address" of worker() */

static int s_fail;
static char s_order[64];

static void check(int ok, const char *what)
{
    if (!ok) {
        printf("FAIL %s\n", what);
        s_fail++;
    }
}

static recomp_func_t lookup(uint32_t va);

/* What the title's caller does: push both arguments and the return address. */
static void go(uint32_t from, uint32_t to)
{
    uint32_t esp = g_esp, ebx = g_ebx, esi = g_esi, edi = g_edi, ebp = g_ebp;
    uint32_t seh = MEM(TIB);

    g_esp -= 4; MEM(g_esp) = to;
    g_esp -= 4; MEM(g_esp) = 0xDEAD;
    recomp_guest_context_switch(from, to, PTD, lookup);
    check(g_esp == esp, "esp after a switch");
    check(g_ebx == ebx && g_esi == esi && g_edi == edi && g_ebp == ebp,
          "the callee-saved registers after a switch");
    check(MEM(TIB) == seh, "the SEH chain's head after a switch");
    check(g_eax == from && g_edx == PTD, "eax and edx after a switch");
}

static void worker(void)
{
    uint32_t me = g_eax, n = (me - CTX(0)) / 0x100u, i;

    check(g_ecx == MAIN_CTX, "who switched here, on entry");
    check(g_ebx == 0xB0 + n && g_esi == 0x50 + n && g_edi == 0xD0 + n,
          "the registers a context starts with");
    for (i = 0; i < 3; i++) {
        strcat(s_order, n ? "b" : "a");
        g_ebx = me + i;                /* what the others must not see */
        MEM(TIB) = me + i;
        go(me, MAIN_CTX);
    }
    strcat(s_order, n ? "B" : "A");
}

static recomp_func_t lookup(uint32_t va) { return va == WORKER ? worker : NULL; }

/* What the title does to make a context. */
static void make(uint32_t n)
{
    uint32_t sp = STACK(n) - 0x1C;

    MEM(sp + 0x00) = 0xFFFFFFFFu;      /* fs:[0] */
    MEM(sp + 0x04) = 0xB0 + n;         /* ebx */
    MEM(sp + 0x08) = 0xD0 + n;         /* edi */
    MEM(sp + 0x0C) = 0x50 + n;         /* esi */
    MEM(sp + 0x10) = 0xE0 + n;         /* ebp */
    MEM(sp + 0x14) = WORKER;
    MEM(CTX(n) + 0x0C) = sp;
}

recomp_func_t recomp_lookup(uint32_t xbox_va);
recomp_func_t recomp_lookup(uint32_t xbox_va) { (void)xbox_va; return NULL; }
recomp_func_t recomp_lookup_manual(uint32_t xbox_va);
recomp_func_t recomp_lookup_manual(uint32_t xbox_va) { (void)xbox_va; return NULL; }

int main(void)
{
    int round, i;

    setvbuf(stdout, NULL, _IONBF, 0);
    g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)s_ram;
    g_fs_base = TIB;
    g_esp = 0x3000;
    g_ebx = 1; g_esi = 2; g_edi = 3; g_ebp = 4;
    MEM(TIB) = 0x77;

    for (round = 0; round < 2; round++) {          /* twice: the same addresses again */
        s_order[0] = 0;
        make(0);
        make(1);
        for (i = 0; i < 4; i++) {
            go(MAIN_CTX, CTX(0));
            go(MAIN_CTX, CTX(1));
        }
        check(!strcmp(s_order, "abababAB"), "the order the workers ran in");
    }
    go(MAIN_CTX, MAIN_CTX);

    /* One that is given up half way, and its address used for a new one. */
    s_order[0] = 0;
    make(0);
    go(MAIN_CTX, CTX(0));
    memset(&MEM(STACK(0) - 0x200), 0, 0x200);
    MEM(CTX(0) + 0x0C) = 0;
    make(1);
    MEM(CTX(0) + 0x0C) = STACK(1) - 0x1C;
    MEM(STACK(1) - 0x1C + 0x04) = 0xB0;
    MEM(STACK(1) - 0x1C + 0x08) = 0xD0;
    MEM(STACK(1) - 0x1C + 0x0C) = 0x50;
    go(MAIN_CTX, CTX(0));
    check(!strcmp(s_order, "aa"), "a context address that is used again");

    printf(s_fail ? "%d check(s) failed\n" : "guest context: ok\n", s_fail);
    return s_fail ? 1 : 0;
}
