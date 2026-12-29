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

/* Directly usable as a readAt callback. Empty ranges through EOF succeed.
 * An out-of-bounds request never touches the destination or invokes readAt. */
static inline uint32_t LaiueReadWindowReadAt(void *context, uint64_t offset, void *bytes,
                                             uint32_t count)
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

    /* A backward scan would miss on every forward fill. Include the last
     * endpoint and read towards zero. The gap check keeps offset in range. */
    uint64_t start = offset;
    uint64_t remaining = window->sizeBytes - offset;
    if (window->next < previousEnd)
    {
        start = previousEnd > capacity ? previousEnd - capacity : 0u;
        remaining = previousEnd - start;
    }
    const uint32_t fetch = remaining < capacity ? (uint32_t)remaining : capacity;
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
