/* Where the next upload goes in a ring buffer.
 *
 * The D3D11 back end used to map its one vertex buffer and one index buffer
 * with WRITE_DISCARD for every draw. Each discard makes the driver hand out
 * a fresh copy of the buffer so the GPU can keep reading the old one, and at
 * thousands of draws a frame that bookkeeping was an eighth of the executor
 * thread. Appending each draw's data after the last (WRITE_NO_OVERWRITE:
 * nothing the GPU may still read is touched) and discarding only when the
 * ring is full costs one discard per ring's worth of data.
 *
 * Portable, so tests/gpu_ring can check it without a device. */
#ifndef GPU_RING_H
#define GPU_RING_H

#include <stdint.h>

#define GPU_RING_FULL UINT32_MAX

/* Offset for `bytes` at `align` (a power of two) at or after *pos in a ring
 * of `size` bytes, and *pos moved past them. *wrap is 1 when they go back to
 * the start, which the caller maps with WRITE_DISCARD; 0 means the caller
 * may map with WRITE_NO_OVERWRITE. GPU_RING_FULL when `bytes` is 0 or more
 * than the whole ring: the caller grows it. */
static inline uint32_t gpu_ring_place(uint32_t *pos, uint32_t size, uint32_t bytes,
                                      uint32_t align, int *wrap)
{
    uint32_t at;

    *wrap = 0;
    if (!bytes || bytes > size)
        return GPU_RING_FULL;
    at = *pos + (align - 1);
    if (at < *pos)                          /* past 4 GB: wrap */
        at = size;
    at &= ~(align - 1);
    if (at > size || size - at < bytes) {
        at = 0;
        *wrap = 1;
    }
    *pos = at + bytes;
    return at;
}

#endif
