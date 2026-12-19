/* Через эти обёртки выделяют память только скопированные объекты навигации;
 * сам тест и платформа пользуются обычным аллокатором. Каждое выделение
 * заливки по очереди отказывает, и каждый отказ оставляет сетку прежней. */
#include "navigation/navigation.h"
#include "platform/system.h"
#include "test_runtime.h"

#include <stdbool.h>
#include <stdint.h>

#define AREA_X (-8)
#define AREA_Y (-8)
#define AREA_WIDTH 272
#define AREA_HEIGHT 208

static uint32_t allocateCalls, failAllocateCall, liveAllocations;
static uint8_t before[AREA_HEIGHT][AREA_WIDTH];

static void Expect(bool condition, const char *message)
{
    if (condition)
        return;
    LaiueTestRuntimeWrite("Navigation failure check failed: ");
    LaiueTestRuntimeWrite(message);
    LaiueTestRuntimeWrite("\n");
    LaiueTestRuntimeExit(1);
}

void *NavigationTestAllocate(size_t size, bool zero)
{
    if (++allocateCalls == failAllocateCall)
        return NULL;
    void *memory = PlatformAllocate(size, zero);
    if (memory != NULL)
        ++liveAllocations;
    return memory;
}

void *NavigationTestReallocate(void *memory, size_t size, bool zeroNew)
{
    if (++allocateCalls == failAllocateCall)
        return NULL;
    void *grown = PlatformReallocate(memory, size, zeroNew);
    if (memory == NULL && grown != NULL)
        ++liveAllocations;
    return grown;
}

void NavigationTestFree(void *memory)
{
    if (memory != NULL)
        --liveAllocations;
    PlatformFree(memory);
}

/* 32 чанка заполняют таблицу до порога роста. В чанке (0, 0) хранятся
 * клетки, чанк (1, 1) однородный, ещё тридцать лежат далеко. */
static LaiueNavGrid *CreateGrid(void)
{
    const LaiueNavGridDesc desc = {.structSize = sizeof(desc), .defaultCost = 1u};
    LaiueNavGrid *grid = NULL;
    Expect(LaiueNavGridCreate(&desc, &grid) == LAIUE_NAV_OK, "grid create");
    Expect(LaiueNavGridSetCell(grid, 5, 5, 7u) == LAIUE_NAV_OK, "materialized chunk");
    const LaiueNavRect uniform = {64, 64, 64u, 64u};
    Expect(LaiueNavGridFillRect(grid, &uniform, 4u) == LAIUE_NAV_OK, "uniform chunk");
    for (int64_t index = 0; index < 30; ++index)
        Expect(LaiueNavGridSetCell(grid, 64 * (100 + index), 0, 2u) == LAIUE_NAV_OK,
               "distant chunk");
    return grid;
}

static bool Inside(const LaiueNavRect *rect, int64_t x, int64_t y)
{
    return x >= rect->x && x < rect->x + (int64_t)rect->width && y >= rect->y &&
           y < rect->y + (int64_t)rect->height;
}

static void CheckGraphAllocation(void)
{
    LaiueNavGraph *graph = NULL;
    LaiueNavQuery *query = NULL;
    const LaiueNavPosition point = {0, 0, 0};
    LaiueNavNode start = 0u, goal = 0u;
    LaiueNavEdge edge = 0u;
    Expect(LaiueNavGraphCreate(NULL, &graph) == LAIUE_NAV_OK &&
               LaiueNavQueryCreate(&query) == LAIUE_NAV_OK,
           "search objects");
    Expect(LaiueNavGraphAddNode(graph, &point, 0u, &start) == LAIUE_NAV_OK, "start");
    for (uint32_t i = 1u; i <= 160u; ++i)
    {
        const LaiueNavEdgeDesc desc = {sizeof(desc), i, 1u, 0u};
        Expect(LaiueNavGraphAddNode(graph, &point, i, &goal) == LAIUE_NAV_OK &&
                   LaiueNavGraphAddEdge(graph, start, goal, &desc, &edge) == LAIUE_NAV_OK,
               "fan-out");
    }
    Expect(LaiueNavGraphPrepare(graph) == LAIUE_NAV_OK, "prepare fan-out");
    const LaiueNavPathRequest request = {
        .structSize = sizeof(request), .start = start, .goal = goal, .modes = 1u};
    LaiueNavPathResult result = {.structSize = sizeof(result)};
    LaiueNavEdge path;
    LaiueNavPathRequest trivial = request;
    trivial.goal = start;
    const uint32_t previous = allocateCalls;
    failAllocateCall = previous + 1u;
    Expect(LaiueNavQueryBegin(query, graph, &trivial) == LAIUE_NAV_OK, "start at goal");
    LaiueNavQueryGetPath(query, NULL, 0u, &result);
    Expect(result.status == LAIUE_NAV_INVALID_ARGUMENT, "begin alone does not publish a path");
    LaiueNavQueryContinue(query, 1u, &result);
    Expect(result.pathStatus == LAIUE_NAV_PATH_FOUND && result.expansions == 1u &&
               result.cost == 0u && result.count == 0u,
           "trivial path takes one expansion");
    LaiueNavQueryGetPath(query, NULL, 0u, &result);
    Expect(result.status == LAIUE_NAV_OK && allocateCalls == previous,
           "trivial path needs no node array or queue");
    failAllocateCall = 0u;
    Expect(LaiueNavQueryBegin(query, graph, &request) == LAIUE_NAV_OK, "allocate base queue");
    failAllocateCall = allocateCalls + 1u;
    LaiueNavQueryContinue(query, 0u, &result);
    Expect(allocateCalls == failAllocateCall && result.pathStatus == LAIUE_NAV_PATH_FOUND,
           "optional queue allocation failure falls back to the heap");
    failAllocateCall = 0u;
    LaiueNavQueryGetPath(query, &path, 1u, &result);
    Expect(result.status == LAIUE_NAV_OK && result.cost == 160u && path == edge, "fallback path");
    LaiueNavFindPath(graph, query, &request, &path, 1u, &result);
    Expect(result.status == LAIUE_NAV_OK && result.cost == 160u && path == edge, "retry path");
    LaiueNavQueryDestroy(query);
    LaiueNavGraphDestroy(graph);
    Expect(liveAllocations == 0u, "all graph allocations released");
}

LAIUE_TEST_ENTRY(NavigationFailureTestEntryPoint)
{
    CheckGraphAllocation();
    /* Частичные чанки со всех сторон, целые (1, 1) и (2, 1) внутри. */
    const LaiueNavRect fill = {10, 10, 192u, 128u};
    const uint8_t cost = 9u;
    uint32_t failures = 0u;
    bool filled = false;
    for (uint32_t failAt = 1u; failAt < 64u && !filled; ++failAt)
    {
        LaiueNavGrid *grid = CreateGrid();
        for (int64_t y = 0; y < AREA_HEIGHT; ++y)
            for (int64_t x = 0; x < AREA_WIDTH; ++x)
                before[y][x] = LaiueNavGridGetCell(grid, AREA_X + x, AREA_Y + y);
        const uint64_t revision = LaiueNavGridRevision(grid);

        allocateCalls = 0u;
        failAllocateCall = failAt;
        const LaiueNavStatus status = LaiueNavGridFillRect(grid, &fill, cost);
        failAllocateCall = 0u;

        filled = status == LAIUE_NAV_OK;
        Expect(filled || status == LAIUE_NAV_OUT_OF_MEMORY, "fill status");
        if (!filled)
            ++failures;
        Expect(filled == (LaiueNavGridRevision(grid) != revision),
               "the revision changes exactly when the fill succeeds");
        for (int64_t y = 0; y < AREA_HEIGHT; ++y)
            for (int64_t x = 0; x < AREA_WIDTH; ++x)
            {
                const uint8_t expected =
                    filled && Inside(&fill, AREA_X + x, AREA_Y + y) ? cost : before[y][x];
                Expect(LaiueNavGridGetCell(grid, AREA_X + x, AREA_Y + y) == expected,
                       filled ? "a successful fill writes the rectangle only"
                              : "a failed fill leaves every cell unchanged");
            }
        LaiueNavGridDestroy(grid);
        Expect(liveAllocations == 0u, "the grid frees everything it allocated");
    }
    Expect(filled, "the fill succeeds once allocations stop failing");
    Expect(failures != 0u, "the fill allocates, so failures were injected");

    LaiueTestRuntimeWrite("navigation failure: passed\n");
    LAIUE_TEST_SUCCESS();
}
