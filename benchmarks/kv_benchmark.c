/* Real journal syncs: one per 256 inserts and one per eight-key update.
 * Commit and reopen validation runs outside their timers. Read timings
 * include byte and version checks. All fixtures and permutations are seeded. */
#include "kv/kv.h"
#include "platform/system.h"
#include "test_runtime.h"

#include <string.h>

#define MAX_KEYS 4096u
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

static Item items[MAX_KEYS];
static uint32_t order[MAX_KEYS];
static uint32_t queries[READS];
static LaiueKvMutation inserts[MAX_KEYS];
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

static void Prepare(uint32_t count)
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
        Item *item = &items[order[i]];
        item->version = i / BATCH + 1u;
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

static void Measure(uint32_t count)
{
    Prepare(count);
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

    MeasureConflict(store, count, commits, 1u, "conflict_1");
    MeasureConflict(store, count, commits, UPDATES, "conflict_8");
    MeasureConflict(store, count, commits, 32u, "conflict_32");
    MeasureConflict(store, count, commits, BATCH, "conflict_256");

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

LAIUE_TEST_ENTRY(KvBenchmarkEntry)
{
    LaiueTestRuntimeWrite(
        "benchmark,scenario,keys,value_bytes,operations,items,total_ns,checksum\n");
    Measure(256u);
    Measure(MAX_KEYS);
    LAIUE_TEST_SUCCESS();
}
