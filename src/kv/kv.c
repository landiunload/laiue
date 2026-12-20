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
};

static LaiueKvSlice Key(const Entry *entry)
{
    return (LaiueKvSlice){entry + 1, entry->keySize};
}

static LaiueKvSlice Value(const Entry *entry)
{
    return (LaiueKvSlice){(const uint8_t *)(entry + 1) + entry->keySize, entry->valueSize};
}

static int Compare(LaiueKvSlice a, LaiueKvSlice b)
{
    const uint32_t common = a.size < b.size ? a.size : b.size;
    const int order = common ? memcmp(a.data, b.data, common) : 0;
    return order ? order : (a.size > b.size) - (a.size < b.size);
}

typedef struct Lookup
{
    uint32_t position;
    const Entry *entry;
} Lookup;

/* Keys are unique. A match already identifies the lower bound. */
static Lookup Find(const LaiueKv *store, LaiueKvSlice key)
{
    uint32_t begin = 0u, end = store->count;
    while (begin < end)
    {
        const uint32_t mid = begin + (end - begin) / 2u;
        const Entry *entry = store->index[mid];
        /* Fixed-width keys need no length tie-breaker. */
        const int cmp = entry->keySize == key.size ? memcmp(entry + 1, key.data, key.size)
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
 * prefixes or local swaps. For distant inserts use one bulk move. */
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
        memmove(items + lo + 1u, items + lo, (j - lo) * sizeof(*items));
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
    for (uint32_t i = 0u; i < count; ++i)
    {
        const LaiueKvMutation *m = &items[i].change;
        const Lookup found = Find(store, m->key);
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

/* Insert/delete batches merge sorted changes with existing pointers in
 * one pass. Pure updates only replace the touched slots. Allocation and
 * the durable append must finish before publication can begin. */
static uint32_t Apply(LaiueKv *store, Pending *items, uint32_t count, bool replay)
{
    uint32_t keys = store->count;
    uint32_t bytes = store->bytes;
    uint32_t packetSize = COUNT_BYTES;
    uint32_t result = Prepare(store, items, count, &keys, &bytes, &packetSize);
    if (result != LAIUE_JOURNAL_OK)
        return result;

    bool rebuild = false;
    for (uint32_t i = 0u; i < count; ++i)
    {
        const LaiueKvMutation *m = &items[i].change;
        if (m->operation != LAIUE_KV_UPDATE)
            rebuild = true;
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
    Entry **index = NULL;
    if (result == LAIUE_JOURNAL_OK && rebuild && keys)
    {
        index = (Entry **)PlatformAllocate(sizeof(*index) * keys, false);
        if (!index)
            result = LAIUE_JOURNAL_OUT_OF_MEMORY;
    }
    if (index)
    {
        uint32_t src = 0u, dst = 0u;
        for (uint32_t i = 0u; i < count; ++i)
        {
            const uint32_t at = items[i].position;
            if (at > src)
            {
                memcpy((void *)(index + dst), (const void *)(store->index + src),
                       (at - src) * sizeof(*index));
                dst += at - src;
            }
            src = at + (items[i].change.operation != LAIUE_KV_INSERT);
            if (items[i].next)
                index[dst++] = items[i].next;
        }
        if (src < store->count)
            memcpy((void *)(index + dst), (const void *)(store->index + src),
                   (store->count - src) * sizeof(*index));
    }
    if (!replay && result == LAIUE_JOURNAL_OK)
        result = Append(store, items, count, packetSize);
    if (result != LAIUE_JOURNAL_OK)
    {
        for (uint32_t i = 0u; i < count; ++i)
            PlatformFree(items[i].next);
        PlatformFree((void *)index);
        return result;
    }

    for (uint32_t i = 0u; i < count; ++i)
    {
        const uint32_t at = items[i].position;
        if (items[i].change.operation != LAIUE_KV_INSERT)
            PlatformFree(store->index[at]);
        if (!rebuild)
            store->index[at] = items[i].next;
    }
    if (rebuild)
    {
        PlatformFree((void *)store->index);
        store->index = index;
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
    PlatformFree((void *)store->index);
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
