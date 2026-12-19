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
        {8u, 3u, 5u}, {8u, 5u, 4u}, {7u, 2u, 3u}, {9u, 9u, 0u},
        {8u, 5u, 1u}, {8u, 5u, 4u}, {7u, 3u, 6u},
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

LAIUE_TEST_ENTRY(NavigationQueryTestEntryPoint)
{
    CheckSearchStamps();
    CheckHeapOrder();
    LAIUE_TEST_SUCCESS();
}
