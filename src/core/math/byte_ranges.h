#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Both byte ranges are nonempty. Compare distances instead of computing
 * end addresses, which would require an extra overflow check. */
static inline bool ByteRangesOverlap(const void *a, size_t aBytes, const void *b, size_t bBytes)
{
    const uintptr_t x = (uintptr_t)a;
    const uintptr_t y = (uintptr_t)b;
    return x <= y ? y - x < aBytes : x - y < bBytes;
}
