#include "kv/kv.h"
#include "platform/system.h"
#include "test_runtime.h"

#include <string.h>

#define CHECK(condition)                                                                           \
    do                                                                                             \
    {                                                                                              \
        if (!(condition))                                                                          \
        {                                                                                          \
            LaiueTestRuntimeWrite(                                                                 \
                "KV check failed at line " LAIUE_TEST_STRINGIFY(__LINE__) " " #condition "\n");    \
            LaiueTestRuntimeExit(1);                                                               \
        }                                                                                          \
    } while (0)
#define BYTES(s) {s, sizeof(s) - 1u}
#define COUNT(a) ((uint32_t)(sizeof(a) / sizeof((a)[0])))

typedef struct Row
{
    LaiueKvSlice key, value;
    uint64_t version;
} Row;

/* Independent expectations in unsigned byte order. A key can be a prefix
 * of its neighbours, including across an embedded zero. */
static const Row before[] = {
    {BYTES("\0"), BYTES("zero"), 1u},      {BYTES("a"), {NULL, 0u}, 1u},
    {BYTES("a\0"), BYTES("a\0b"), 1u},     {BYTES("a\0z"), BYTES("old"), 1u},
    {BYTES("a\x7f"), BYTES("remove"), 1u}, {BYTES("a\x80"), BYTES("keep"), 1u},
    {BYTES("\xff"), BYTES("last"), 1u},
};
static const Row after[] = {
    {BYTES("\0"), BYTES("zero"), 1u},    {BYTES("a"), {NULL, 0u}, 1u},
    {BYTES("a\0"), BYTES("a\0b"), 1u},   {BYTES("a\0z"), BYTES("\xff\0"), 2u},
    {BYTES("a\x80"), BYTES("keep"), 1u}, {BYTES("a\xff"), {NULL, 0u}, 2u},
    {BYTES("\xff"), BYTES("last"), 1u},
};
static const LaiueKvSlice empty = {NULL, 0u};

static bool Same(LaiueKvSlice a, LaiueKvSlice b)
{
    return a.size == b.size &&
           (a.size == 0u || (a.data && b.data && memcmp(a.data, b.data, a.size) == 0));
}

static void CheckGet(LaiueKv *store, Row expected)
{
    LaiueKvSlice value = {0};
    uint64_t version = 0u;
    CHECK(LaiueKvGet(store, expected.key, &value, &version) == LAIUE_JOURNAL_OK);
    CHECK(version == expected.version && Same(value, expected.value));
}

static void RejectGet(LaiueKv *store, LaiueKvSlice key, uint32_t status)
{
    LaiueKvSlice value = before[0].value;
    uint64_t version = UINT64_MAX;
    CHECK(LaiueKvGet(store, key, &value, &version) == status);
    CHECK(value.data == before[0].value.data && value.size == before[0].value.size &&
          version == UINT64_MAX);
}

typedef struct Cursor
{
    const Row *rows;
    uint32_t count, seen;
} Cursor;

static bool CheckRow(void *context, LaiueKvSlice key, LaiueKvSlice value, uint64_t version)
{
    Cursor *cursor = context;
    CHECK(cursor->seen < cursor->count);
    const Row *row = &cursor->rows[cursor->seen++];
    CHECK(Same(key, row->key) && Same(value, row->value) && version == row->version);
    return true;
}

static void CheckRows(LaiueKv *store, LaiueKvSlice prefix, const Row *rows, uint32_t count)
{
    Cursor cursor = {rows, count, 0u};
    CHECK(LaiueKvVisit(store, prefix, CheckRow, &cursor) == LAIUE_JOURNAL_OK);
    CHECK(cursor.seen == count);
    for (uint32_t i = 0u; i < count; ++i)
        CheckGet(store, rows[i]);
}

static bool Stop(void *context, LaiueKvSlice key, LaiueKvSlice value, uint64_t version)
{
    LaiueKv *store = context;
    CHECK(Same(key, before[0].key) && Same(value, before[0].value) && version == 1u);
    const LaiueKvMutation insert = {LAIUE_KV_INSERT, BYTES("nested"), {NULL, 0u}, 0u};
    Cursor cursor = {before, COUNT(before), 0u};
    CHECK(LaiueKvCommit(store, 1u, &insert, 1u) == LAIUE_JOURNAL_BUSY);
    CHECK(LaiueKvVisit(store, empty, CheckRow, &cursor) == LAIUE_JOURNAL_BUSY && !cursor.seen);
    return false;
}

static void Exercise(LaiueKv *store)
{
    CHECK(LaiueKvSequence(store) == 0u);
    CheckRows(store, empty, NULL, 0u);
    RejectGet(store, before[0].key, LAIUE_JOURNAL_MISSING);
    LaiueKvMutation initial[COUNT(before)];
    for (uint32_t i = 0u; i < COUNT(before); ++i)
        initial[COUNT(before) - 1u - i] =
            (LaiueKvMutation){LAIUE_KV_INSERT, before[i].key, before[i].value, 0u};
    CHECK(LaiueKvCommit(store, 0u, initial, COUNT(initial)) == LAIUE_JOURNAL_OK);
    CHECK(LaiueKvCommit(store, 0u, initial, COUNT(initial)) == LAIUE_JOURNAL_CONFLICT);
    CHECK(LaiueKvCommit(store, 1u, initial, 1u) == LAIUE_JOURNAL_CONFLICT);
    CHECK(LaiueKvVisit(store, empty, Stop, store) == LAIUE_JOURNAL_STOPPED);
    CheckRows(store, empty, before, COUNT(before));
    CheckRows(store, before[1].key, before + 1, 5u);
    CheckRows(store, before[2].key, before + 2, 2u);
    CheckRows(store, before[6].key, before + 6, 1u);
    RejectGet(store, (LaiueKvSlice)BYTES("a\0y"), LAIUE_JOURNAL_MISSING);
    RejectGet(store, (LaiueKvSlice)BYTES("\xff\0"), LAIUE_JOURNAL_MISSING);
    CheckRows(store, (LaiueKvSlice)BYTES("a\0zz"), NULL, 0u);

    LaiueKvSlice borrowed = {0};
    uint64_t version = 0u;
    CHECK(LaiueKvGet(store, before[3].key, &borrowed, &version) == LAIUE_JOURNAL_OK);
    version = UINT64_MAX;
    CHECK(LaiueKvGet(store, before[0].key, NULL, &version) == LAIUE_JOURNAL_INVALID &&
          version == UINT64_MAX);
    CHECK(LaiueKvGet(store, before[0].key, &borrowed, NULL) == LAIUE_JOURNAL_INVALID);
    CHECK(Same(borrowed, before[3].value));
    /* A stale last mutation must not publish the earlier insertion or update. */
    LaiueKvMutation batch[] = {
        {LAIUE_KV_INSERT, BYTES("a\xff"), {NULL, 0u}, 0u},
        {LAIUE_KV_UPDATE, BYTES("a\0z"), BYTES("\xff\0"), 1u},
        {LAIUE_KV_DELETE, BYTES("a\x7f"), {NULL, 0u}, 2u},
    };
    CHECK(LaiueKvCommit(store, 1u, batch, COUNT(batch)) == LAIUE_JOURNAL_CONFLICT);
    CHECK(LaiueKvSequence(store) == 1u && Same(borrowed, before[3].value));
    RejectGet(store, after[5].key, LAIUE_JOURNAL_MISSING);
    CheckRows(store, empty, before, COUNT(before));
    batch[2].expectedVersion = 1u;
    CHECK(LaiueKvCommit(store, 0u, batch, COUNT(batch)) == LAIUE_JOURNAL_CONFLICT);
    CHECK(LaiueKvCommit(store, 1u, batch, COUNT(batch)) == LAIUE_JOURNAL_OK);
    CHECK(LaiueKvCommit(store, 1u, batch, COUNT(batch)) == LAIUE_JOURNAL_CONFLICT);
    CHECK(LaiueKvCommit(store, 2u, &batch[1], 1u) == LAIUE_JOURNAL_CONFLICT);
    CHECK(LaiueKvCommit(store, 2u, &batch[2], 1u) == LAIUE_JOURNAL_CONFLICT);
    CHECK(LaiueKvSequence(store) == 2u);
    CheckRows(store, empty, after, COUNT(after));
}

static void CheckInvalid(LaiueKv *store)
{
    RejectGet(store, empty, LAIUE_JOURNAL_INVALID);
    RejectGet(store, (LaiueKvSlice){NULL, 1u}, LAIUE_JOURNAL_INVALID);
    CHECK(LaiueKvVisit(store, empty, NULL, NULL) == LAIUE_JOURNAL_INVALID);
    static const LaiueKvMutation invalid[] = {
        {0u, BYTES("new"), {NULL, 0u}, 0u},
        {LAIUE_KV_INSERT, {NULL, 0u}, {NULL, 0u}, 0u},
        {LAIUE_KV_INSERT, {NULL, 1u}, {NULL, 0u}, 0u},
        {LAIUE_KV_INSERT, BYTES("new"), {NULL, 1u}, 0u},
        {LAIUE_KV_INSERT, BYTES("new"), {NULL, 0u}, 1u},
        {LAIUE_KV_UPDATE, BYTES("a"), {NULL, 0u}, 0u},
        {LAIUE_KV_DELETE, BYTES("a"), {NULL, 0u}, 0u},
        {LAIUE_KV_DELETE, BYTES("a"), BYTES("x"), 1u},
    };
    CHECK(LaiueKvCommit(store, 2u, invalid, 0u) == LAIUE_JOURNAL_INVALID);
    CHECK(LaiueKvCommit(store, 2u, NULL, 1u) == LAIUE_JOURNAL_INVALID);
    for (uint32_t i = 0u; i < COUNT(invalid); ++i)
        CHECK(LaiueKvCommit(store, 2u, invalid + i, 1u) == LAIUE_JOURNAL_INVALID);
    char copy[] = "a\0z";
    const LaiueKvMutation duplicate[] = {
        {LAIUE_KV_UPDATE, BYTES("a\0z"), BYTES("changed"), 2u},
        {LAIUE_KV_INSERT, BYTES("b"), {NULL, 0u}, 0u},
        {LAIUE_KV_DELETE, BYTES(copy), {NULL, 0u}, 2u},
    };
    CHECK(LaiueKvCommit(store, 2u, duplicate, COUNT(duplicate)) == LAIUE_JOURNAL_INVALID);
    CHECK(LaiueKvSequence(store) == 2u);
    CheckRows(store, empty, after, COUNT(after));
}

static void CheckBatch(LaiueKv *store)
{
    for (uint32_t i = 1u; i < LAIUE_KV_MAX_BATCH; ++i)
    {
        const uint8_t id[] = {(uint8_t)(i >> 8u), (uint8_t)i};
        CheckGet(store, (Row){{id, sizeof(id)}, {id, sizeof(id)}, 4u});
    }
}

static void Limits(LaiueKv *store)
{
    static uint8_t key[LAIUE_KV_MAX_KEY + 1u], data[LAIUE_KV_MAX_VALUE + 1u];
    static LaiueKvMutation batch[LAIUE_KV_MAX_BATCH + 1u];
    static uint8_t ids[LAIUE_KV_MAX_BATCH + 1u][2];
    LaiueKvMutation item = {LAIUE_KV_INSERT, {key, sizeof(key)}, {data, 0u}, 0u};
    CHECK(LaiueKvCommit(store, 3u, &item, 1u) == LAIUE_JOURNAL_LIMIT);
    item.key.size = LAIUE_KV_MAX_KEY;
    item.value.size = sizeof(data);
    CHECK(LaiueKvCommit(store, 3u, &item, 1u) == LAIUE_JOURNAL_LIMIT);
    item.value.size = LAIUE_KV_MAX_VALUE;
    data[0] = 23u;
    data[item.value.size - 1u] = 42u;
    for (uint32_t i = 0u; i < COUNT(batch); ++i)
    {
        ids[i][0] = (uint8_t)(i >> 8u);
        ids[i][1] = (uint8_t)i;
        batch[i] = (LaiueKvMutation){LAIUE_KV_INSERT, {ids[i], 2u}, empty, 0u};
    }
    CHECK(LaiueKvCommit(store, 3u, batch, COUNT(batch)) == LAIUE_JOURNAL_LIMIT);
    const uint32_t packetItems = LAIUE_KV_MAX_PACKET / LAIUE_KV_MAX_VALUE;
    for (uint32_t i = 0u; i < packetItems; ++i)
        batch[i].value = item.value;
    CHECK(LaiueKvCommit(store, 3u, batch, packetItems) == LAIUE_JOURNAL_LIMIT);
    CHECK(LaiueKvSequence(store) == 3u);
    /* Exercise both short shifts and distant insertions. A late duplicate
     * must be rejected before publishing even the first mutation. */
    batch[0] = item;
    for (uint32_t i = 1u; i < LAIUE_KV_MAX_BATCH; ++i)
    {
        batch[i].key.data = ids[LAIUE_KV_MAX_BATCH - i];
        batch[i].value = batch[i].key;
    }
    const uint32_t last = LAIUE_KV_MAX_BATCH - 1u;
    batch[last].key = batch[0].key;
    CHECK(LaiueKvCommit(store, 3u, batch, LAIUE_KV_MAX_BATCH) == LAIUE_JOURNAL_INVALID);
    batch[last].key = batch[last / 2u].key;
    CHECK(LaiueKvCommit(store, 3u, batch, LAIUE_KV_MAX_BATCH) == LAIUE_JOURNAL_INVALID);
    CHECK(LaiueKvSequence(store) == 3u);
    batch[last].key = batch[last].value;
    CHECK(LaiueKvCommit(store, 3u, batch, LAIUE_KV_MAX_BATCH) == LAIUE_JOURNAL_OK);
    CheckGet(store, (Row){item.key, item.value, 4u});
    CheckBatch(store);
}

static void CheckIndexChanges(const LaiueJournalServiceV1 *provider, const char *path)
{
    typedef struct Range
    {
        uint32_t operation, first, last;
    } Range;
    static const Range batches[][3] = {
        {{LAIUE_KV_INSERT, 10, 25}},
        {{LAIUE_KV_INSERT, 26, 57}},
        {{LAIUE_KV_INSERT, 65, 176}},
        {{LAIUE_KV_INSERT, 256, 351}},
        {{LAIUE_KV_INSERT, 1, 1}},
        {{LAIUE_KV_INSERT, 0, 0}},
        {{LAIUE_KV_INSERT, 62, 62}},
        {{LAIUE_KV_INSERT, 200, 200}},
        {{LAIUE_KV_INSERT, 58, 61}}, /* All four share the same insertion position. */
        {{LAIUE_KV_INSERT, 63, 64}, {LAIUE_KV_UPDATE, 25, 27}, {LAIUE_KV_DELETE, 13, 16}},
        {{LAIUE_KV_DELETE, 17, 142}},
        {{LAIUE_KV_INSERT, 201, 209}},
        {{LAIUE_KV_INSERT, 210, 255}},
        {{LAIUE_KV_INSERT, 17, 142}},
        {{LAIUE_KV_DELETE, 20, 20}, {LAIUE_KV_DELETE, 100, 100}},
        {{LAIUE_KV_INSERT, 20, 20}, {LAIUE_KV_INSERT, 100, 100}},
        /* Inserting 20 and 21 shifts both updates. All three of 20, 21
         * and 22 refer to the same original index slot. */
        {{LAIUE_KV_DELETE, 20, 21}, {LAIUE_KV_DELETE, 100, 100}},
        {{LAIUE_KV_INSERT, 100, 100}, {LAIUE_KV_UPDATE, 22, 23}, {LAIUE_KV_INSERT, 20, 21}},
    };
    /* A direct-address reference, independent of how the sorted index moves.
     * Each live value contains its own key and last commit number. */
    static uint8_t data[352][3];
    static LaiueKvMutation batch[256];
    static Row expected[COUNT(data)];
    LaiueKv *store = NULL;
    CHECK(LaiueKvCreate(provider, path, &store) == LAIUE_JOURNAL_OK);
    for (uint32_t step = 0u; step < COUNT(batches); ++step)
    {
        const uint32_t sequence = step + 1u;
        uint32_t count = 0u;
        for (uint32_t i = 0u; i < COUNT(batches[step]); ++i)
        {
            const Range range = batches[step][i];
            if (!range.operation)
                break;
            for (uint32_t key = range.first; key <= range.last; ++key)
            {
                uint8_t *item = data[key];
                const uint8_t previous = item[2];
                item[0] = (uint8_t)(key >> 8u);
                item[1] = (uint8_t)key;
                item[2] = (uint8_t)(range.operation == LAIUE_KV_DELETE ? 0u : sequence);
                const LaiueKvSlice value = {item, item[2] ? 3u : 0u};
                batch[count++] = (LaiueKvMutation){range.operation, {item, 2u}, value, previous};
            }
        }
        CHECK(LaiueKvCommit(store, step, batch, count) == LAIUE_JOURNAL_OK);
        count = 0u;
        for (uint32_t key = 0u; key < COUNT(data); ++key)
            if (data[key][2])
                expected[count++] = (Row){{data[key], 2u}, {data[key], 3u}, data[key][2]};
        CHECK(LaiueKvSequence(store) == sequence);
        CheckRows(store, empty, expected, count);
        if (sequence == 9u || sequence == COUNT(batches))
        {
            LaiueKvClose(store);
            CHECK(LaiueKvOpen(provider, path, sequence, &store) == LAIUE_JOURNAL_OK);
            CHECK(LaiueKvSequence(store) == sequence);
            CheckRows(store, empty, expected, count);
        }
    }
    LaiueKvClose(store);
    CHECK(PlatformFileDeleteUtf8(path));
}

LAIUE_TEST_ENTRY(KvTestEntry)
{
    char path[] = "kv_test_00000000000000000000000000000000";
    static const char digits[] = "0123456789abcdef";
    uint8_t random[16];
    CHECK(PlatformRandomBytes(random, sizeof(random)));
    const size_t start = sizeof(path) - 1u - sizeof(random) * 2u;
    for (size_t i = 0u; i < sizeof(random); ++i)
    {
        path[start + 2u * i] = digits[random[i] >> 4u];
        path[start + 2u * i + 1u] = digits[random[i] & 15u];
    }
    const LaiueJournalServiceV1 *provider = LaiueJournalGetStaticServiceV1();
    LaiueKv *store = NULL;
    CHECK(provider && LaiueKvCreate(NULL, path, &store) == LAIUE_JOURNAL_INVALID);
    CHECK(LaiueKvOpen(provider, path, 0u, &store) == LAIUE_JOURNAL_MISSING);
    CHECK(LaiueKvCreate(provider, path, &store) == LAIUE_JOURNAL_OK);
    Exercise(store);
    LaiueKvClose(store);
    CHECK(LaiueKvCreate(provider, path, &store) == LAIUE_JOURNAL_EXISTS);
    CHECK(LaiueKvOpen(provider, path, 3u, &store) == LAIUE_JOURNAL_CONFLICT);
    CHECK(LaiueKvOpen(provider, path, 2u, &store) == LAIUE_JOURNAL_OK);
    CHECK(LaiueKvSequence(store) == 2u);
    RejectGet(store, before[4].key, LAIUE_JOURNAL_MISSING);
    CheckInvalid(store);
    /* Reinsertion cannot revive a version held before deletion. */
    LaiueKvMutation item = {LAIUE_KV_INSERT, before[4].key, before[4].value, 0u};
    CHECK(LaiueKvCommit(store, 2u, &item, 1u) == LAIUE_JOURNAL_OK);
    item.operation = LAIUE_KV_UPDATE;
    item.expectedVersion = 1u;
    CHECK(LaiueKvCommit(store, 3u, &item, 1u) == LAIUE_JOURNAL_CONFLICT);
    Limits(store);
    LaiueKvClose(store);
    CHECK(LaiueKvOpen(provider, path, 4u, &store) == LAIUE_JOURNAL_OK);
    CheckGet(store, (Row){item.key, item.value, 3u});
    CheckBatch(store);
    CheckRows(store, before[2].key, after + 2, 2u);
    LaiueKvClose(store);
    CHECK(PlatformFileDeleteUtf8(path));
    /* Removing every key needs no replacement index. */
    CHECK(LaiueKvCreate(provider, path, &store) == LAIUE_JOURNAL_OK);
    item.operation = LAIUE_KV_INSERT;
    item.expectedVersion = 0u;
    CHECK(LaiueKvCommit(store, 0u, &item, 1u) == LAIUE_JOURNAL_OK);
    item.operation = LAIUE_KV_DELETE;
    item.value = (LaiueKvSlice){0};
    item.expectedVersion = 1u;
    CHECK(LaiueKvCommit(store, 1u, &item, 1u) == LAIUE_JOURNAL_OK);
    RejectGet(store, item.key, LAIUE_JOURNAL_MISSING);
    LaiueKvClose(store);
    CHECK(LaiueKvOpen(provider, path, 2u, &store) == LAIUE_JOURNAL_OK);
    RejectGet(store, item.key, LAIUE_JOURNAL_MISSING);
    LaiueKvClose(store);
    CHECK(PlatformFileDeleteUtf8(path));
    CheckIndexChanges(provider, path);
    LAIUE_TEST_SUCCESS();
}
