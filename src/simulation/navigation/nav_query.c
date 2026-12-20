#include "navigation/nav_internal.h"

#include <string.h>

#if defined(_M_X64) || defined(__x86_64__) || defined(__SSE2__)
#define LAIUE_NAV_SQRT_SSE2 1
#include <emmintrin.h>
#elif defined(_M_ARM64) || defined(__aarch64__)
#define LAIUE_NAV_SQRT_NEON 1
#if defined(_MSC_VER) && !defined(__clang__)
#include <arm64_neon.h>
#else
#include <arm_neon.h>
#endif
#endif

static bool HeapLess(const NavHeapEntry *first, const NavHeapEntry *second)
{
    if (first->f != second->f)
        return first->f < second->f;
    if (first->g != second->g)
        return first->g > second->g;
    return first->node < second->node;
}

static void SiftUp(LaiueNavQuery *query, uint32_t index, NavHeapEntry entry)
{
    while (index != 0u)
    {
        const uint32_t parent = (index - 1u) / 2u;
        if (!HeapLess(&entry, &query->heap[parent]))
            break;
        query->heap[index] = query->heap[parent];
        index = parent;
    }
    query->heap[index] = entry;
}

/* Окно целых оценок f. Списки внутри каждого значения упорядочены
 * как в куче. Индексы с единицы переживают перемещение массива. */
#define NAV_BUCKET_COUNT 512u
#define NAV_BUCKET_SCAN_LIMIT 32u

struct NavBuckets
{
    uint64_t minimum;
    uint32_t freeHead;
    uint32_t used;
    uint32_t heads[NAV_BUCKET_COUNT];
};

static bool BucketPush(LaiueNavQuery *query, NavHeapEntry entry)
{
    NavBuckets *buckets = query->buckets;
    if (entry.f < buckets->minimum || entry.f - buckets->minimum >= NAV_BUCKET_COUNT)
        return false;
    uint32_t *link = &buckets->heads[entry.f % NAV_BUCKET_COUNT];
    uint32_t steps = 0u;
    while (*link != 0u)
    {
        NavHeapEntry *current = &query->heap[*link - 1u];
        if (HeapLess(&entry, current))
            break;
        if (++steps == NAV_BUCKET_SCAN_LIMIT)
            return false;
        link = &current->next;
    }
    uint32_t slot = buckets->freeHead;
    if (slot != 0u)
        buckets->freeHead = query->heap[slot - 1u].next;
    else
        slot = ++buckets->used;
    entry.next = *link;
    *link = slot;
    query->heap[slot - 1u] = entry;
    return true;
}

/* Широкий разброс цен или много равных оценок. Возвращаемся к куче
 * до конца поиска, уплотняя живые записи в том же массиве. */
static void RestoreHeap(LaiueNavQuery *query)
{
    query->useBuckets = false;
    query->heapCount = 0u;
    for (uint32_t i = 0u; i < query->buckets->used; ++i)
        if (query->heap[i].node != NAV_NONE)
            SiftUp(query, query->heapCount++, query->heap[i]);
}

/* До 128 записей обычная куча дешевле. При переходе BucketPush
 * переписывает каждую запись на том же месте, меняя лишь связь next.
 * При отказе исходная куча остаётся корректной. */
static bool StartBuckets(LaiueNavQuery *query)
{
    /* При большом разбросе или множестве одинаковых оценок оставляем
     * исходную кучу, не выделяя память и не строя длинный список. */
    const uint64_t minimum = query->heap[0].f;
    uint32_t ties = 0u;
    for (uint32_t i = 0u; i < query->heapCount; ++i)
    {
        const uint64_t offset = query->heap[i].f - minimum;
        if (offset >= NAV_BUCKET_COUNT || (offset == 0u && ++ties == NAV_BUCKET_SCAN_LIMIT))
            return false;
    }
    if (query->buckets == NULL)
        query->buckets = PlatformAllocate(sizeof(*query->buckets), false);
    if (query->buckets == NULL)
        return false;
    memset(query->buckets, 0, sizeof(*query->buckets));
    query->buckets->minimum = minimum;
    for (uint32_t i = 0u; i < query->heapCount; ++i)
        if (!BucketPush(query, query->heap[i]))
            return false;
    return true;
}

static bool ReserveEntry(LaiueNavQuery *query)
{
    if (query->heapCount == query->heapCapacity)
    {
        if (query->heapCapacity > UINT32_MAX / 2u)
            return false;
        const uint32_t capacity = query->heapCapacity == 0u ? 256u : query->heapCapacity * 2u;
        NavHeapEntry *grown =
            PlatformReallocate(query->heap, (size_t)capacity * sizeof(*grown), false);
        if (grown == NULL)
            return false;
        query->heap = grown;
        query->heapCapacity = capacity;
    }
    return true;
}

bool NavHeapPush(LaiueNavQuery *query, uint64_t f, uint64_t g, uint32_t node)
{
    if (!ReserveEntry(query))
        return false;
    const NavHeapEntry entry = {f, g, node, 0u};
    SiftUp(query, query->heapCount++, entry);
    return true;
}

bool NavFrontierPush(LaiueNavQuery *query, uint64_t f, uint64_t g, uint32_t node)
{
    if (query->heapCount == 128u && query->tryBuckets)
    {
        query->tryBuckets = false;
        query->useBuckets = StartBuckets(query);
    }
    if (query->useBuckets)
    {
        if (!ReserveEntry(query))
            return false;
        const NavHeapEntry entry = {f, g, node, 0u};
        if (BucketPush(query, entry))
        {
            ++query->heapCount;
            return true;
        }
        RestoreHeap(query);
    }
    return NavHeapPush(query, f, g, node);
}

NavHeapEntry NavFrontierPop(LaiueNavQuery *query)
{
    if (query->useBuckets)
    {
        NavBuckets *buckets = query->buckets;
        /* На узкой дороге между соседними оценками могут оставаться
         * сотни пустых групп. Ограничиваем поиск так же, как вставку. */
        const uint64_t previous = buckets->minimum;
        while (buckets->heads[buckets->minimum % NAV_BUCKET_COUNT] == 0u)
        {
            if (++buckets->minimum - previous == NAV_BUCKET_SCAN_LIMIT)
            {
                RestoreHeap(query);
                return NavHeapPop(query);
            }
        }
        uint32_t *head = &buckets->heads[buckets->minimum % NAV_BUCKET_COUNT];
        const uint32_t slot = *head;
        NavHeapEntry *entry = &query->heap[slot - 1u];
        const NavHeapEntry top = *entry;
        *head = top.next;
        entry->node = NAV_NONE;
        entry->next = buckets->freeHead;
        buckets->freeHead = slot;
        if (--query->heapCount == 0u)
            query->useBuckets = false;
        return top;
    }
    return NavHeapPop(query);
}

NavHeapEntry NavHeapPop(LaiueNavQuery *query)
{
    const NavHeapEntry top = query->heap[0];
    const NavHeapEntry last = query->heap[--query->heapCount];
    const uint32_t count = query->heapCount;
    uint32_t index = 0u;
    for (;;)
    {
        const uint32_t left = index * 2u + 1u;
        if (left >= count)
            break;
        uint32_t child = left;
        if (left + 1u < count)
            child += (uint32_t)HeapLess(&query->heap[left + 1u], &query->heap[left]);
        query->heap[index] = query->heap[child];
        index = child;
    }
    /* Последний элемент обычно остаётся внизу. Сначала поднимаем
     * меньших детей до листа, затем ищем место снизу вверх. */
    if (count != 0u)
        SiftUp(query, index, last);
    return top;
}

bool NavQueryReset(LaiueNavQuery *query, uint32_t nodeCount)
{
    if (nodeCount > query->capacity)
    {
        uint32_t capacity = query->capacity == 0u ? 1024u : query->capacity;
        while (capacity < nodeCount)
            capacity = capacity > UINT32_MAX / 2u ? nodeCount : capacity * 2u;
        NavNodeState *nodes = PlatformAllocate((size_t)capacity * sizeof(*nodes), true);
        if (nodes == NULL)
            return false;
        PlatformFree(query->nodes);
        query->nodes = nodes;
        query->capacity = capacity;
        query->currentStamp = 0u;
    }
    /* Две отметки на поиск. Любая старая отметка строго меньше текущей,
     * поэтому при переполнении очищаем и неиспользуемый хвост массива. */
    query->currentStamp += 2u;
    if (query->currentStamp == 0u)
    {
        if (query->capacity != 0u)
            memset(query->nodes, 0, (size_t)query->capacity * sizeof(*query->nodes));
        query->currentStamp = 2u;
    }
    query->heapCount = 0u;
    query->tryBuckets = query->kind == NAV_SEARCH_GRAPH;
    query->useBuckets = false;
    query->expansions = 0u;
    query->foundCost = 0u;
    query->failure = LAIUE_NAV_OK;
    return true;
}

static uint64_t SqrtEstimate(uint64_t value)
{
#if defined(LAIUE_NAV_SQRT_SSE2)
    /* Значение до 2^63 переводится в double без потери порядка величины. */
    const double estimate = _mm_cvtsd_f64(
        _mm_sqrt_sd(_mm_setzero_pd(), _mm_set_sd((double)(int64_t)(value >> 1u) * 2.0)));
    return (uint64_t)(int64_t)estimate;
#elif defined(LAIUE_NAV_SQRT_NEON)
    const float64x1_t estimate = vsqrt_f64(vdup_n_f64((double)(int64_t)(value >> 1u) * 2.0));
    return (uint64_t)(int64_t)vget_lane_f64(estimate, 0);
#else
    /* Побитовый метод без плавающей точки. */
    uint64_t result = 0u;
    uint64_t bit = UINT64_C(1) << 62u;
    while (bit > value)
        bit >>= 2u;
    while (bit != 0u)
    {
        if (value >= result + bit)
        {
            value -= result + bit;
            result = (result >> 1u) + bit;
        }
        else
            result >>= 1u;
        bit >>= 2u;
    }
    return result;
#endif
}

uint64_t NavIntegerSqrt(uint64_t value)
{
    /* Округления оставляют оценку в пределах единицы от floor(sqrt(value)) при
     * любом режиме плавающей точки, поэтому хватает одной целой поправки в каждую
     * сторону, и детерминизм от плавающей точки не зависит. Циклов здесь нет
     * намеренно: компилятор векторизует их, а шагов почти всегда ноль. */
    uint64_t root = SqrtEstimate(value);
    if (root > UINT64_C(0xFFFFFFFF))
        root = UINT64_C(0xFFFFFFFF);
    root -= (uint64_t)(root * root > value);
    /* Это (root + 1)^2 <= value без переполнения при root = 2^32 - 1. */
    root += (uint64_t)(root * (root + 2u) < value);
    return root;
}

LaiueNavStatus LaiueNavQueryCreate(LaiueNavQuery **outQuery)
{
    if (outQuery == NULL)
        return LAIUE_NAV_INVALID_ARGUMENT;
    *outQuery = PlatformAllocate(sizeof(LaiueNavQuery), true);
    return *outQuery == NULL ? LAIUE_NAV_OUT_OF_MEMORY : LAIUE_NAV_OK;
}

void LaiueNavQueryDestroy(LaiueNavQuery *query)
{
    if (query == NULL)
        return;
    PlatformFree(query->nodes);
    PlatformFree(query->buckets);
    PlatformFree(query->heap);
    PlatformFree(query);
}
