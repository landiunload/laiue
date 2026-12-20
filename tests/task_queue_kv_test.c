#include "kv/kv.h"
#include "platform/system.h"
#include "task/task_queue.h"
#include "test_runtime.h"

#include <string.h>

#define CHECK(condition)                                                                           \
    do                                                                                             \
    {                                                                                              \
        if (!(condition))                                                                          \
        {                                                                                          \
            LaiueTestRuntimeWrite("Queued KV check failed at line " LAIUE_TEST_STRINGIFY(          \
                __LINE__) " " #condition "\n");                                                    \
            LaiueTestRuntimeExit(1);                                                               \
        }                                                                                          \
    } while (0)

static char path[] = "queued_kv_00000000000000000000000000000000";
static const LaiueJournalServiceV1 *journal;
static volatile uint32_t gate;

typedef struct Writer
{
    LaiueJournalServiceV1 provider;
    LaiueKv *store;
} Writer;

static void WaitFor(uint32_t stage)
{
    const uint64_t deadline = PlatformMonotonicMilliseconds() + 10000u;
    while (PlatformAtomicLoadU32Acquire(&gate) != stage)
    {
        CHECK(PlatformMonotonicMilliseconds() < deadline);
        PlatformSleepMilliseconds(1u);
    }
}

static uint32_t SlowAppend(LaiueJournal *log, uint64_t previous, const void *bytes, uint32_t size)
{
    /* Let the marker and initial insert through. Hold the update until the
     * caller has completed its non-blocking operations. */
    if (previous == 2u)
    {
        PlatformAtomicStoreU32Release(&gate, 1u);
        WaitFor(2u);
    }
    return journal->append(log, previous, bytes, size);
}

static uint32_t Save(void *context)
{
    Writer *writer = context;
    const LaiueKvMutation initial = {LAIUE_KV_INSERT, {"key", 3u}, {"old", 3u}, 0u};
    const LaiueKvMutation update = {LAIUE_KV_UPDATE, {"key", 3u}, {"saved", 5u}, 1u};
    CHECK(LaiueKvCreate(&writer->provider, path, &writer->store) == LAIUE_JOURNAL_OK);
    CHECK(LaiueKvCommit(writer->store, 0u, &initial, 1u) == LAIUE_JOURNAL_OK);
    return LaiueKvCommit(writer->store, 1u, &update, 1u);
}

static uint32_t StaleEdit(void *context)
{
    Writer *writer = context;
    /* The commit number is current, but the edit was based on version 1. */
    const LaiueKvMutation stale = {LAIUE_KV_UPDATE, {"key", 3u}, {"stale", 5u}, 1u};
    CHECK(LaiueKvSequence(writer->store) == 2u);
    const uint32_t result = LaiueKvCommit(writer->store, 2u, &stale, 1u);
    LaiueKvClose(writer->store);
    writer->store = NULL;
    return result;
}

static uint32_t Finish(LaiueTaskQueue *queue, uint64_t ticket)
{
    const uint64_t deadline = PlatformMonotonicMilliseconds() + 10000u;
    uint32_t result = UINT32_MAX;
    for (;;)
    {
        const uint32_t status = LaiueTaskQueueTake(queue, ticket, &result);
        if (status == LAIUE_TASK_QUEUE_OK)
            return result;
        CHECK(status == LAIUE_TASK_QUEUE_PENDING && PlatformMonotonicMilliseconds() < deadline);
        PlatformSleepMilliseconds(1u);
    }
}

LAIUE_TEST_ENTRY(TaskQueueKvTestEntry)
{
    uint8_t random[32];
    CHECK(PlatformRandomBytes(random, sizeof(random)));
    for (size_t i = 0u; i < sizeof(random); ++i)
        path[sizeof(path) - 2u - i] = "0123456789abcdef"[random[i] & 15u];
    journal = LaiueJournalGetStaticServiceV1();
    CHECK(journal && journal->append);
    Writer writer = {.provider = *journal};
    writer.provider.append = SlowAppend;
    LaiueTaskQueue *queue = LaiueTaskQueueCreate(1u, 2u);
    CHECK(queue);
    uint64_t save, edit;
    CHECK(LaiueTaskQueueSubmit(queue, Save, &writer, &save) == LAIUE_TASK_QUEUE_OK);
    WaitFor(1u);

    /* Only the worker touches the live store. The UI can keep polling,
     * submit a second job and request a drain even during a slow write. */
    uint32_t result = UINT32_MAX;
    CHECK(LaiueTaskQueueTake(queue, save, &result) == LAIUE_TASK_QUEUE_PENDING);
    CHECK(LaiueTaskQueueCancel(queue, save) == LAIUE_TASK_QUEUE_BUSY);
    CHECK(LaiueTaskQueueSubmit(queue, StaleEdit, &writer, &edit) == LAIUE_TASK_QUEUE_OK);
    CHECK(LaiueTaskQueueTake(queue, edit, &result) == LAIUE_TASK_QUEUE_PENDING);
    LaiueTaskQueueStop(queue);
    CHECK(LaiueTaskQueueTake(queue, save, &result) == LAIUE_TASK_QUEUE_PENDING);
    PlatformAtomicStoreU32Release(&gate, 2u);
    CHECK(Finish(queue, save) == LAIUE_JOURNAL_OK);
    CHECK(Finish(queue, edit) == LAIUE_JOURNAL_CONFLICT);
    LaiueTaskQueueDestroy(queue);

    LaiueKv *reopened = NULL;
    CHECK(LaiueKvOpen(journal, path, 2u, &reopened) == LAIUE_JOURNAL_OK);
    CHECK(LaiueKvSequence(reopened) == 2u);
    LaiueKvSlice value;
    uint64_t version;
    CHECK(LaiueKvGet(reopened, (LaiueKvSlice){"key", 3u}, &value, &version) == LAIUE_JOURNAL_OK);
    CHECK(version == 2u && value.size == 5u && value.data && !memcmp(value.data, "saved", 5u));
    LaiueKvClose(reopened);
    CHECK(PlatformFileDeleteUtf8(path));
    LAIUE_TEST_SUCCESS();
}
