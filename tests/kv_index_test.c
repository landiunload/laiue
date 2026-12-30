/* Only the KV implementation uses these counting allocators. The in-memory
 * journal acknowledges appends without allocating or touching the disk. */
#include "kv/kv.h"
#include "platform/system.h"
#include "test_runtime.h"

#include <string.h>

#define CHECK(condition)                                                                           \
    do                                                                                             \
    {                                                                                              \
        if (!(condition))                                                                          \
        {                                                                                          \
            LaiueTestRuntimeWrite("KV index check failed at line " LAIUE_TEST_STRINGIFY(           \
                __LINE__) " " #condition "\n");                                                    \
            LaiueTestRuntimeExit(1);                                                               \
        }                                                                                          \
    } while (0)

static uint32_t calls, failAt, live;
static bool rejectAppend;
static size_t limitBytes;
static uint32_t restricted;

void *KvIndexAllocate(size_t size, bool zero)
{
    if (++calls == failAt)
        return NULL;
    if (limitBytes && size > limitBytes)
    {
        ++restricted;
        return NULL;
    }
    void *result = PlatformAllocate(size, zero);
    CHECK(result != NULL);
    ++live;
    return result;
}

void KvIndexFree(void *memory)
{
    if (!memory)
        return;
    CHECK(live > 0u);
    --live;
    PlatformFree(memory);
}

static struct LaiueJournal
{
    uint64_t sequence;
} journal;

static uint32_t Create(const char *path, uint32_t limit, LaiueJournal **out)
{
    CHECK(path && limit == LAIUE_KV_MAX_PACKET);
    journal.sequence = 0u;
    *out = &journal;
    return LAIUE_JOURNAL_OK;
}

static uint32_t Open(const char *path, uint32_t limit, uint64_t minimum, LaiueJournal **out)
{
    (void)path;
    (void)limit;
    (void)minimum;
    (void)out;
    return LAIUE_JOURNAL_UNSUPPORTED;
}

static uint32_t Replay(LaiueJournal *log, LaiueJournalVisitor visitor, void *context)
{
    (void)log;
    (void)visitor;
    (void)context;
    return LAIUE_JOURNAL_UNSUPPORTED;
}

static void Close(LaiueJournal *log)
{
    CHECK(log == &journal);
}

static uint64_t Sequence(const LaiueJournal *log)
{
    return log->sequence;
}

static uint32_t Append(LaiueJournal *log, uint64_t previous, const void *bytes, uint32_t size)
{
    CHECK(log->sequence == previous && bytes && size && !failAt);
    if (rejectAppend)
        return LAIUE_JOURNAL_OUT_OF_MEMORY;
    ++log->sequence;
    return LAIUE_JOURNAL_OK;
}

static const LaiueJournalServiceV1 provider = {
    .structSize = LAIUE_JOURNAL_SERVICE_V1_BASE_SIZE,
    .abiVersion = LAIUE_JOURNAL_SERVICE_ABI_VERSION_1,
    .create = Create,
    .open = Open,
    .close = Close,
    .sequence = Sequence,
    .append = Append,
    .replay = Replay,
};

#define ROWS (8u * LAIUE_KV_MAX_BATCH)
static uint8_t keys[ROWS][2];
static uint64_t versions[ROWS];
static const void *savedKeys[ROWS], *savedValues[ROWS];

/* Keep the per-commit scratch array out of the no-CRT test entry's frame under LTO. */
#if defined(_MSC_VER)
__declspec(noinline)
#elif defined(__GNUC__)
__attribute__((noinline))
#endif
static uint32_t Insert(LaiueKv *store, uint32_t i)
{
    const LaiueKvSlice key = {keys[i], sizeof(keys[i])};
    const LaiueKvMutation insert = {LAIUE_KV_INSERT, key, key, 0u};
    const uint64_t version = journal.sequence;
    const uint32_t status = LaiueKvCommit(store, version - 1u, &insert, 1u);
    if (status == LAIUE_JOURNAL_OK)
        versions[i] = version;
    return status;
}

static bool Visit(void *context, LaiueKvSlice key, LaiueKvSlice value, uint64_t version)
{
    const uint32_t i = (*(uint32_t *)context)++;
    CHECK(i < ROWS && version == versions[i]);
    CHECK(key.size == sizeof(keys[i]) && !memcmp(key.data, keys[i], key.size));
    CHECK(value.size == key.size && !memcmp(value.data, keys[i], value.size));
    if (savedKeys[i])
        CHECK(key.data == savedKeys[i] && value.data == savedValues[i]);
    savedKeys[i] = key.data;
    savedValues[i] = value.data;
    return true;
}

static void Verify(LaiueKv *store, uint32_t count, bool unchanged)
{
    uint32_t seen = 0u;
    if (!unchanged)
        memset((void *)savedKeys, 0, sizeof(savedKeys));
    CHECK(LaiueKvSequence(store) == count && journal.sequence == count + 1u);
    CHECK(LaiueKvVisit(store, (LaiueKvSlice){0}, Visit, &seen) == LAIUE_JOURNAL_OK);
    CHECK(seen == count);
    for (uint32_t i = 0u; i <= count && i < ROWS; ++i)
    {
        const LaiueKvSlice key = {keys[i], sizeof(keys[i])};
        LaiueKvSlice value;
        uint64_t version;
        const uint32_t status = LaiueKvGet(store, key, &value, &version);
        if (i == count)
            CHECK(status == LAIUE_JOURNAL_MISSING);
        else
            CHECK(status == LAIUE_JOURNAL_OK && value.data == savedValues[i] &&
                  value.size == key.size && version == versions[i]);
    }
}

LAIUE_TEST_ENTRY(KvIndexTestEntry)
{
    LaiueKv *store = NULL;
    CHECK(LaiueKvCreate(&provider, "memory", &store) == LAIUE_JOURNAL_OK);
    /* Locate a growth boundary without assuming an initial capacity or growth factor. */
    uint32_t peak = 0u, boundary = 0u, spare = 0u;
    calls = 0u;
    for (uint32_t i = 0u; i < ROWS; ++i)
    {
        keys[i][0] = (uint8_t)(i >> 8u);
        keys[i][1] = (uint8_t)i;
        const uint32_t before = calls;
        CHECK(Insert(store, i) == LAIUE_JOURNAL_OK);
        if (i && !spare && calls - before < peak)
            spare = i;
        if (i && calls - before > peak)
        {
            peak = calls - before;
            boundary = i;
        }
    }
    const uint32_t total = calls;
    Verify(store, ROWS, false);
    LaiueKvClose(store);
    CHECK(!live && boundary);

    /* Recreate the same pre-commit state for every fault, including an
     * append rejection after all allocations succeeded. */
    for (uint32_t fault = 1u; fault <= peak + 1u; ++fault)
    {
        CHECK(LaiueKvCreate(&provider, "memory", &store) == LAIUE_JOURNAL_OK);
        for (uint32_t i = 0u; i < boundary; ++i)
            CHECK(Insert(store, i) == LAIUE_JOURNAL_OK);
        Verify(store, boundary, false);
        calls = 0u;
        rejectAppend = fault > peak;
        failAt = rejectAppend ? 0u : fault;
        CHECK(Insert(store, boundary) == LAIUE_JOURNAL_OUT_OF_MEMORY);
        rejectAppend = false;
        failAt = 0u;
        Verify(store, boundary, true);
        CHECK(Insert(store, boundary) == LAIUE_JOURNAL_OK);
        Verify(store, boundary + 1u, false);
        LaiueKvClose(store);
        CHECK(!live);
    }
    CHECK(total * 10u < ROWS * 22u);
    CHECK(spare > 1u);
    for (uint32_t reverse = 0u; reverse < 2u; ++reverse)
    {
        CHECK(LaiueKvCreate(&provider, "memory", &store) == LAIUE_JOURNAL_OK);
        for (uint32_t i = 0u; i < spare; ++i)
            CHECK(Insert(store, reverse ? spare - i - 1u : i) == LAIUE_JOURNAL_OK);
        Verify(store, spare, false);
        /* A rejected append must not shift either side of the live index. */
        const uint8_t gap[] = {0, 0, 1};
        const LaiueKvMutation middle = {LAIUE_KV_INSERT, {gap, sizeof(gap)}, {0}, 0u};
        rejectAppend = true;
        CHECK(LaiueKvCommit(store, spare, &middle, 1u) == LAIUE_JOURNAL_OUT_OF_MEMORY);
        rejectAppend = false;
        Verify(store, spare, true);
        LaiueKvClose(store);
        CHECK(!live);
    }

    /* A larger reservation may fail even when the exact index fits. */
    CHECK(LaiueKvCreate(&provider, "memory", &store) == LAIUE_JOURNAL_OK);
    for (uint32_t i = 0u; i < ROWS; ++i)
    {
        if (i >= 16u)
            limitBytes = (i + 1u) * sizeof(void *);
        CHECK(Insert(store, i) == LAIUE_JOURNAL_OK);
    }
    CHECK(restricted > 0u);
    Verify(store, ROWS, false);
    LaiueKvClose(store);
    CHECK(!live);
    LAIUE_TEST_SUCCESS();
}
