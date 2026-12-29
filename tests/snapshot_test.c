#include "snapshot/snapshot_service.h"
#include "platform/system.h"
#include "test_runtime.h"

#define CHECK(condition)                                                                           \
    do                                                                                             \
    {                                                                                              \
        if (!(condition))                                                                          \
        {                                                                                          \
            LaiueTestRuntimeWrite(                                                                 \
                "Snapshot failed at line " LAIUE_TEST_STRINGIFY(__LINE__) " " #condition "\n");    \
            LaiueTestRuntimeExit(1);                                                               \
        }                                                                                          \
    } while (0)

static void Arguments(void)
{
    const LaiueSnapshotServiceV1 *api = LaiueSnapshotGetStaticServiceV1();
    CHECK(api && api->structSize >= sizeof(*api));
    CHECK(api->abiVersion == LAIUE_SNAPSHOT_SERVICE_ABI_VERSION_1);
    CHECK(api->create && api->destroy && api->beginWrite);
    CHECK(api->publish && api->cancel && api->read);
    CHECK(api->create(0u) == NULL);
    CHECK(api->create(64u * 1024u * 1024u + 1u) == NULL);
    CHECK(api->create(UINT32_MAX) == NULL);
    CHECK(api->beginWrite(NULL) == NULL);
    CHECK(api->publish(NULL) == 0u && api->cancel(NULL) == 0u);
    uint32_t updated = UINT32_MAX;
    CHECK(api->read(NULL, &updated) == NULL && updated == 0u);
    api->destroy(NULL);

    LaiueSnapshot *snapshot = api->create(1u);
    CHECK(snapshot != NULL);
    api->destroy(snapshot);

    snapshot = api->create(3u);
    CHECK(snapshot != NULL);
    CHECK(api->publish(snapshot) == 0u && api->cancel(snapshot) == 0u);
    uint8_t *block = api->beginWrite(snapshot);
    CHECK(block != NULL && api->beginWrite(snapshot) == NULL);
    block[0] = 7u;
    updated = UINT32_MAX;
    CHECK(api->read(snapshot, &updated) == NULL && updated == 0u);
    CHECK(api->cancel(snapshot) == 1u && api->cancel(snapshot) == 0u);
    CHECK(api->publish(snapshot) == 0u && api->read(snapshot, NULL) == NULL);

    block = api->beginWrite(snapshot);
    CHECK(block != NULL);
    block[0] = 11u;
    block[1] = 22u;
    block[2] = 33u;
    CHECK(api->publish(snapshot) == 1u && api->publish(snapshot) == 0u);
    CHECK(api->cancel(snapshot) == 0u);
    uint8_t *discarded = api->beginWrite(snapshot);
    CHECK(discarded != NULL && discarded != block);
    discarded[0] = 99u;
    CHECK(api->cancel(snapshot) == 1u);
    const uint8_t *value = api->read(snapshot, NULL);
    CHECK(value == block && value[0] == 11u && value[1] == 22u && value[2] == 33u);
    updated = UINT32_MAX;
    CHECK(api->read(snapshot, &updated) == value && updated == 0u);
    api->destroy(snapshot);
}

#define WORDS 129u /* A stride of exactly the payload size would misalign the next slot. */
#define PAUSE_AT 4096u
#define LAST 65536u

typedef struct Transfer
{
    LaiueSnapshot *snapshot;
    volatile uint32_t phase;
} Transfer;

static void Await(const Transfer *transfer, uint32_t phase)
{
    const uint64_t deadline = PlatformMonotonicMilliseconds() + 10000u;
    while (PlatformAtomicLoadU32Acquire(&transfer->phase) != phase)
    {
        CHECK(PlatformMonotonicMilliseconds() < deadline);
        PlatformCpuRelax();
    }
}

static uint32_t Writer(void *context)
{
    Transfer *transfer = context;
    uintptr_t first = 0u;
    uintptr_t second = 0u;
    for (uint32_t sequence = 1u; sequence <= LAST; ++sequence)
    {
        uint32_t *frame = LaiueSnapshotBeginWrite(transfer->snapshot);
        const uintptr_t address = (uintptr_t)frame;
        CHECK(frame != NULL && address % 64u == 0u);
        if (sequence == 1u)
            first = address;
        if (sequence == 2u)
            second = address;
        /* The reader holds the first slot. Publish via both other slots. */
        if (sequence > 1u && sequence <= PAUSE_AT + 1u)
            CHECK(address != first);
        if (sequence == 3u)
            CHECK(address != second);
        frame[0] = sequence;
        if (sequence == PAUSE_AT + 1u)
        {
            /* Leave a partially written frame while the reader catches up. */
            PlatformAtomicStoreU32Release(&transfer->phase, 3u);
            Await(transfer, 4u);
        }
        for (uint32_t i = 1u; i < WORDS; ++i)
            frame[i] = sequence + i;
        CHECK(LaiueSnapshotPublish(transfer->snapshot) == 1u);
        if (sequence == 1u)
        {
            PlatformAtomicStoreU32Release(&transfer->phase, 1u);
            Await(transfer, 2u);
        }
    }
    return 0u;
}

static void CheckFrame(const uint32_t *frame, uint32_t sequence)
{
    CHECK((uintptr_t)frame % 64u == 0u);
    for (uint32_t i = 0u; i < WORDS; ++i)
        CHECK(frame[i] == sequence + i);
}

static void Concurrent(void)
{
    Transfer transfer = {LaiueSnapshotCreate(WORDS * sizeof(uint32_t)), 0u};
    CHECK(transfer.snapshot != NULL);
    PlatformThread thread;
    CHECK(PlatformThreadStart(&thread, Writer, &transfer));
    Await(&transfer, 1u);
    uint32_t updated = 0u;
    const uint32_t *held = LaiueSnapshotRead(transfer.snapshot, &updated);
    CHECK(held != NULL && updated == 1u);
    CheckFrame(held, 1u);
    PlatformAtomicStoreU32Release(&transfer.phase, 2u);

    Await(&transfer, 3u);
    CheckFrame(held, 1u);
    updated = 0u;
    const uint32_t *latest = LaiueSnapshotRead(transfer.snapshot, &updated);
    CHECK(latest != NULL && updated == 1u);
    CheckFrame(latest, PAUSE_AT);
    CHECK(LaiueSnapshotRead(transfer.snapshot, &updated) == latest && updated == 0u);
    PlatformAtomicStoreU32Release(&transfer.phase, 4u);

    const uint64_t deadline = PlatformMonotonicMilliseconds() + 10000u;
    uint32_t previous = PAUSE_AT;
    while (previous != LAST)
    {
        CHECK(PlatformMonotonicMilliseconds() < deadline);
        updated = UINT32_MAX;
        const uint32_t *frame = LaiueSnapshotRead(transfer.snapshot, &updated);
        CHECK(frame != NULL);
        const uint32_t sequence = frame[0];
        CHECK(sequence >= previous && sequence <= LAST);
        CHECK(updated == (sequence > previous ? 1u : 0u));
        CheckFrame(frame, sequence);
        previous = sequence;
    }
    PlatformThreadJoin(&thread);
    latest = LaiueSnapshotRead(transfer.snapshot, &updated);
    CHECK(latest != NULL && updated == 0u);
    CheckFrame(latest, LAST);
    LaiueSnapshotDestroy(transfer.snapshot);
}

LAIUE_TEST_ENTRY(SnapshotTestEntryPoint)
{
    Arguments();
    Concurrent();
    LAIUE_TEST_SUCCESS();
}
