/* The generated half of a game, by hand: an entry point that returns, or that
 * calls a function writing to an address nothing is mapped at. */
#include "recomp_types.h"

#include <stdio.h>
#include <stdlib.h>

void guest_writes_nowhere(void);
void guest_writes_nowhere(void)
{
    MEM32(0xC0000000u) = 1;
    g_esp += 4;
}

void xbe_entry_point(void);
void xbe_entry_point(void)
{
    fprintf(stderr, "[GUEST] ran\n");
    if (getenv("TEST_GUEST_CRASH")) {
        PUSH32(g_esp, 0x00011008u);     /* the lifted call's return address */
        guest_writes_nowhere();
    }
}

int recomp_dispatch_init(void) { return 1; }
recomp_func_t recomp_lookup(uint32_t xbox_va) { (void)xbox_va; return NULL; }
