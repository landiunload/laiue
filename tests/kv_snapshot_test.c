#include "kv/kv_service.h"
#include "platform/system.h"
#include "test_runtime.h"

#include <stddef.h>
#include <string.h>

#define CHECK(condition)                                                                           \
    do                                                                                             \
    {                                                                                              \
        if (!(condition))                                                                          \
        {                                                                                          \
            LaiueTestRuntimeWrite("KV snapshot check failed at line " LAIUE_TEST_STRINGIFY(        \
                __LINE__) " " #condition "\n");                                                    \
            LaiueTestRuntimeExit(1);                                                               \
        }                                                                                          \
    } while (0)

static char source[] = "kv_source_00000000000000000000000000000000";
static char backup[] = "kv_backup_00000000000000000000000000000000";
static char repeat[] = "kv_repeat_00000000000000000000000000000000";
static const LaiueJournalServiceV1 *journal;
static const LaiueKvServiceV1 *kv;
static volatile uint32_t gate;

typedef struct Copy
{
    LaiueJournalSnapshot *snapshot;
    uint32_t checks;
    uint32_t result;
} Copy;

static void WaitFor(uint32_t stage)
{
    const uint64_t deadline = PlatformMonotonicMilliseconds() + 10000u;
    while (PlatformAtomicLoadU32Acquire(&gate) != stage)
    {
        CHECK(PlatformMonotonicMilliseconds() < deadline);
        PlatformSleepMilliseconds(1u);
    }
}

static bool PauseCopy(void *context)
{
    Copy *copy = context;
    if (++copy->checks == 2u)
    {
        PlatformAtomicStoreU32Release(&gate, 1u);
        WaitFor(2u);
    }
    return true;
}

static uint32_t Worker(void *context)
{
    Copy *copy = context;
    copy->result = journal->copySnapshot(copy->snapshot, backup, PauseCopy, copy);
    return 0u;
}

static bool Countdown(void *context)
{
    uint32_t *remaining = context;
    CHECK(*remaining > 0u);
    return --*remaining != 0u;
}

static void CheckMissing(const char *path)
{
    PlatformPathInformation info;
    CHECK(PlatformGetPathInformationUtf8(path, &info) && !info.exists);
}

static void Commit(LaiueKv *store, uint64_t previous, const char *value)
{
    const LaiueKvMutation mutation = {
        previous ? LAIUE_KV_UPDATE : LAIUE_KV_INSERT, {"key", 3u}, {value, 3u}, previous};
    CHECK(kv->commit(store, previous, &mutation, 1u) == LAIUE_JOURNAL_OK);
}

static void CheckDisk(const char *path, uint64_t expected, const char *text)
{
    LaiueKv *store = NULL;
    CHECK(kv->open(journal, path, expected, &store) == LAIUE_JOURNAL_OK && store);
    CHECK(kv->sequence(store) == expected);
    LaiueKvSlice value;
    uint64_t version;
    CHECK(kv->get(store, (LaiueKvSlice){"key", 3u}, &value, &version) == LAIUE_JOURNAL_OK);
    CHECK(version == expected && value.size == 3u && value.data && !memcmp(value.data, text, 3u));
    kv->close(store);
}

static void CheckLegacy(void)
{
    /* Leave live function pointers beyond the advertised size. Calling
     * those pointers would be an ABI violation on an actual old provider. */
    LaiueJournalServiceV1 legacy = *journal;
    legacy.structSize = LAIUE_JOURNAL_SERVICE_V1_BASE_SIZE;
    LaiueKv *store = NULL;
    CHECK(kv->open(&legacy, backup, 2u, &store) == LAIUE_JOURNAL_OK && store);
    LaiueJournalSnapshot *snapshot = NULL;
    CHECK(LaiueKvCapture(store, 2u, &snapshot) == LAIUE_JOURNAL_UNSUPPORTED && !snapshot);
    Commit(store, 2u, "own");
    kv->close(store);
}

LAIUE_TEST_ENTRY(KvSnapshotTestEntry)
{
    uint8_t random[32];
    CHECK(PlatformRandomBytes(random, sizeof(random)));
    for (size_t i = 0u; i < sizeof(random); ++i)
    {
        const size_t index = sizeof(source) - 2u - i;
        const char digit = "0123456789abcdef"[random[i] & 15u];
        source[index] = digit;
        backup[index] = digit;
        repeat[index] = digit;
    }
    journal = LaiueJournalGetStaticServiceV1();
    kv = LaiueKvGetStaticServiceV1();
    CHECK(journal && journal->structSize >= sizeof(*journal) && journal->capture &&
          journal->copySnapshot && journal->releaseSnapshot);
    CHECK(kv && kv->structSize >= sizeof(*kv) && kv->capture);
    LaiueKv *store = NULL;
    CHECK(kv->create(journal, source, &store) == LAIUE_JOURNAL_OK && store);
    LaiueJournalSnapshot *empty = NULL;
    CHECK(kv->capture(store, 0u, &empty) == LAIUE_JOURNAL_OK && empty);
    Commit(store, 0u, "one");
    CHECK(journal->copySnapshot(empty, repeat, NULL, NULL) == LAIUE_JOURNAL_OK);
    journal->releaseSnapshot(empty);
    LaiueKv *restored = NULL;
    CHECK(kv->open(journal, repeat, 0u, &restored) == LAIUE_JOURNAL_OK && restored);
    CHECK(kv->sequence(restored) == 0u);
    kv->close(restored);
    CHECK(PlatformFileDeleteUtf8(repeat));
    Commit(store, 1u, "two");
    Copy copy = {0};
    CHECK(kv->capture(store, 1u, &copy.snapshot) == LAIUE_JOURNAL_CONFLICT && !copy.snapshot);
    CHECK(kv->capture(store, 2u, &copy.snapshot) == LAIUE_JOURNAL_OK && copy.snapshot);

    PlatformThread thread;
    CHECK(PlatformThreadStart(&thread, Worker, &copy));
    WaitFor(1u);
    CheckMissing(backup);
    Commit(store, 2u, "new");
    Commit(store, 3u, "end");
    CHECK(kv->sequence(store) == 4u);
    PlatformAtomicStoreU32Release(&gate, 2u);
    PlatformThreadJoin(&thread);
    CHECK(copy.result == LAIUE_JOURNAL_OK && copy.checks >= 4u);
    CheckDisk(backup, 2u, "two");
    LaiueJournalSnapshot *later = NULL;
    CHECK(LaiueKvCapture(store, 4u, &later) == LAIUE_JOURNAL_OK && later);
    kv->close(store);
    LaiueJournalReleaseSnapshot(later);

    /* Releasing a newer snapshot must not drop the earlier snapshot's lock. */
    store = NULL;
    CHECK(kv->open(journal, source, 0u, &store) == LAIUE_JOURNAL_BUSY && !store);
    CheckLegacy();
    CHECK(LaiueJournalCopySnapshot(copy.snapshot, backup, NULL, NULL) == LAIUE_JOURNAL_EXISTS);
    CheckDisk(backup, 3u, "own");

    /* Cancel both during copying and at the final pre-publication check. */
    const uint32_t stops[] = {2u, copy.checks};
    for (size_t i = 0u; i < sizeof(stops) / sizeof(stops[0]); ++i)
    {
        uint32_t remaining = stops[i];
        CHECK(LaiueJournalCopySnapshot(copy.snapshot, repeat, Countdown, &remaining) ==
              LAIUE_JOURNAL_STOPPED);
        CHECK(remaining == 0u);
        CheckMissing(repeat);
    }
    CHECK(LaiueJournalCopySnapshot(copy.snapshot, repeat, NULL, NULL) == LAIUE_JOURNAL_OK);
    journal->releaseSnapshot(copy.snapshot);
    CheckDisk(repeat, 2u, "two");
    CheckDisk(source, 4u, "end");
    CHECK(PlatformFileDeleteUtf8(repeat));
    CHECK(PlatformFileDeleteUtf8(backup));
    CHECK(PlatformFileDeleteUtf8(source));
    LAIUE_TEST_SUCCESS();
}
