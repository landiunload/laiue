#include "navigation/nav_internal.h"
#include "test_runtime.h"

static void CheckSearchStamps(void)
{
    NavNodeState nodes[3] = {0};
    LaiueNavQuery query = {.nodes = nodes, .capacity = 3u};
    if (!NavQueryReset(&query, 3u))
        LaiueTestRuntimeExit(1);
    NavQuerySet(&query, 1u, 5u, 0u);
    NavQuerySet(&query, 2u, 9u, 1u);
    NavQueryClose(&query, 2u);
    if (NavQueryVisited(&query, 0u) || !NavQueryVisited(&query, 1u) || NavQueryClosed(&query, 1u) ||
        !NavQueryVisited(&query, 2u) || !NavQueryClosed(&query, 2u))
        LaiueTestRuntimeExit(1);

    query.currentStamp = UINT32_MAX - 1u;
    NavQuerySet(&query, 0u, 1u, NAV_NONE);
    NavQueryClose(&query, 0u);
    if (!NavQueryReset(&query, 1u) || NavQueryVisited(&query, 0u) || NavQueryVisited(&query, 1u) ||
        NavQueryVisited(&query, 2u))
    {
        LaiueTestRuntimeWrite("Stale search state after stamp wrap\n");
        LaiueTestRuntimeExit(1);
    }
}

static void CheckHeapOrder(void)
{
    // At equal f prefer larger g, then smaller node. Include a duplicate.
    const NavHeapEntry entries[] = {
        {8u, 3u, 5u, 0u}, {8u, 5u, 4u, 0u}, {7u, 2u, 3u, 0u}, {9u, 9u, 0u, 0u},
        {8u, 5u, 1u, 0u}, {8u, 5u, 4u, 0u}, {7u, 3u, 6u, 0u},
    };
    const uint32_t expected[] = {6u, 3u, 1u, 4u, 4u, 5u, 0u};
    NavHeapEntry heap[7];
    LaiueNavQuery query = {.heap = heap, .heapCapacity = 7u};
    for (uint32_t i = 0u; i < 7u; ++i)
        if (!NavHeapPush(&query, entries[i].f, entries[i].g, entries[i].node))
            LaiueTestRuntimeExit(1);
    for (uint32_t i = 0u; i < 7u; ++i)
        if (NavHeapPop(&query).node != expected[i] || query.heapCount != 6u - i)
        {
            LaiueTestRuntimeWrite("Unexpected open set order\n");
            LaiueTestRuntimeExit(1);
        }
}

static void CheckFrontier(bool condition)
{
    if (!condition)
    {
        LaiueTestRuntimeWrite("Frontier order or fallback failed\n");
        LaiueTestRuntimeExit(1);
    }
}

static void ComparePop(LaiueNavQuery *fast, LaiueNavQuery *plain)
{
    const NavHeapEntry a = NavFrontierPop(fast);
    const NavHeapEntry b = NavHeapPop(plain);
    CheckFrontier(a.f == b.f && a.g == b.g && a.node == b.node &&
                  fast->heapCount == plain->heapCount);
}

static void CheckBucketOrder(void)
{
    LaiueNavQuery *fast = NULL, *plain = NULL;
    CheckFrontier(LaiueNavQueryCreate(&fast) == LAIUE_NAV_OK &&
                  LaiueNavQueryCreate(&plain) == LAIUE_NAV_OK);
    fast->kind = NAV_SEARCH_GRAPH;
    for (uint32_t round = 0u; round < 4u; ++round)
    {
        CheckFrontier(NavQueryReset(fast, 1024u) && NavQueryReset(plain, 1024u));
        const uint64_t base = round == 3u ? UINT64_MAX - 511u : 500u;
        for (uint32_t i = 0u; i < 400u; ++i)
        {
            const uint64_t f = base + (i * 13u) % 211u;
            const uint64_t g = i % 23u;
            CheckFrontier(NavFrontierPush(fast, f, g, i) && NavHeapPush(plain, f, g, i));
        }
        CheckFrontier(fast->useBuckets && !plain->useBuckets);
        for (uint32_t i = 0u; i < 129u; ++i)
            ComparePop(fast, plain);
        // Reuse removed entries, then fall back with holes still in the array.
        for (uint32_t i = 0u; i < 40u; ++i)
        {
            const uint64_t f = round == 2u ? base + 250u : base + 250u + i;
            CheckFrontier(NavFrontierPush(fast, f, 1u, i) && NavHeapPush(plain, f, 1u, i));
        }
        if (round != 2u)
        {
            const uint64_t f = round == 0u   ? base - 1u
                               : round == 1u ? base + 512u + 128u
                                             : UINT64_MAX;
            CheckFrontier(NavFrontierPush(fast, f, 1u, 500u) && NavHeapPush(plain, f, 1u, 500u));
        }
        CheckFrontier(fast->useBuckets == (round == 3u));
        while (fast->heapCount != 0u)
            ComparePop(fast, plain);
    }
    // A broad junction can lead into a sparse, high-cost corridor.
    CheckFrontier(NavQueryReset(fast, 1024u) && NavQueryReset(plain, 1024u));
    for (uint32_t i = 0u; i < 130u; ++i)
    {
        const uint64_t f = i < 128u ? i : 380u + i;
        CheckFrontier(NavFrontierPush(fast, f, i, i) && NavHeapPush(plain, f, i, i));
    }
    for (uint32_t i = 0u; i < 128u; ++i)
        ComparePop(fast, plain);
    CheckFrontier(fast->useBuckets);
    ComparePop(fast, plain);
    CheckFrontier(!fast->useBuckets);
    ComparePop(fast, plain);

    // If conversion fails partway through, the old heap must remain usable.
    CheckFrontier(NavQueryReset(fast, 1024u) && NavQueryReset(plain, 1024u));
    for (uint32_t i = 0u; i < 129u; ++i)
    {
        const uint64_t f = i < 64u ? i : 200u;
        CheckFrontier(NavFrontierPush(fast, f, 0u, i) && NavHeapPush(plain, f, 0u, i));
    }
    CheckFrontier(!fast->useBuckets);
    while (fast->heapCount != 0u)
        ComparePop(fast, plain);
    LaiueNavQueryDestroy(fast);
    LaiueNavQueryDestroy(plain);
}

LAIUE_TEST_ENTRY(NavigationQueryTestEntryPoint)
{
    CheckSearchStamps();
    CheckHeapOrder();
    CheckBucketOrder();
    LAIUE_TEST_SUCCESS();
}
