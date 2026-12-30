#include "kv/kv.h"
#include "platform/system.h"

#include <string.h>

/* Journal sequence 1 identifies this format. Each later packet is a
 * little-endian count followed by (operation, key size, value size,
 * expected key version, key, value). The journal validates lengths
 * and checks the sequence before invoking our replay visitor. */
static const uint8_t marker[] = {'L', 'A', 'I', 'U', 'E', 'K', 'V', 1};
enum
{
    COUNT_BYTES = 4,
    CHANGE_BYTES = 20
};

typedef struct Entry
{
    uint64_t version;
    uint32_t keySize;
    uint32_t valueSize;
    /* Key then value, both owned by this allocation. */
} Entry;

typedef struct Pending
{
    LaiueKvMutation change;
    uint32_t position;
    Entry *next;
} Pending;

/* Short transactions avoid a heap round trip. Keep the scratch space
 * within one KiB in both the live writer and the replay visitor. */
enum
{
    LOCAL_BATCH = 16
};

_Static_assert(LAIUE_KV_MAX_KEYS <= UINT16_MAX + 1u, "Spare index slots must fit in uint16_t");

struct LaiueKv
{
    const LaiueJournalServiceV1 *provider;
    LaiueJournal *log;
    Entry **index;
    uint32_t count;
    uint32_t bytes;
    uint64_t sequence;
    uint32_t fault;
    bool visiting;
    bool front;     /* Spare slots precede the live range for descending inserts. */
    uint16_t spare; /* Unused pointer slots. The live key count is limited to 65536. */
};

static LaiueKvSlice Key(const Entry *entry)
{
    return (LaiueKvSlice){entry + 1, entry->keySize};
}

static LaiueKvSlice Value(const Entry *entry)
{
    return (LaiueKvSlice){(const uint8_t *)(entry + 1) + entry->keySize, entry->valueSize};
}

/* A machine-word key can be compared at a fixed width. */
static int CompareBytes(const void *a, const void *b, uint32_t size)
{
    return size == sizeof(uint64_t) ? memcmp(a, b, sizeof(uint64_t)) : memcmp(a, b, size);
}

static int Compare(LaiueKvSlice a, LaiueKvSlice b)
{
    const uint32_t common = a.size < b.size ? a.size : b.size;
    const int order = common ? CompareBytes(a.data, b.data, common) : 0;
    return order ? order : (a.size > b.size) - (a.size < b.size);
}

typedef struct Lookup
{
    uint32_t position;
    const Entry *entry;
} Lookup;

/* Keys are unique. A match already identifies the lower bound. */
static Lookup FindRange(const LaiueKv *store, LaiueKvSlice key, uint32_t begin, uint32_t end)
{
    while (begin < end)
    {
        const uint32_t mid = begin + (end - begin) / 2u;
        const Entry *entry = store->index[mid];
        /* Fixed-width keys need no length tie-breaker. */
        const int cmp = entry->keySize == key.size ? CompareBytes(entry + 1, key.data, key.size)
                                                   : Compare(Key(entry), key);
        if (!cmp)
            return (Lookup){mid, entry};
        if (cmp < 0)
            begin = mid + 1u;
        else
            end = mid;
    }
    return (Lookup){begin, NULL};
}

static Lookup Find(const LaiueKv *store, LaiueKvSlice key)
{
    return FindRange(store, key, 0u, store->count);
}

uint64_t LaiueKvSequence(const LaiueKv *store)
{
    return store ? store->sequence : 0u;
}

uint32_t LaiueKvGet(const LaiueKv *store, LaiueKvSlice key, LaiueKvSlice *value, uint64_t *version)
{
    if (!store || !key.data || !key.size || !value || !version)
        return LAIUE_JOURNAL_INVALID;
    if (store->fault)
        return store->fault;
    if (key.size > LAIUE_KV_MAX_KEY)
        return LAIUE_JOURNAL_LIMIT;
    const Entry *entry = Find(store, key).entry;
    if (!entry)
        return LAIUE_JOURNAL_MISSING;
    *value = Value(entry);
    *version = entry->version;
    return LAIUE_JOURNAL_OK;
}

uint32_t LaiueKvVisit(LaiueKv *store, LaiueKvSlice prefix, LaiueKvVisitor visitor, void *context)
{
    if (!store || !visitor || (!prefix.data && prefix.size))
        return LAIUE_JOURNAL_INVALID;
    if (store->fault)
        return store->fault;
    if (store->visiting)
        return LAIUE_JOURNAL_BUSY;
    if (prefix.size > LAIUE_KV_MAX_KEY)
        return LAIUE_JOURNAL_LIMIT;
    store->visiting = true;
    uint32_t result = LAIUE_JOURNAL_OK;
    for (uint32_t i = Find(store, prefix).position; i < store->count; ++i)
    {
        const Entry *entry = store->index[i];
        const LaiueKvSlice key = Key(entry);
        if (prefix.size > key.size ||
            (prefix.size && memcmp(prefix.data, key.data, prefix.size) != 0))
            break;
        if (!visitor(context, key, Value(entry), entry->version))
        {
            result = LAIUE_JOURNAL_STOPPED;
            break;
        }
    }
    store->visiting = false;
    return result;
}

static void Write(uint8_t *dst, uint64_t value, uint32_t size)
{
    for (uint32_t i = 0u; i < size; ++i)
    {
        dst[i] = (uint8_t)value;
        value >>= 8u;
    }
}

static uint64_t Read(const uint8_t *src, uint32_t size)
{
    uint64_t value = 0u;
    while (size)
        value = (value << 8u) | src[--size];
    return value;
}

static uint32_t Append(LaiueKv *store, const Pending *items, uint32_t count, uint32_t size)
{
    uint8_t *packet = PlatformAllocate(size, false);
    if (!packet)
        return LAIUE_JOURNAL_OUT_OF_MEMORY;
    Write(packet, count, 4u);
    uint8_t *p = packet + COUNT_BYTES;
    for (uint32_t i = 0u; i < count; ++i)
    {
        const LaiueKvMutation *m = &items[i].change;
        Write(p, m->operation, 4u);
        Write(p + 4, m->key.size, 4u);
        Write(p + 8, m->value.size, 4u);
        Write(p + 12, m->expectedVersion, 8u);
        p += CHANGE_BYTES;
        memcpy(p, m->key.data, m->key.size);
        p += m->key.size;
        if (m->value.size)
            memcpy(p, m->value.data, m->value.size);
        p += m->value.size;
    }
    const uint32_t result = store->provider->append(store->log, store->sequence + 1u, packet, size);
    PlatformFree(packet);
    if (result != LAIUE_JOURNAL_OK && result != LAIUE_JOURNAL_OUT_OF_MEMORY &&
        result != LAIUE_JOURNAL_LIMIT)
        store->fault = result;
    return result;
}

/* The prefix is sorted and owns no entries yet. Shift directly for short
 * prefixes or local swaps. For distant inserts, search before shifting. */
static bool InsertChange(Pending *items, uint32_t i, const LaiueKvMutation *m)
{
    uint32_t j = i;
    const uint32_t limit = i >= 28u ? i - 4u : 0u;
    while (j > limit)
    {
        const int cmp = Compare(items[j - 1u].change.key, m->key);
        if (cmp < 0)
            break;
        if (!cmp)
            return false;
        items[j].change = items[j - 1u].change;
        --j;
    }
    if (j && j == limit)
    {
        /* Descending input inserts at the front every time. */
        const int first = Compare(items[0].change.key, m->key);
        if (!first)
            return false;
        uint32_t lo = first < 0 ? 1u : 0u, hi = first < 0 ? j : 0u;
        while (lo < hi)
        {
            const uint32_t mid = lo + (hi - lo) / 2u;
            const int cmp = Compare(items[mid].change.key, m->key);
            if (!cmp)
                return false;
            if (cmp < 0)
                lo = mid + 1u;
            else
                hi = mid;
        }
        for (uint32_t tail = j; tail > lo; --tail)
            items[tail].change = items[tail - 1u].change;
        j = lo;
    }
    if (j != i)
        items[j].change = *m;
    return true;
}

/* Validate all conditions against the same snapshot. Bounds on individual
 * spans and batch length keep all size and count arithmetic within uint32_t. */
static uint32_t Prepare(LaiueKv *store, Pending *items, uint32_t count, uint32_t *keys,
                        uint32_t *bytes, uint32_t *packetSize)
{
    for (uint32_t i = 0u; i < count; ++i)
    {
        const LaiueKvMutation m = items[i].change;
        if (!m.key.data || !m.key.size || (m.value.size && !m.value.data) ||
            m.operation < LAIUE_KV_INSERT || m.operation > LAIUE_KV_DELETE ||
            (m.operation == LAIUE_KV_DELETE && m.value.size) ||
            ((m.operation == LAIUE_KV_INSERT) != (m.expectedVersion == 0u)))
            return LAIUE_JOURNAL_INVALID;
        if (m.key.size > LAIUE_KV_MAX_KEY || m.value.size > LAIUE_KV_MAX_VALUE)
            return LAIUE_JOURNAL_LIMIT;
        *packetSize += CHANGE_BYTES + m.key.size + m.value.size;
        if (*packetSize > LAIUE_KV_MAX_PACKET)
            return LAIUE_JOURNAL_LIMIT;
        if (!InsertChange(items, i, &m))
            return LAIUE_JOURNAL_INVALID;
    }
    /* A sorted batch entirely before or after the live range shares
     * one insertion point. Still check every version and size below. */
    uint32_t position = 0u;
    bool outside = false;
    if (count > 1u && store->count && items[0].change.operation == LAIUE_KV_INSERT)
    {
        if (Compare(items[0].change.key, Key(store->index[store->count - 1u])) > 0)
        {
            position = store->count;
            outside = true;
        }
        else
            outside = Compare(items[count - 1u].change.key, Key(store->index[0])) < 0;
    }
    /* For larger batches, walk at most count block boundaries in total.
     * Each binary search then touches only one block of the sorted index. */
    const uint32_t step = count > LOCAL_BATCH ? (store->count + count - 1u) / count : store->count;
    uint32_t begin = 0u, end = step;
    for (uint32_t i = 0u; i < count; ++i)
    {
        const LaiueKvMutation *m = &items[i].change;
        while (!outside && end < store->count && Compare(Key(store->index[end - 1u]), m->key) < 0)
        {
            begin = end;
            end += step;
            if (end > store->count)
                end = store->count;
        }
        const Lookup found =
            outside ? (Lookup){position, NULL} : FindRange(store, m->key, begin, end);
        items[i].position = found.position;
        items[i].next = NULL; /* Cleanup may visit every slot after a partial allocation. */
        const Entry *old = found.entry;
        if ((old ? old->version : 0u) != m->expectedVersion)
            return LAIUE_JOURNAL_CONFLICT;
        if (old)
        {
            --*keys;
            *bytes -= old->keySize + old->valueSize;
        }
        if (m->operation != LAIUE_KV_DELETE)
        {
            ++*keys;
            *bytes += m->key.size + m->value.size;
        }
    }
    return *keys > LAIUE_KV_MAX_KEYS || *bytes > LAIUE_KV_MAX_BYTES ? LAIUE_JOURNAL_LIMIT
                                                                    : LAIUE_JOURNAL_OK;
}

static Entry *MakeEntry(const LaiueKvMutation *m, uint64_t version)
{
    Entry *entry = PlatformAllocate(sizeof(Entry) + m->key.size + m->value.size, false);
    if (!entry)
        return NULL;
    *entry = (Entry){version, m->key.size, m->value.size};
    uint8_t *p = (uint8_t *)(entry + 1);
    memcpy(p, m->key.data, m->key.size);
    if (m->value.size)
        memcpy(p + m->key.size, m->value.data, m->value.size);
    return entry;
}

static void FreeIndex(LaiueKv *store)
{
    PlatformFree((void *)(store->front ? store->index - store->spare : store->index));
}

/* Insertions shift untouched spans to the right. Walk backwards so each
 * source is still intact, including when several keys enter the same gap. */
static void InsertInPlace(LaiueKv *store, const Pending *items, uint32_t count, uint32_t shift)
{
    uint32_t end = store->count;
    for (uint32_t i = count; i > 0u; --i)
    {
        const uint32_t at = items[i - 1u].position;
        /* A replaced entry consumes one old slot, but no new slot. */
        const bool insert = items[i - 1u].change.operation == LAIUE_KV_INSERT;
        const uint32_t start = at + !insert;
        if (shift && start < end)
            memmove((void *)(store->index + start + shift), (const void *)(store->index + start),
                    (end - start) * sizeof(*store->index));
        shift -= insert;
        store->index[at + shift] = items[i - 1u].next;
        end = at;
    }
}

/* A forward pass builds a new index, closes gaps after deletions, or
 * inserts into leading spare slots. In place, dst never overtakes src. */
static void MergeIndex(const LaiueKv *store, Entry **index, const Pending *items, uint32_t count)
{
    uint32_t src = 0u, dst = 0u;
    for (uint32_t i = 0u; i < count; ++i)
    {
        const uint32_t at = items[i].position;
        if (at > src)
        {
            if (index + dst != store->index + src)
                memmove((void *)(index + dst), (const void *)(store->index + src),
                        (at - src) * sizeof(*index));
            dst += at - src;
        }
        src = at + (items[i].change.operation != LAIUE_KV_INSERT);
        if (items[i].next)
            index[dst++] = items[i].next;
    }
    if (src < store->count && index + dst != store->index + src)
        memmove((void *)(index + dst), (const void *)(store->index + src),
                (store->count - src) * sizeof(*index));
}

/* Reserve all memory before the durable append. A failed transaction
 * cannot invalidate any borrowed keys or values. */
static uint32_t Apply(LaiueKv *store, Pending *items, uint32_t count, bool replay)
{
    uint32_t keys = store->count;
    uint32_t bytes = store->bytes;
    uint32_t packetSize = COUNT_BYTES;
    uint32_t result = Prepare(store, items, count, &keys, &bytes, &packetSize);
    if (result != LAIUE_JOURNAL_OK)
        return result;

    /* Only inserts and deletes move keys. An update in the same commit
     * must not force a new index or discard its spare capacity. */
    uint32_t edits = 0u;
    for (uint32_t i = 0u; i < count; ++i)
    {
        const LaiueKvMutation *m = &items[i].change;
        edits += m->operation != LAIUE_KV_UPDATE;
        if (m->operation != LAIUE_KV_DELETE)
        {
            items[i].next = MakeEntry(m, store->sequence + 1u);
            if (!items[i].next)
            {
                result = LAIUE_JOURNAL_OUT_OF_MEMORY;
                break;
            }
        }
    }
    Entry **replacement = NULL;
    uint32_t capacity = store->count + store->spare;
    const bool insert = keys == store->count + edits;
    const bool remove = keys + edits == store->count;
    const bool reuse = (insert && keys <= capacity) ||
                       (!store->front && remove && keys && keys >= capacity - capacity / 4u);
    if (result == LAIUE_JOURNAL_OK && edits && !reuse && keys)
    {
        /* Keep indexes that fit a single batch exact on growth. Earlier
         * reservations slowed subsequent full batches on the Windows heap.
         * Larger indexes grow by 1/8 and shrink above 1/4 idle slots. */
        const uint32_t growth = capacity + capacity / 8u;
        capacity = insert && capacity >= LAIUE_KV_MAX_BATCH && growth > keys ? growth : keys;
        if (capacity > LAIUE_KV_MAX_KEYS)
            capacity = LAIUE_KV_MAX_KEYS;
        replacement = (Entry **)PlatformAllocate(sizeof(*replacement) * capacity, false);
        if (!replacement && capacity > keys)
        {
            capacity = keys;
            replacement = (Entry **)PlatformAllocate(sizeof(*replacement) * capacity, false);
        }
        if (!replacement)
            result = LAIUE_JOURNAL_OUT_OF_MEMORY;
    }
    if (!replay && result == LAIUE_JOURNAL_OK)
        result = Append(store, items, count, packetSize);
    if (result != LAIUE_JOURNAL_OK)
    {
        for (uint32_t i = 0u; i < count; ++i)
            PlatformFree(items[i].next);
        PlatformFree((void *)replacement);
        return result;
    }

    for (uint32_t i = 0u; i < count; ++i)
    {
        const uint32_t at = items[i].position;
        if (items[i].change.operation != LAIUE_KV_INSERT)
            PlatformFree(store->index[at]);
        if (!edits)
            store->index[at] = items[i].next;
    }
    if (edits)
    {
        const bool front = reuse ? store->front : insert && items[count - 1u].position == 0u;
        Entry **index = reuse ? store->index : replacement;
        if (front)
            index = reuse ? index - edits : index + (capacity - keys);
        if (reuse && insert && !front)
            InsertInPlace(store, items, count, edits);
        else if (keys)
            MergeIndex(store, index, items, count);
        if (!reuse)
            FreeIndex(store);
        store->index = index;
        store->front = front && capacity > keys;
        store->spare = keys ? (uint16_t)(capacity - keys) : 0u;
    }
    store->count = keys;
    store->bytes = bytes;
    ++store->sequence;
    return LAIUE_JOURNAL_OK;
}

uint32_t LaiueKvCommit(LaiueKv *store, uint64_t expectedCommit, const LaiueKvMutation *changes,
                       uint32_t count)
{
    if (!store || !changes || !count)
        return LAIUE_JOURNAL_INVALID;
    if (store->fault)
        return store->fault;
    if (store->visiting)
        return LAIUE_JOURNAL_BUSY;
    if (expectedCommit != store->sequence)
        return LAIUE_JOURNAL_CONFLICT;
    if (count > LAIUE_KV_MAX_BATCH)
        return LAIUE_JOURNAL_LIMIT;
    Pending local[LOCAL_BATCH];
    Pending *items = count <= LOCAL_BATCH ? local : PlatformAllocate(sizeof(*items) * count, false);
    if (!items)
        return LAIUE_JOURNAL_OUT_OF_MEMORY;
    for (uint32_t i = 0u; i < count; ++i)
        items[i].change = changes[i];
    const uint32_t result = Apply(store, items, count, false);
    if (items != local)
        PlatformFree(items);
    return result;
}

static bool Decode(Pending *items, uint32_t count, const uint8_t *p, uint32_t left)
{
    for (uint32_t i = 0u; i < count; ++i)
    {
        if (left < CHANGE_BYTES)
            return false;
        LaiueKvMutation *m = &items[i].change;
        m->operation = (uint32_t)Read(p, 4u);
        m->key.size = (uint32_t)Read(p + 4, 4u);
        m->value.size = (uint32_t)Read(p + 8, 4u);
        m->expectedVersion = Read(p + 12, 8u);
        left -= CHANGE_BYTES;
        p += CHANGE_BYTES;
        if (m->key.size > left || m->value.size > left - m->key.size)
            return false;
        m->key.data = p;
        m->value.data = p + m->key.size;
        p += m->key.size + m->value.size;
        left -= m->key.size + m->value.size;
    }
    return left == 0u;
}

static bool Replay(void *context, uint64_t sequence, const void *data, uint32_t size)
{
    LaiueKv *store = context;
    store->fault = LAIUE_JOURNAL_CORRUPT;
    if (sequence == 1u)
    {
        if (size != sizeof(marker) || memcmp(data, marker, sizeof(marker)) != 0)
            return false;
        store->fault = LAIUE_JOURNAL_OK;
        return true;
    }
    if (sequence != store->sequence + 2u || size < COUNT_BYTES)
        return false;
    const uint32_t count = (uint32_t)Read(data, 4u);
    if (!count || count > LAIUE_KV_MAX_BATCH)
        return false;
    Pending local[LOCAL_BATCH];
    Pending *items = count <= LOCAL_BATCH ? local : PlatformAllocate(sizeof(*items) * count, false);
    if (!items)
    {
        store->fault = LAIUE_JOURNAL_OUT_OF_MEMORY;
        return false;
    }
    if (Decode(items, count, (const uint8_t *)data + COUNT_BYTES, size - COUNT_BYTES))
    {
        const uint32_t result = Apply(store, items, count, true);
        if (result == LAIUE_JOURNAL_OK || result == LAIUE_JOURNAL_OUT_OF_MEMORY)
            store->fault = result;
    }
    if (items != local)
        PlatformFree(items);
    return store->fault == LAIUE_JOURNAL_OK;
}

uint32_t LaiueKvCapture(LaiueKv *store, uint64_t expectedCommit, LaiueJournalSnapshot **out)
{
    if (!out)
        return LAIUE_JOURNAL_INVALID;
    *out = NULL;
    if (!store)
        return LAIUE_JOURNAL_INVALID;
    if (store->fault)
        return store->fault;
    if (store->visiting)
        return LAIUE_JOURNAL_BUSY;
    if (expectedCommit != store->sequence)
        return LAIUE_JOURNAL_CONFLICT;
    const LaiueJournalServiceV1 *provider = store->provider;
    if (provider->structSize < sizeof(*provider) || !provider->capture || !provider->copySnapshot ||
        !provider->releaseSnapshot)
        return LAIUE_JOURNAL_UNSUPPORTED;
    /* Journal record 1 is the KV format marker. */
    return provider->capture(store->log, store->sequence + 1u, out);
}

void LaiueKvClose(LaiueKv *store)
{
    if (!store || store->visiting)
        return;
    if (store->log)
        store->provider->close(store->log);
    for (uint32_t i = 0u; i < store->count; ++i)
        PlatformFree(store->index[i]);
    FreeIndex(store);
    PlatformFree(store);
}

static uint32_t Start(const LaiueJournalServiceV1 *provider, const char *path, uint64_t minimum,
                      LaiueKv **out, bool create)
{
    if (!out)
        return LAIUE_JOURNAL_INVALID;
    *out = NULL;
    if (!provider || provider->structSize < LAIUE_JOURNAL_SERVICE_V1_BASE_SIZE ||
        provider->abiVersion != LAIUE_JOURNAL_SERVICE_ABI_VERSION_1 || !provider->create ||
        !provider->open || !provider->append || !provider->sequence || !provider->replay ||
        !provider->close || !path || !*path)
        return LAIUE_JOURNAL_INVALID;
    LaiueKv *store = PlatformAllocate(sizeof(*store), true);
    if (!store)
        return LAIUE_JOURNAL_OUT_OF_MEMORY;
    store->provider = provider;
    uint32_t result;
    if (create)
    {
        result = provider->create(path, LAIUE_KV_MAX_PACKET, &store->log);
        if (result == LAIUE_JOURNAL_OK)
            result = provider->append(store->log, 0u, marker, sizeof(marker));
    }
    else
    {
        result = provider->open(path, LAIUE_KV_MAX_PACKET, 0u, &store->log);
        if (result == LAIUE_JOURNAL_OK)
        {
            result = provider->replay(store->log, Replay, store);
            if (store->fault)
                result = store->fault;
            if (result == LAIUE_JOURNAL_OK &&
                provider->sequence(store->log) != store->sequence + 1u)
                result = LAIUE_JOURNAL_CORRUPT;
            if (result == LAIUE_JOURNAL_OK && store->sequence < minimum)
                result = LAIUE_JOURNAL_CONFLICT;
        }
    }
    if (result == LAIUE_JOURNAL_OK)
        *out = store;
    else
        LaiueKvClose(store);
    return result;
}

uint32_t LaiueKvOpen(const LaiueJournalServiceV1 *provider, const char *path, uint64_t minimum,
                     LaiueKv **out)
{
    return Start(provider, path, minimum, out, false);
}

uint32_t LaiueKvCreate(const LaiueJournalServiceV1 *provider, const char *path, LaiueKv **out)
{
    return Start(provider, path, 0u, out, true);
}
