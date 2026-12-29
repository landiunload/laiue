#include "platform/system.h"
#include "test_runtime.h"

#include <string.h>

static uint32_t liveBlocks;
static uint32_t started;
static uint32_t joined;
static uint32_t limit;

static void *Allocate(size_t size, bool zero)
{
    void *block = PlatformAllocate(size, zero);
    if (block)
    {
        ++liveBlocks;
        if (!zero)
            memset(block, 0xa5, size);
    }
    return block;
}

static void Release(void *block)
{
    if (block)
        --liveBlocks;
    PlatformFree(block);
}

static bool Start(PlatformThread *thread, PlatformThreadEntry entry, void *context)
{
    if (started == limit || !PlatformThreadStart(thread, entry, context))
        return false;
    ++started;
    return true;
}

static void Join(PlatformThread *thread)
{
    PlatformThreadJoin(thread);
    ++joined;
}

/* The worker and synchronization primitives are real. Only creation can fail. */
#define PlatformAllocate Allocate
#define PlatformFree Release
#define PlatformThreadStart Start
#define PlatformThreadJoin Join
#include "task/task_queue.c"

LAIUE_TEST_ENTRY(TaskQueueStartEntry)
{
    for (limit = 0u; limit < 3u; ++limit)
    {
        started = joined = 0u;
        if (LaiueTaskQueueCreateWithCompletions(3u, 32u) || started != limit || joined != started ||
            liveBlocks)
        {
            LaiueTestRuntimeWrite("failed startup left workers or storage behind\n");
            LaiueTestRuntimeExit(1);
        }
    }

    /* Even an exact match for bytes left by the allocator is not a ticket. */
    started = joined = 0u;
    LaiueTaskQueue *queue = LaiueTaskQueueCreate(1u, LAIUE_TASK_QUEUE_MAX_CAPACITY);
    const uint64_t stale = UINT64_C(0xa5a5a5a5a5a5a5a5);
    uint32_t result = 123u;
    if (!queue || LaiueTaskQueueCancel(queue, stale) != LAIUE_TASK_QUEUE_INVALID ||
        LaiueTaskQueueTake(queue, stale, &result) != LAIUE_TASK_QUEUE_INVALID || result != 123u)
    {
        LaiueTestRuntimeWrite("unused slot accepted a stale ticket\n");
        LaiueTestRuntimeExit(1);
    }
    LaiueTaskQueueDestroy(queue);
    if (started != 1u || joined != 1u || liveBlocks)
        LaiueTestRuntimeExit(1);
    LAIUE_TEST_SUCCESS();
}
