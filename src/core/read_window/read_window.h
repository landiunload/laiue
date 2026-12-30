#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* A stable random-access source. Return nonzero only for a complete read.
 * A failed read can modify the destination. The source must allow retries
 * and read-ahead within its size. Only one caller, including callbacks,
 * may access a window at a time. Neither source nor storage is owned here. */
typedef uint32_t (*LaiueReadAtFn)(void *context, uint64_t offset, void *bytes, uint32_t count);

typedef struct LaiueReadWindowV1
{
    void *context;
    LaiueReadAtFn readAt;
    uint8_t *bytes;
    uint64_t sizeBytes;
    uint64_t start;
    uint64_t next;
    uint32_t capacity;
    uint32_t valid;
} LaiueReadWindowV1;

static inline bool LaiueReadWindowOverlap(const void *a, size_t an, const void *b, size_t bn)
{
    const uintptr_t x = (uintptr_t)a;
    const uintptr_t y = (uintptr_t)b;
    return x <= y ? y - x < an : x - y < bn;
}

/* Reinitializing discards all cached bytes. Pass NULL, 0 to disable caching.
 * Keep the window, storage and output buffers disjoint. */
static inline bool LaiueReadWindowInit(LaiueReadWindowV1 *window, void *context,
                                       LaiueReadAtFn readAt, uint64_t sizeBytes, void *storage,
                                       uint32_t capacity)
{
    if (!window || !readAt ||
        (capacity && (!storage || capacity > UINTPTR_MAX - (uintptr_t)storage ||
                      LaiueReadWindowOverlap(window, sizeof(*window), storage, capacity))))
        return false;
    *window = (LaiueReadWindowV1){
        .context = context,
        .readAt = readAt,
        .bytes = storage,
        .sizeBytes = sizeBytes,
        .capacity = capacity,
    };
    return true;
}

/* For a nearby backward scan, keep the previous endpoint in the window
 * and read towards zero. A distant seek starts a fresh forward run. */
static inline uint32_t LaiueReadWindowRange(const LaiueReadWindowV1 *window, uint64_t previousEnd,
                                            uint64_t *start)
{
    uint64_t remaining = window->sizeBytes - *start;
    if (window->next < previousEnd && previousEnd - *start <= window->capacity)
    {
        *start = previousEnd > window->capacity ? previousEnd - window->capacity : 0u;
        remaining = previousEnd - *start;
    }
    return remaining < window->capacity ? (uint32_t)remaining : window->capacity;
}

/* Borrow a contiguous nonempty range until the next window operation.
 * The request must fit in the window. No copy or allocation is made. */
static inline const uint8_t *LaiueReadWindowViewAt(void *context, uint64_t offset, uint32_t count)
{
    LaiueReadWindowV1 *window = (LaiueReadWindowV1 *)context;
    if (!window || !window->readAt || !count || count > window->capacity ||
        offset > window->sizeBytes || count > window->sizeBytes - offset)
        return NULL;
    const uint64_t relative = offset - window->start;
    const uint64_t previousEnd = window->next;
    window->next = offset + count;
    if (count <= window->valid && relative <= window->valid - count)
        return window->bytes + (size_t)relative;

    uint64_t start = offset;
    uint32_t fetch = LaiueReadWindowRange(window, previousEnd, &start);
    window->valid = 0u;
    if (!window->readAt(window->context, start, window->bytes, fetch))
    {
        if (fetch == count || !window->readAt(window->context, offset, window->bytes, count))
            return NULL;
        fetch = count;
        start = offset;
    }
    window->start = start;
    window->valid = fetch;
    return window->bytes + (size_t)(offset - start);
}

/* For high-latency sources, reusePrefix can trade a second copy for fewer
 * source reads on sequential requests that straddle the end of the window.
 * Empty ranges through EOF succeed. An out-of-bounds request never touches
 * the destination or invokes readAt. Discard all output on read failure. */
static inline uint32_t LaiueReadWindowReadAtEx(void *context, uint64_t offset, void *bytes,
                                               uint32_t count, bool reusePrefix)
{
    LaiueReadWindowV1 *window = (LaiueReadWindowV1 *)context;
    if (!window || !window->readAt || offset > window->sizeBytes ||
        count > window->sizeBytes - offset)
        return 0u;
    if (!count)
        return 1u;
    const uint32_t capacity = window->capacity;
    if (!bytes || count > UINTPTR_MAX - (uintptr_t)bytes ||
        LaiueReadWindowOverlap(window, sizeof(*window), bytes, count) ||
        (capacity && LaiueReadWindowOverlap(window->bytes, capacity, bytes, count)))
        return 0u;

    const uint64_t relative = offset - window->start;
    if (count <= window->valid && relative <= window->valid - count)
    {
        memcpy(bytes, window->bytes + (size_t)relative, count);
        window->next = offset + count;
        return 1u;
    }

    /* Avoid filling the cache for isolated seeks or large transfers.
     * A following nearby read can start a new sequential run. */
    const uint64_t previousEnd = window->next;
    const uint64_t gap = offset >= previousEnd ? offset - previousEnd : previousEnd - offset;
    window->next = offset + count;
    if (count >= capacity || gap >= capacity)
        return window->readAt(window->context, offset, bytes, count);

    /* A full hit returned above. Save the cached part before a refill
     * overwrites it. Only the missing suffix may need an exact retry. */
    if (reusePrefix && !gap && relative < window->valid)
    {
        const uint32_t prefix = window->valid - (uint32_t)relative;
        memcpy(bytes, window->bytes + (size_t)relative, prefix);
        bytes = (uint8_t *)bytes + prefix;
        offset += prefix;
        count -= prefix;
    }

    uint64_t start = offset;
    const uint32_t fetch = LaiueReadWindowRange(window, previousEnd, &start);
    window->valid = 0u;
    if (!window->readAt(window->context, start, window->bytes, fetch))
    {
        /* A failed speculative fill may have overwritten the old range.
         * Retry only the bytes the caller actually needs, never a failed exact read. */
        return fetch != count && window->readAt(window->context, offset, bytes, count);
    }
    window->start = start;
    window->valid = fetch;
    memcpy(bytes, window->bytes + (size_t)(offset - start), count);
    return 1u;
}

/* Standard readAt callback. Keep each copy contiguous for cheap sources. */
static inline uint32_t LaiueReadWindowReadAt(void *context, uint64_t offset, void *bytes,
                                             uint32_t count)
{
    return LaiueReadWindowReadAtEx(context, offset, bytes, count, false);
}
