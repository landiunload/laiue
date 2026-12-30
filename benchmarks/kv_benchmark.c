/* Real journal syncs: one per 256 inserts and one per eight-key update.
 * Commit and reopen validation runs outside their timers. Read timings
 * include byte and version checks. All fixtures and permutations are seeded.
 * LAIUE_KV_INDEX_BENCH=1 isolates recovery from file I/O and syncs.
 * Set 2 for counter and event mutations in memory or 3 for the same
 * transactions with real file syncs. */
#include "kv/kv.h"
#include "platform/system.h"
#include "test_runtime.h"

#include <string.h>

#define MAX_KEYS 8192u
#define BATCH 256u
#define UPDATES 8u
#define GROUPS 16u
#define READS 65536u

typedef struct Item
{
    uint8_t key[8];
    uint8_t missing[8];
    uint8_t value[64];
    uint64_t version;
} Item;

typedef struct Scan
{
    uint32_t next;
    uint32_t end;
    uint64_t checksum;
} Scan;

static Item *items;
static uint32_t *order;
static uint32_t queries[READS];
static LaiueKvMutation *inserts;
static char path[] = "kv_bench_00000000000000000000000000000000";

static void Require(bool ok, const char *reason)
{
    if (!ok)
    {
        LaiueTestRuntimeWrite("KV benchmark failed: ");
        LaiueTestRuntimeWrite(reason);
        LaiueTestRuntimeWrite("\n");
        LaiueTestRuntimeExit(1);
    }
}

static void Number(uint64_t value)
{
    char text[22];
    uint32_t i = sizeof(text) - 1u;
    text[i] = '\0';
    do
    {
        text[--i] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value);
    text[--i] = ',';
    LaiueTestRuntimeWrite(text + i);
}

static void Row(const char *scenario, uint32_t keys, uint32_t operations, uint32_t count,
                uint64_t elapsed, uint64_t checksum)
{
    LaiueTestRuntimeWrite("kv,");
    LaiueTestRuntimeWrite(scenario);
    Number(keys);
    Number(sizeof(items[0].value));
    Number(operations);
    Number(count);
    Number(elapsed);
    Number(checksum);
    LaiueTestRuntimeWrite("\n");
}

static uint32_t RandomIndex(uint32_t *seed, uint32_t limit)
{
    *seed = 1664525u * *seed + 1013904223u;
    return (uint32_t)(((uint64_t)*seed * limit) >> 32u);
}

static void Prepare(uint32_t count, uint32_t width, uint32_t layout)
{
    static const char digits[] = "0123456789abcdef";
    uint8_t random[16];
    Require(PlatformRandomBytes(random, sizeof(random)), "unique path");
    const size_t base = sizeof(path) - 1u - sizeof(random) * 2u;
    for (size_t i = 0u; i < sizeof(random); ++i)
    {
        path[base + 2u * i] = digits[random[i] >> 4u];
        path[base + 2u * i + 1u] = digits[random[i] & 15u];
    }

    uint32_t seed = 12345u;
    for (uint32_t i = 0u; i < count; ++i)
    {
        /* Sorted by four-byte group prefix, then big-endian index. Misses
         * differ only in the last byte, so they search the same key space. */
        Item *item = &items[i];
        item->key[0] = 'k';
        item->key[1] = 'v';
        item->key[2] = '/';
        item->key[3] = (uint8_t)(i / (count / GROUPS));
        item->key[4] = '/';
        item->key[5] = (uint8_t)(i >> 8u);
        item->key[6] = (uint8_t)i;
        item->key[7] = 0u;
        memcpy(item->missing, item->key, sizeof(item->key));
        item->missing[7] = 1u;
        for (size_t j = 0u; j < sizeof(item->value); ++j)
            item->value[j] = (uint8_t)RandomIndex(&seed, 256u);
        const uint32_t target = RandomIndex(&seed, i + 1u);
        order[i] = order[target];
        order[target] = i;
    }
    for (uint32_t i = 0u; i < count; ++i)
    {
        const uint32_t keys[] = {order[i], i, count - 1u - i};
        Item *item = &items[keys[layout]];
        item->version = i / width + 1u;
        inserts[i] = (LaiueKvMutation){
            .operation = LAIUE_KV_INSERT,
            .key = {item->key, sizeof(item->key)},
            .value = {item->value, sizeof(item->value)},
        };
    }
    for (uint32_t i = 0u; i < READS; ++i)
        queries[i] = RandomIndex(&seed, count);
}

static bool Matches(const Item *item, LaiueKvSlice value, uint64_t version)
{
    return version == item->version && value.size == sizeof(item->value) && value.data &&
           memcmp(value.data, item->value, value.size) == 0;
}

static bool Verify(void *context, LaiueKvSlice key, LaiueKvSlice value, uint64_t version)
{
    Scan *scan = context;
    if (scan->next == scan->end)
        return false;
    const Item *item = &items[scan->next];
    if (key.size != sizeof(item->key) || !key.data || memcmp(key.data, item->key, key.size) != 0 ||
        !Matches(item, value, version))
        return false;
    scan->checksum = scan->checksum * 31u + scan->next + version + item->value[0];
    ++scan->next;
    return true;
}

static uint64_t VerifyStore(LaiueKv *store, uint32_t count, uint64_t sequence)
{
    Scan scan = {.end = count};
    Require(LaiueKvSequence(store) == sequence &&
                LaiueKvVisit(store, (LaiueKvSlice){0}, Verify, &scan) == LAIUE_JOURNAL_OK &&
                scan.next == count,
            "sequence, key order, values or versions");
    return scan.checksum;
}

static void MeasureGet(LaiueKv *store, uint32_t count, bool hit)
{
    uint64_t checksum = 0u;
    const uint64_t start = PlatformMonotonicNanoseconds();
    for (uint32_t i = 0u; i < READS; ++i)
    {
        const Item *item = &items[queries[i]];
        const LaiueKvSlice key = {hit ? item->key : item->missing, sizeof(item->key)};
        LaiueKvSlice value = {0};
        uint64_t version = 0u;
        const uint32_t status = LaiueKvGet(store, key, &value, &version);
        Require(hit ? status == LAIUE_JOURNAL_OK && Matches(item, value, version)
                    : status == LAIUE_JOURNAL_MISSING,
                "get");
        checksum = checksum * 31u + queries[i] + (hit ? version : status);
    }
    Row(hit ? "get_hit" : "get_miss", count, READS, READS, PlatformMonotonicNanoseconds() - start,
        checksum);
}

static void MeasurePrefix(LaiueKv *store, uint32_t count)
{
    const uint32_t width = count / GROUPS;
    Scan scan = {0};
    const uint64_t start = PlatformMonotonicNanoseconds();
    for (uint32_t i = 0u; i < READS / width; ++i)
    {
        scan.next = (i % GROUPS) * width;
        scan.end = scan.next + width;
        const LaiueKvSlice prefix = {items[scan.next].key, 4u};
        Require(LaiueKvVisit(store, prefix, Verify, &scan) == LAIUE_JOURNAL_OK &&
                    scan.next == scan.end,
                "prefix range");
    }
    Row("prefix", count, READS / width, READS, PlatformMonotonicNanoseconds() - start,
        scan.checksum);
}

static void MeasureSnapshot(const LaiueJournalServiceV1 *provider, LaiueKv *store, uint32_t count,
                            uint64_t expected, uint64_t checksum)
{
    char backup[sizeof(path)];
    memcpy(backup, path, sizeof(path));
    backup[0] = 's';
    LaiueJournalSnapshot *snapshot = NULL;
    uint64_t start = PlatformMonotonicNanoseconds();
    Require(LaiueKvCapture(store, expected, &snapshot) == LAIUE_JOURNAL_OK, "capture");
    const uint64_t capture = PlatformMonotonicNanoseconds() - start;
    start = PlatformMonotonicNanoseconds();
    Require(provider->copySnapshot(snapshot, backup, NULL, NULL) == LAIUE_JOURNAL_OK, "copy");
    const uint64_t copy = PlatformMonotonicNanoseconds() - start;
    provider->releaseSnapshot(snapshot);

    LaiueKv *restored = NULL;
    Require(LaiueKvOpen(provider, backup, expected, &restored) == LAIUE_JOURNAL_OK, "restore");
    Require(VerifyStore(restored, count, expected) == checksum, "snapshot checksum");
    LaiueKvClose(restored);
    Require(PlatformFileDeleteUtf8(backup), "snapshot cleanup");
    Row("capture", count, 1u, count, capture, checksum);
    Row("copy", count, 1u, count, copy, checksum);
}

/* Retry existing inserts to measure validation and sorting without a sync.
 * Every batch is shuffled, and each conflict must leave the store intact. */
static void MeasureConflict(LaiueKv *store, uint32_t count, uint64_t sequence, uint32_t width,
                            const char *name)
{
    const uint32_t rounds = READS / width;
    const uint64_t start = PlatformMonotonicNanoseconds();
    for (uint32_t i = 0u; i < rounds; ++i)
    {
        const uint32_t offset = i * width % count;
        Require(LaiueKvCommit(store, sequence, inserts + offset, width) == LAIUE_JOURNAL_CONFLICT,
                "insert conflict");
    }
    const uint64_t elapsed = PlatformMonotonicNanoseconds() - start;
    Row(name, count, rounds, READS, elapsed, VerifyStore(store, count, sequence));
}

static void MeasureConflicts(LaiueKv *store, uint32_t count, uint32_t commits)
{
    MeasureConflict(store, count, commits, 1u, "conflict_1");
    MeasureConflict(store, count, commits, UPDATES, "conflict_8");
    MeasureConflict(store, count, commits, 32u, "conflict_32");
    MeasureConflict(store, count, commits, BATCH, "conflict_256");
}

static void Measure(uint32_t count)
{
    Prepare(count, BATCH, 0u);
    const LaiueJournalServiceV1 *provider = LaiueJournalGetStaticServiceV1();
    LaiueKv *store = NULL;
    Require(provider && LaiueKvCreate(provider, path, &store) == LAIUE_JOURNAL_OK, "create");
    const uint32_t commits = count / BATCH;
    uint64_t start = PlatformMonotonicNanoseconds();
    for (uint32_t i = 0u; i < commits; ++i)
        Require(LaiueKvCommit(store, i, inserts + (size_t)i * BATCH, BATCH) == LAIUE_JOURNAL_OK,
                "insert");
    uint64_t elapsed = PlatformMonotonicNanoseconds() - start;
    Row("insert", count, commits, count, elapsed, VerifyStore(store, count, commits));

    MeasureConflicts(store, count, commits);

    LaiueKvMutation changes[UPDATES];
    for (uint32_t i = 0u; i < UPDATES; ++i)
    {
        Item *item = &items[(size_t)i * (count / UPDATES)];
        item->value[0] ^= 0xFFu;
        changes[i] = (LaiueKvMutation){
            .operation = LAIUE_KV_UPDATE,
            .key = {item->key, sizeof(item->key)},
            .value = {item->value, sizeof(item->value)},
            .expectedVersion = item->version,
        };
        item->version = commits + 1u;
    }
    start = PlatformMonotonicNanoseconds();
    Require(LaiueKvCommit(store, commits, changes, UPDATES) == LAIUE_JOURNAL_OK, "update");
    elapsed = PlatformMonotonicNanoseconds() - start;
    const uint64_t checksum = VerifyStore(store, count, commits + 1u);
    Row("update", count, 1u, UPDATES, elapsed, checksum);
    MeasureGet(store, count, true);
    MeasureGet(store, count, false);
    MeasurePrefix(store, count);
    MeasureSnapshot(provider, store, count, commits + 1u, checksum);
    LaiueKvClose(store);

    store = NULL;
    start = PlatformMonotonicNanoseconds();
    Require(LaiueKvOpen(provider, path, commits + 1u, &store) == LAIUE_JOURNAL_OK, "reopen");
    elapsed = PlatformMonotonicNanoseconds() - start;
    const uint64_t recovered = VerifyStore(store, count, commits + 1u);
    Require(recovered == checksum, "recovery checksum");
    LaiueKvClose(store);
    Require(PlatformFileDeleteUtf8(path), "cleanup");
    Row("reopen", count, 1u, count, elapsed, recovered);
}

/* Save the exact marker and packets emitted by KV once. Replay them in the
 * same order on every open, without duplicating the journal's wire format. */
typedef struct MemoryLog
{
    uint32_t count;
    uint32_t offsets[MAX_KEYS + 2u];
    uint32_t capacity;
    uint8_t *bytes;
} MemoryLog;

static MemoryLog *history;

static uint32_t MemoryOpen(const char *name, uint32_t limit, uint64_t minimum, LaiueJournal **out)
{
    (void)name;
    (void)limit;
    if (history->count < minimum)
        return LAIUE_JOURNAL_CONFLICT;
    *out = (LaiueJournal *)history;
    return LAIUE_JOURNAL_OK;
}

static uint32_t MemoryCreate(const char *name, uint32_t limit, LaiueJournal **out)
{
    history->count = 0u;
    history->offsets[0] = 0u;
    return MemoryOpen(name, limit, 0u, out);
}

static void MemoryClose(LaiueJournal *log)
{
    (void)log;
}

static uint64_t MemorySequence(const LaiueJournal *log)
{
    return ((const MemoryLog *)log)->count;
}

static uint32_t MemoryAppend(LaiueJournal *log, uint64_t previous, const void *bytes, uint32_t size)
{
    MemoryLog *data = (MemoryLog *)log;
    if (previous != data->count)
        return LAIUE_JOURNAL_CONFLICT;
    const uint32_t offset = data->offsets[data->count];
    if (data->count >= MAX_KEYS + 1u || size > data->capacity - offset)
        return LAIUE_JOURNAL_LIMIT;
    memcpy(data->bytes + offset, bytes, size);
    data->offsets[++data->count] = offset + size;
    return LAIUE_JOURNAL_OK;
}

static uint32_t MemoryReplay(LaiueJournal *log, LaiueJournalVisitor visit, void *context)
{
    const MemoryLog *data = (const MemoryLog *)log;
    for (uint32_t i = 0u; i < data->count; ++i)
    {
        const uint32_t offset = data->offsets[i];
        if (!visit(context, i + 1u, data->bytes + offset, data->offsets[i + 1u] - offset))
            return LAIUE_JOURNAL_STOPPED;
    }
    return LAIUE_JOURNAL_OK;
}

static const LaiueJournalServiceV1 memory = {
    .structSize = LAIUE_JOURNAL_SERVICE_V1_BASE_SIZE,
    .abiVersion = LAIUE_JOURNAL_SERVICE_ABI_VERSION_1,
    .create = MemoryCreate,
    .open = MemoryOpen,
    .close = MemoryClose,
    .sequence = MemorySequence,
    .append = MemoryAppend,
    .replay = MemoryReplay,
};

static LaiueKv *Seed(const LaiueJournalServiceV1 *provider, uint32_t commits, uint32_t width)
{
    LaiueKv *store = NULL;
    Require(LaiueKvCreate(provider, path, &store) == LAIUE_JOURNAL_OK, "seed create");
    for (uint32_t i = 0u; i < commits; ++i)
        Require(LaiueKvCommit(store, i, inserts + (size_t)i * width, width) == LAIUE_JOURNAL_OK,
                "seed insert");
    return store;
}

static void MeasureIndex(uint32_t count)
{
    static const char *const labels[][3] = {
        {"replay_random_1", "replay_random_8", "replay_random_256"},
        {"replay_sorted_1", "replay_sorted_8", "replay_sorted_256"},
        {"replay_reverse_1", "replay_reverse_8", "replay_reverse_256"}};
    static const uint32_t widths[] = {1u, 8u, BATCH};
    for (uint32_t layout = 0u; layout < 3u; ++layout)
        for (uint32_t w = 0u; w < 3u; ++w)
        {
            const uint32_t width = widths[w], commits = count / width;
            Prepare(count, width, layout);
            LaiueKv *store = Seed(&memory, commits, width);
            const uint64_t checksum = VerifyStore(store, count, commits);
            if (layout == 0u && width == BATCH)
            {
                MeasureConflicts(store, count, commits);
                MeasureGet(store, count, true);
                MeasureGet(store, count, false);
                MeasurePrefix(store, count);
            }
            LaiueKvClose(store);

            /* Small histories can open in a few microseconds. Amortize
             * timer granularity and warm the allocator before sampling. */
            const uint32_t repeats = count == BATCH ? 48u : 3u;
            const uint32_t warmups = count == BATCH ? 8u : 1u;
            uint64_t elapsed = 0u;
            for (uint32_t pass = 0u; pass < repeats + warmups; ++pass)
            {
                const uint64_t start = PlatformMonotonicNanoseconds();
                const uint32_t status = LaiueKvOpen(&memory, path, commits, &store);
                const uint64_t duration = PlatformMonotonicNanoseconds() - start;
                if (pass >= warmups)
                    elapsed += duration;
                Require(status == LAIUE_JOURNAL_OK &&
                            VerifyStore(store, count, commits) == checksum,
                        "memory replay");
                LaiueKvClose(store);
            }
            Row(labels[layout][w], count, repeats * commits, repeats * count, elapsed, checksum);
        }
}

/* Key zero stores the event count in the first two bytes of a 64-byte
 * record. Each burst appends increasing keys, then rolls back newest first. */
static void MeasureEvents(const LaiueJournalServiceV1 *provider, uint32_t base)
{
    static LaiueKvMutation pairs[BATCH][2];
    static uint8_t values[BATCH][sizeof(items[0].value)];
    const uint32_t repeats = 4u;
    uint64_t elapsed[2] = {0}, checksums[2] = {0};
    Prepare(base + BATCH, BATCH, 1u);
    Item *counter = &items[0];
    counter->value[0] = (uint8_t)(base - 1u);
    counter->value[1] = (uint8_t)((base - 1u) >> 8u);
    uint64_t sequence = base / BATCH;
    LaiueKv *store = Seed(provider, base / BATCH, BATCH);
    for (uint32_t pass = 0u; pass <= repeats; ++pass)
        for (uint32_t deleting = 0u; deleting < 2u; ++deleting)
        {
            for (uint32_t i = 0u; i < BATCH; ++i)
            {
                const uint32_t key = base + (deleting ? BATCH - 1u - i : i);
                const uint32_t events = key - deleting;
                memcpy(values[i], counter->value, sizeof(values[i]));
                values[i][0] = (uint8_t)events;
                values[i][1] = (uint8_t)(events >> 8u);
                pairs[i][0] = (LaiueKvMutation){LAIUE_KV_UPDATE,
                                                inserts[0].key,
                                                {values[i], sizeof(values[i])},
                                                counter->version};
                pairs[i][1] = inserts[key];
                if (deleting)
                    pairs[i][1] = (LaiueKvMutation){
                        LAIUE_KV_DELETE, inserts[key].key, {NULL, 0u}, items[key].version};
                counter->version = items[key].version = sequence + i + 1u;
            }
            const uint64_t start = PlatformMonotonicNanoseconds();
            for (uint32_t i = 0u; i < BATCH; ++i)
                Require(LaiueKvCommit(store, sequence + i, pairs[i], 2u) == LAIUE_JOURNAL_OK,
                        "event pair");
            const uint64_t duration = PlatformMonotonicNanoseconds() - start;
            if (pass)
                elapsed[deleting] += duration;
            sequence += BATCH;
            const uint32_t keys = deleting ? base : base + BATCH;
            counter->value[0] = (uint8_t)(keys - 1u);
            counter->value[1] = (uint8_t)((keys - 1u) >> 8u);
            checksums[deleting] = VerifyStore(store, keys, sequence);
        }
    LaiueKvClose(store);
    Require(LaiueKvOpen(provider, path, sequence, &store) == LAIUE_JOURNAL_OK &&
                VerifyStore(store, base, sequence) == checksums[1],
            "event recovery");
    LaiueKvClose(store);
    if (provider != &memory)
        Require(PlatformFileDeleteUtf8(path), "cleanup");
    const uint32_t operations = repeats * BATCH;
    Row("update_insert", base, operations, operations * 2u, elapsed[0], checksums[0]);
    Row("update_delete", base, operations, operations * 2u, elapsed[1], checksums[1]);
}

LAIUE_TEST_ENTRY(KvBenchmarkEntry)
{
    LaiueTestRuntimeWrite(
        "benchmark,scenario,keys,value_bytes,operations,items,total_ns,checksum\n");
    char option[2] = {0};
    const uint32_t length =
        PlatformGetEnvironmentUtf8("LAIUE_KV_INDEX_BENCH", option, sizeof(option));
    const char mode = length == 1u ? option[0] : '0';
    const bool events = mode == '2' || mode == '3';
    const uint32_t capacity = events ? LAIUE_KV_MAX_KEYS : MAX_KEYS;
    items = PlatformAllocate(capacity * sizeof(*items), false);
    order = PlatformAllocate(capacity * sizeof(*order), true);
    inserts = PlatformAllocate(capacity * sizeof(*inserts), false);
    Require(items && order && inserts, "fixture");
    if (mode == '1' || mode == '2')
    {
        history = PlatformAllocate(sizeof(*history), false);
        Require(history != NULL, "memory log");
        history->capacity = capacity * 128u;
        history->bytes = PlatformAllocate(history->capacity, false);
        Require(history->bytes != NULL, "memory log bytes");
    }
    if (events)
    {
        const LaiueJournalServiceV1 *provider =
            mode == '3' ? LaiueJournalGetStaticServiceV1() : &memory;
        Require(provider != NULL, "journal");
        MeasureEvents(provider, 1024u);
        MeasureEvents(provider, 32768u);
        MeasureEvents(provider, LAIUE_KV_MAX_KEYS - BATCH);
    }
    else if (mode == '1')
    {
        MeasureIndex(256u);
        MeasureIndex(4096u);
        MeasureIndex(MAX_KEYS);
    }
    else
    {
        Measure(256u);
        Measure(4096u);
    }
    if (history)
    {
        PlatformFree(history->bytes);
        PlatformFree(history);
    }
    PlatformFree(inserts);
    PlatformFree(order);
    PlatformFree(items);
    LAIUE_TEST_SUCCESS();
}
