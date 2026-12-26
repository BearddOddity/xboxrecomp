/* The generated half of a game, by hand: an entry point that returns, or that
 * crashes in the way TEST_GUEST_CRASH names. */
#include "recomp_types.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void sub_00012000(void);        /* written by hand, in recomp_manual.c */

void calls_itself(volatile char *callers);
void calls_itself(volatile char *callers)
{
    volatile char room[256];

    room[0] = callers[0];
    calls_itself(room);
    callers[0] = room[0];                   /* so that the call is no jump */
}

void guest_crashes(void);
void guest_crashes(void)
{
    const char *how = getenv("TEST_GUEST_CRASH");
    volatile char room[1] = { 0 };

    if (strcmp(how, "stack") == 0)
        calls_itself(room);
    if (strcmp(how, "write") == 0)
        MEM32(0xC0000000u) = 1;             /* nothing is mapped there */
    if (strcmp(how, "gpu") == 0)
        MEM32(0xFCFF8000u) = 1;             /* nor just below the graphics chip */
    if (strcmp(how, "divide") == 0)
        g_eax = g_esp / MEM32(0x00012000u); /* memory starts out as 0 */
    if (strcmp(how, "host") == 0)
        *(volatile int *)(uintptr_t)8 = 1;  /* C code, not the guest */
    if (strcmp(how, "esp") == 0) {
        g_esp = 0xCDCDCDCDu;
        POP32(g_esp, g_eax);
    }
    g_esp += 4;
}

void xbe_entry_point(void);
void xbe_entry_point(void)
{
    uint32_t esp = g_esp;

    PUSH32(g_esp, 41);
    PUSH32(g_esp, 0x00011010u);
    sub_00012000();
    fprintf(stderr, "[GUEST] ran, 41 + 1 is %u, esp %s\n", g_eax, g_esp == esp ? "kept" : "lost");
    if (getenv("TEST_GUEST_CRASH")) {
        PUSH32(g_esp, 0x00011008u);         /* the lifted call's return address */
        guest_crashes();
    }
}

int recomp_dispatch_init(void) { return 1; }
recomp_func_t recomp_lookup(uint32_t xbox_va) { (void)xbox_va; return NULL; }
