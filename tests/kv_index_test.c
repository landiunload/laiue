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

#define ROWS (8u * LAIUE_KV_MAX_BATCH)

static struct LaiueJournal
{
    uint64_t sequence;
    struct
    {
        size_t allocationLimit;
        uint32_t size;
        uint8_t bytes[80];
    } records[ROWS + 4u];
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
    CHECK(path && limit == LAIUE_KV_MAX_PACKET && minimum <= journal.sequence);
    *out = &journal;
    return LAIUE_JOURNAL_OK;
}

static uint32_t Replay(LaiueJournal *log, LaiueJournalVisitor visitor, void *context)
{
    for (uint32_t i = 0u; i < log->sequence; ++i)
    {
        /* Replay each batch under its original allocation ceiling. */
        limitBytes = log->records[i].allocationLimit;
        const bool ok = visitor(context, i + 1u, log->records[i].bytes, log->records[i].size);
        limitBytes = 0u;
        if (!ok)
            return LAIUE_JOURNAL_STOPPED;
    }
    return LAIUE_JOURNAL_OK;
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
    CHECK(previous < ROWS + 4u && size <= sizeof(log->records[0].bytes));
    log->records[previous].allocationLimit = limitBytes;
    log->records[previous].size = size;
    memcpy(log->records[previous].bytes, bytes, size);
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

static uint8_t keys[ROWS][2];
static uint64_t versions[ROWS];
static uint32_t values[ROWS];
static const void *savedKeys[ROWS], *savedValues[ROWS];

static LaiueKvSlice KeyAt(uint32_t i)
{
    return (LaiueKvSlice){keys[i], sizeof(keys[i])};
}

/* Keep the per-commit scratch array out of the no-CRT test entry's frame under LTO. */
#if defined(_MSC_VER)
__declspec(noinline)
#elif defined(__GNUC__)
__attribute__((noinline))
#endif
static uint32_t Commit(LaiueKv *store, uint64_t previous, const LaiueKvMutation *changes,
                       uint32_t count)
{
    return LaiueKvCommit(store, previous, changes, count);
}

static uint32_t Insert(LaiueKv *store, uint32_t i)
{
    const LaiueKvSlice key = KeyAt(i);
    const LaiueKvMutation insert = {LAIUE_KV_INSERT, key, key, 0u};
    const uint64_t version = journal.sequence;
    const uint32_t status = Commit(store, version - 1u, &insert, 1u);
    if (status == LAIUE_JOURNAL_OK)
    {
        versions[i] = version;
        values[i] = i;
    }
    return status;
}

static bool Visit(void *context, LaiueKvSlice key, LaiueKvSlice value, uint64_t version)
{
    uint32_t i = *(uint32_t *)context;
    while (i < ROWS && !versions[i])
        ++i;
    *(uint32_t *)context = i + 1u;
    CHECK(i < ROWS && version == versions[i]);
    CHECK(key.size == sizeof(keys[i]) && !memcmp(key.data, keys[i], key.size));
    CHECK(value.size == key.size && !memcmp(value.data, keys[values[i]], value.size));
    if (savedKeys[i])
        CHECK(key.data == savedKeys[i] && value.data == savedValues[i]);
    savedKeys[i] = key.data;
    savedValues[i] = value.data;
    return true;
}

static void VerifyAt(LaiueKv *store, uint32_t count, uint64_t sequence, bool unchanged)
{
    uint32_t seen = 0u;
    if (!unchanged)
        memset((void *)savedKeys, 0, sizeof(savedKeys));
    CHECK(LaiueKvSequence(store) == sequence && journal.sequence == sequence + 1u);
    CHECK(LaiueKvVisit(store, (LaiueKvSlice){0}, Visit, &seen) == LAIUE_JOURNAL_OK);
    CHECK(seen == count);
    for (uint32_t i = 0u; i <= count && i < ROWS; ++i)
    {
        const LaiueKvSlice key = KeyAt(i);
        LaiueKvSlice value;
        uint64_t version;
        const uint32_t status = LaiueKvGet(store, key, &value, &version);
        if (i == count || !versions[i])
            CHECK(status == LAIUE_JOURNAL_MISSING);
        else
            CHECK(status == LAIUE_JOURNAL_OK && value.data == savedValues[i] &&
                  value.size == key.size && version == versions[i]);
    }
}

static void Verify(LaiueKv *store, uint32_t count, bool unchanged)
{
    VerifyAt(store, count, count, unchanged);
}

/* The counter precedes every event. Delete a middle row between updates so
 * the second update must follow its original entry through compaction. */
static void Mixed(LaiueKv *store, uint32_t rows, bool front)
{
    const uint32_t hole = rows / 2u;
    for (uint32_t step = 0; step < 2u; ++step)
    {
        LaiueKvMutation changes[3] = {
            {LAIUE_KV_INSERT, KeyAt(rows), KeyAt(rows), 0u},
            {LAIUE_KV_UPDATE, KeyAt(0), KeyAt(step + 1u), versions[0]},
        };
        if (step)
        {
            const LaiueKvSlice borrowed = {savedValues[hole], sizeof(keys[hole])};
            changes[0] = (LaiueKvMutation){LAIUE_KV_UPDATE, KeyAt(rows), borrowed, versions[rows]};
            changes[2] = (LaiueKvMutation){LAIUE_KV_DELETE, KeyAt(hole), {0}, versions[hole]};
        }
        const uint32_t count = step ? 3u : 2u;
        const uint32_t previous = rows + step;
        /* Enough for entries and a packet, never a second large index.
         * Deleting with leading spare may still require a new allocation. */
        limitBytes = front && step ? 0u : 128u;
        rejectAppend = true;
        CHECK(Commit(store, previous, changes, count) == LAIUE_JOURNAL_OUT_OF_MEMORY);
        rejectAppend = false;
        CHECK(!restricted);
        Verify(store, previous, true);
        CHECK(Commit(store, previous, changes, count) == LAIUE_JOURNAL_OK);
        limitBytes = 0u;
        versions[0] = versions[rows] = previous + 1u;
        values[0] = step + 1u;
        values[rows] = step ? hole : rows;
        if (step)
            versions[hole] = 0u;
        VerifyAt(store, rows + 1u, previous + 1u, false);
    }
    LaiueKvClose(store);
    CHECK(!live);
    CHECK(LaiueKvOpen(&provider, "memory", rows + 2u, &store) == LAIUE_JOURNAL_OK);
    VerifyAt(store, rows + 1u, rows + 2u, false);
    LaiueKvClose(store);
    CHECK(!live && !restricted);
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
    CHECK(spare > 2u && spare < ROWS && spare * sizeof(void *) > 128u);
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
        CHECK(Commit(store, spare, &middle, 1u) == LAIUE_JOURNAL_OUT_OF_MEMORY);
        rejectAppend = false;
        Verify(store, spare, true);
        Mixed(store, spare, reverse != 0u);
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
