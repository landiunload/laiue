#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* The sink must consume all bytes synchronously or return false. It may
 * already have written a prefix on failure. Never retry that block. */
typedef bool (*LaiueWriteSinkFn)(void *context, const void *bytes, size_t size);

typedef struct LaiueWriteBuffer
{
    LaiueWriteSinkFn sink;
    void *context;
    uint8_t *storage;
    size_t capacity;
    size_t used;
    bool busy;
} LaiueWriteBuffer;

static inline bool LaiueWriteBufferOverlap(const void *a, size_t an, const void *b, size_t bn)
{
    const uintptr_t x = (uintptr_t)a;
    const uintptr_t y = (uintptr_t)b;
    return x <= y ? y - x < an : x - y < bn;
}

/* Start with LaiueWriteBuffer buffer = {0}. One owner. Keep the control
 * block, storage and input disjoint. Init borrows storage and context.
 * NULL, 0 selects direct output. Reinitializing discards pending bytes
 * and clears any sink error. Calls from within this sink are rejected. */
static inline bool LaiueWriteBufferInit(LaiueWriteBuffer *buffer, void *storage, size_t capacity,
                                        LaiueWriteSinkFn sink, void *context)
{
    if (!buffer || buffer->busy || !sink ||
        (capacity && (!storage || capacity > UINTPTR_MAX - (uintptr_t)storage ||
                      LaiueWriteBufferOverlap(buffer, sizeof(*buffer), storage, capacity))))
        return false;
    *buffer = (LaiueWriteBuffer){
        .sink = sink,
        .context = context,
        .storage = storage,
        .capacity = capacity,
    };
    return true;
}

/* Internal dispatch after the caller has checked the range and ordering. */
static inline bool LaiueWriteBufferEmitInternal(LaiueWriteBuffer *buffer, const void *bytes,
                                                size_t size)
{
    if (!buffer || !buffer->sink || buffer->busy)
        return false;
    buffer->busy = true;
    const bool ok = buffer->sink(buffer->context, bytes, size);
    buffer->busy = false;
    if (!ok)
        buffer->sink = NULL;
    return ok;
}

/* Flush before releasing the storage or closing the sink. This passes
 * pending bytes to the sink but does not request durable storage. */
static inline bool LaiueWriteBufferFlush(LaiueWriteBuffer *buffer)
{
    if (!buffer || !buffer->sink || buffer->busy)
        return false;
    const size_t size = buffer->used;
    buffer->used = 0u;
    return !size || LaiueWriteBufferEmitInternal(buffer, buffer->storage, size);
}

/* Pass &buffer as context when using Write as a callback. Successful writes
 * can remain buffered. A sink error stops all writes and flushes. */
static inline bool LaiueWriteBufferWrite(void *context, const void *bytes, size_t size)
{
    LaiueWriteBuffer *buffer = (LaiueWriteBuffer *)context;
    if (!buffer || !buffer->sink || buffer->busy)
        return false;
    if (!size)
        return true;
    const size_t capacity = buffer->capacity;
    if (!bytes || size > UINTPTR_MAX - (uintptr_t)bytes ||
        LaiueWriteBufferOverlap(buffer, sizeof(*buffer), bytes, size) ||
        (capacity && LaiueWriteBufferOverlap(buffer->storage, capacity, bytes, size)))
        return false;

    if (size >= capacity)
        return (!buffer->used || LaiueWriteBufferFlush(buffer)) &&
               LaiueWriteBufferEmitInternal(buffer, bytes, size);

    const size_t remaining = capacity - buffer->used;
    if (size >= remaining)
    {
        memcpy(buffer->storage + buffer->used, bytes, remaining);
        buffer->used = capacity;
        if (!LaiueWriteBufferFlush(buffer))
            return false;
        if (size == remaining)
            return true;
        bytes = (const uint8_t *)bytes + remaining;
        size -= remaining;
    }
    memcpy(buffer->storage + buffer->used, bytes, size);
    buffer->used += size;
    return true;
}
