/* gpu_ring_place: appends in order at the asked alignment, goes back to the
 * start (asking for a discard) only when the data does not fit before the
 * end, fills the ring exactly, and refuses data larger than the ring. */
#include <stdio.h>
#include <stdint.h>
#include "gpu_ring.h"

static int s_fail;
#define CHECK(cond, ...) do { if (!(cond)) { s_fail++; printf("FAIL: " __VA_ARGS__); printf("\n"); } \
                              else { printf("ok: " __VA_ARGS__); printf("\n"); } } while (0)

int main(void)
{
    uint32_t pos = 0, at, a2, a3;
    int wrap;

    /* In order, no discard, aligned. */
    at = gpu_ring_place(&pos, 1024, 100, 16, &wrap);
    CHECK(at == 0 && !wrap && pos == 100, "first at 0 (%u), no wrap, pos 100", at);
    at = gpu_ring_place(&pos, 1024, 40, 16, &wrap);
    CHECK(at == 112 && !wrap && pos == 152, "next at 112 (16-aligned past 100): %u", at);
    at = gpu_ring_place(&pos, 1024, 8, 4, &wrap);
    CHECK(at == 152 && !wrap && pos == 160, "4-aligned at 152: %u", at);

    /* Exactly to the end: no wrap. */
    pos = 1000;
    at = gpu_ring_place(&pos, 1024, 24, 4, &wrap);
    CHECK(at == 1000 && !wrap && pos == 1024, "fits exactly to the end at 1000: %u", at);

    /* Ring full (pos at the end): the next goes to 0 with a discard. */
    at = gpu_ring_place(&pos, 1024, 4, 4, &wrap);
    CHECK(at == 0 && wrap && pos == 4, "after a full ring: 0 with a discard (%u, wrap %d)", at, wrap);

    /* Would run past the end: back to 0. */
    pos = 1000;
    at = gpu_ring_place(&pos, 1024, 32, 4, &wrap);
    CHECK(at == 0 && wrap && pos == 32, "32 bytes at 1000 of 1024: back to 0 (%u)", at);

    /* Alignment pushes past the end: back to 0. */
    pos = 1017;
    at = gpu_ring_place(&pos, 1024, 8, 16, &wrap);
    CHECK(at == 0 && wrap, "aligned start 1024 has no room: back to 0 (%u)", at);

    /* The whole ring in one piece, and more than the ring. */
    pos = 500;
    at = gpu_ring_place(&pos, 1024, 1024, 16, &wrap);
    CHECK(at == 0 && wrap && pos == 1024, "the whole ring: 0, discard (%u)", at);
    a2 = gpu_ring_place(&pos, 1024, 1025, 16, &wrap);
    CHECK(a2 == GPU_RING_FULL && !wrap, "more than the ring: refused (%u)", a2);
    a3 = gpu_ring_place(&pos, 1024, 0, 16, &wrap);
    CHECK(a3 == GPU_RING_FULL, "nothing to place: refused");
    CHECK(pos == 1024, "a refusal leaves pos alone (%u)", pos);

    /* A fresh ring starts with pos == size, so its first map discards. */
    pos = 4096;
    at = gpu_ring_place(&pos, 4096, 64, 16, &wrap);
    CHECK(at == 0 && wrap, "a new ring's first upload discards");

    /* pos near 4 GB does not wrap the arithmetic. */
    pos = 0xFFFFFFF8u;
    at = gpu_ring_place(&pos, 1024, 8, 16, &wrap);
    CHECK(at == 0 && wrap, "a pos past the ring is not misread after overflow (%u)", at);

    /* Many uploads: never overlapping the one before, never past the end,
     * a discard exactly when the offset goes back. */
    {
        uint32_t last_end = 0, i, wraps = 0, bad = 0;
        pos = 0;
        for (i = 0; i < 10000; i++) {
            uint32_t n = 1 + (i * 37u) % 300u, al = (i & 1) ? 16 : 4;
            at = gpu_ring_place(&pos, 4096, n, al, &wrap);
            if (at == GPU_RING_FULL || at + n > 4096 || at % al)
                bad++;
            if (wrap) {
                wraps++;
                if (at != 0)
                    bad++;
            } else if (at < last_end) {
                bad++;
            }
            last_end = at + n;
        }
        CHECK(bad == 0, "10000 uploads in order, inside the ring, aligned (%u bad)", bad);
        CHECK(wraps > 100 && wraps < 1000, "a discard only per ring's worth (%u)", wraps);
    }

    printf("%s\n", s_fail ? "FAIL" : "PASS");
    return s_fail ? 1 : 0;
}
