#include "platform/system.h"
#include "test_runtime.h"

#include <string.h>

static uint32_t attempts;
static uint32_t live;
static bool refuse;

static void *Allocate(size_t size, bool zero)
{
    ++attempts;
    if (refuse)
        return NULL;
    void *block = PlatformAllocate(size, zero);
    if (block)
    {
        ++live;
        if (!zero)
            memset(block, 0xa5, size);
    }
    return block;
}

static void Release(void *block)
{
    if (block)
        --live;
    PlatformFree(block);
}

/* No public allocator hooks. This copy also exercises the adapter CAS path. */
#define PlatformAllocate Allocate
#define PlatformFree Release
#include "channel/channel.c"
#include "snapshot/snapshot.c"

LAIUE_TEST_ENTRY(HandoffStorageEntryPoint)
{
    refuse = true;
    if (LaiueChannelCreate(1u, 1u) || LaiueSnapshotCreate(1u) || attempts != 2u || live)
        LaiueTestRuntimeExit(1);

    refuse = false;
    LaiueChannel *channel = LaiueChannelCreate(1u, sizeof(uint32_t));
    LaiueSnapshot *snapshot = LaiueSnapshotCreate(sizeof(uint32_t));
    if (!channel || !snapshot || attempts != 4u || live != 2u)
        LaiueTestRuntimeExit(1);
    refuse = true;
    for (uint32_t i = 0u; i < 128u; ++i)
    {
        uint32_t *slot = LaiueSnapshotBeginWrite(snapshot);
        if (!slot || LaiueChannelWrite(channel, &i, 1u) != 1u ||
            LaiueChannelRead(channel, slot, 1u) != 1u || !LaiueSnapshotPublish(snapshot))
            LaiueTestRuntimeExit(1);
        const uint32_t *current = LaiueSnapshotRead(snapshot, NULL);
        if (!current || *current != i)
            LaiueTestRuntimeExit(1);
    }
    LaiueSnapshotDestroy(snapshot);
    LaiueChannelDestroy(channel);
    if (live || attempts != 4u)
        LaiueTestRuntimeExit(1);
    LAIUE_TEST_SUCCESS();
}
