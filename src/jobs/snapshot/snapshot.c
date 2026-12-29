#include "snapshot/snapshot.h"
#include "platform/atomic_exchange.h"

#define READY 4u
#define SLOT_MASK 3u
#define ALIGNMENT 64u

/* Separate the exchange word, each endpoint and the shared geometry by
 * 64 bytes. Acquiring a new front should not invalidate the writer's
 * frequently read base and stride on machines with 64-byte cache lines. */
struct LaiueSnapshot
{
    volatile uint32_t middle;
    uint32_t padding[15];
    uint32_t back;
    bool writing;
    uint32_t writerPadding[14];
    uint32_t front;
    bool readable;
    uint32_t readerPadding[14];
    unsigned char *slots;
    size_t stride;
};

LaiueSnapshot *LaiueSnapshotCreate(uint32_t bytes)
{
    if (!bytes || bytes > 64u * 1024u * 1024u)
        return NULL;

    const size_t mask = ALIGNMENT - 1u;
    const size_t stride = (bytes + mask) & ~mask;
    LaiueSnapshot *snapshot = PlatformAllocate(sizeof(*snapshot) + mask + 3u * stride, false);
    if (snapshot)
    {
        const uintptr_t base = (uintptr_t)(snapshot + 1);
        *snapshot = (LaiueSnapshot){.middle = 2u,
                                    .front = 1u,
                                    .stride = stride,
                                    .slots = (unsigned char *)((base + mask) & ~mask)};
    }
    return snapshot;
}

void LaiueSnapshotDestroy(LaiueSnapshot *snapshot)
{
    PlatformFree(snapshot);
}

void *LaiueSnapshotBeginWrite(LaiueSnapshot *snapshot)
{
    if (!snapshot || snapshot->writing)
        return NULL;
    snapshot->writing = true;
    return snapshot->slots + snapshot->back * snapshot->stride;
}

uint32_t LaiueSnapshotPublish(LaiueSnapshot *snapshot)
{
    if (!snapshot || !snapshot->writing)
        return 0u;
    /* Each exchange releases one private slot and acquires the old middle
     * slot. A slow reader keeps its front, even if the writer laps it. */
    snapshot->back =
        PlatformAtomicExchangeU32(&snapshot->middle, snapshot->back | READY) & SLOT_MASK;
    snapshot->writing = false;
    return 1u;
}

uint32_t LaiueSnapshotCancel(LaiueSnapshot *snapshot)
{
    if (!snapshot || !snapshot->writing)
        return 0u;
    snapshot->writing = false;
    return 1u;
}

const void *LaiueSnapshotRead(LaiueSnapshot *snapshot, uint32_t *updated)
{
    if (updated)
        *updated = 0u;
    if (!snapshot)
        return NULL;
    /* Only the reader can clear READY. A racing publish can only replace
     * the middle slot with a newer complete state before this exchange. */
    if (PlatformAtomicLoadU32Acquire(&snapshot->middle) & READY)
    {
        snapshot->front = PlatformAtomicExchangeU32(&snapshot->middle, snapshot->front) & SLOT_MASK;
        snapshot->readable = true;
        if (updated)
            *updated = 1u;
    }
    return snapshot->readable ? snapshot->slots + snapshot->front * snapshot->stride : NULL;
}
