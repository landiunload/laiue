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

static void CheckEmptyFlow(const LaiueNavGrid *grid, const LaiueNavRect *large)
{
    LaiueNavFlowField *field = NULL;
    Expect(LaiueNavFlowFieldCreate(&field) == LAIUE_NAV_OK, "create flow");
    const LaiueNavRect small = {0, 0, 3u, 1u};
    const LaiueNavCell goals[] = {{0, 0}, {large->width, 0}, {2, 0}};
    for (uint32_t pass = 0u; pass < 3u; ++pass)
    {
        /* One blocked goal, one outside both windows, then a valid one. */
        Expect(LaiueNavFlowFieldBuild(field, grid, &small, goals, 3u) == LAIUE_NAV_OK &&
                   LaiueNavFlowFieldCost(field, 1, 0) == LAIUE_NAV_GRID_STRAIGHT_STEP &&
                   LaiueNavFlowFieldDirection(field, 1, 0) == 0u,
               "flow reaches the last valid goal");
        if (pass == 2u)
            break;
        const uint32_t previous = allocateCalls;
        failAllocateCall = previous + 1u;
        Expect(LaiueNavFlowFieldBuild(field, grid, large, pass ? goals : NULL, pass ? 2u : 0u) ==
                       LAIUE_NAV_OK &&
                   allocateCalls == previous,
               "empty flow needs no workspace growth");
        failAllocateCall = 0u;
        Expect(LaiueNavFlowFieldDirection(field, 1, 0) == LAIUE_NAV_FLOW_NONE &&
                   LaiueNavFlowFieldCost(field, 1, 0) == LAIUE_NAV_FLOW_UNREACHABLE &&
                   LaiueNavFlowFieldCost(field, 2, 0) == LAIUE_NAV_FLOW_UNREACHABLE,
               "empty flow clears previous directions and goals");
    }
    LaiueNavFlowFieldDestroy(field);
}

static void CheckGridAllocation(LaiueNavQuery *query)
{
    const LaiueNavGridDesc desc = {.structSize = sizeof(desc), .defaultCost = 1u};
    LaiueNavGrid *grid = NULL;
    Expect(LaiueNavGridCreate(&desc, &grid) == LAIUE_NAV_OK &&
               LaiueNavGridSetCell(grid, 0, 0, LAIUE_NAV_CELL_BLOCKED) == LAIUE_NAV_OK,
           "create grid with blocked origin");
    const LaiueNavRect large = {0, 0, 4096u, 4096u};
    LaiueNavGridPathRequest request = {
        .structSize = sizeof(request), .start = {1, 0}, .goal = {1, 0}, .bounds = large};
    LaiueNavPathResult result = {.structSize = sizeof(result)};
    LaiueNavCell path[2] = {{-1, -1}, {-1, -1}};
    const uint32_t previous = allocateCalls;
    failAllocateCall = previous + 1u;
    LaiueNavGridFindPath(grid, query, &request, path, 1u, &result);
    Expect(result.status == LAIUE_NAV_OK && result.pathStatus == LAIUE_NAV_PATH_FOUND &&
               result.count == 1u && result.expansions == 1u && result.cost == 0u &&
               path[0].x == 1 && path[0].y == 0,
           "start at goal returns one cell");
    LaiueNavQueryGetPath(query, NULL, 0u, &result);
    Expect(result.status == LAIUE_NAV_INVALID_ARGUMENT, "grid search replaces graph result");
    LaiueNavGridFindPath(grid, query, &request, NULL, 0u, &result);
    Expect(result.status == LAIUE_NAV_OK && result.pathStatus == LAIUE_NAV_PATH_BUFFER_TOO_SMALL &&
               result.count == 1u && result.expansions == 1u && result.cost == 0u,
           "trivial grid path reports required capacity");
    request.start.x = 0;
    request.goal.x = 0;
    LaiueNavGridFindPath(grid, query, &request, path, 1u, &result);
    Expect(result.status == LAIUE_NAV_OK && result.pathStatus == LAIUE_NAV_PATH_NO_PATH &&
               result.count == 0u && result.expansions == 0u && result.cost == 0u &&
               allocateCalls == previous,
           "blocked start at goal has no path and trivial searches allocate nothing");
    failAllocateCall = 0u;
    request.start.x = 1;
    request.goal.x = 2;
    request.bounds = (LaiueNavRect){0, 0, 3u, 1u};
    LaiueNavGridFindPath(grid, query, &request, path, 2u, &result);
    Expect(result.status == LAIUE_NAV_OK && result.pathStatus == LAIUE_NAV_PATH_FOUND &&
               result.count == 2u && result.cost == LAIUE_NAV_GRID_STRAIGHT_STEP &&
               path[0].x == 1 && path[0].y == 0 && path[1].x == 2 && path[1].y == 0,
           "ordinary grid search after trivial paths");
    CheckEmptyFlow(grid, &large);
    LaiueNavGridDestroy(grid);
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
    CheckGridAllocation(query);
    LaiueNavFindPath(graph, query, &request, &path, 1u, &result);
    Expect(result.status == LAIUE_NAV_OK && result.cost == 160u && path == edge, "retry path");
    LaiueNavQueryDestroy(query);
    LaiueNavGraphDestroy(graph);
    Expect(liveAllocations == 0u, "all graph, grid and flow allocations released");
}

static void CheckSightAllocation(void)
{
    static LaiueNavSightNode nodes[513];
    const LaiueNavGridDesc desc = {sizeof(desc), 1u};
    LaiueNavGrid *grid = NULL;
    const LaiueNavCell start = {0, 0};
    const LaiueNavRect small = {0, 0, 512, 1}, large = {0, 0, 513, 1};
    Expect(LaiueNavGridCreate(&desc, &grid) == LAIUE_NAV_OK, "create sight grid");
    failAllocateCall = allocateCalls + 1u;
    Expect(LaiueNavGridBuildSightTree(grid, &small, start, nodes, 512u) == LAIUE_NAV_OK &&
               nodes[511].cost == 511u * LAIUE_NAV_SIGHT_SCALE && allocateCalls < failAllocateCall,
           "small sight tree needs no allocation");
    nodes[512] = (LaiueNavSightNode){1u, 42u};
    Expect(LaiueNavGridBuildSightTree(grid, &large, start, nodes, 513u) == LAIUE_NAV_OUT_OF_MEMORY,
           "sight workspace unavailable");
    for (uint32_t i = 0u; i < 512u; ++i)
        Expect(nodes[i].cost == i * LAIUE_NAV_SIGHT_SCALE && nodes[i].parent == 0u,
               "failed sight build damaged the previous tree");
    Expect(nodes[512].cost == 1u && nodes[512].parent == 42u, "failed sight build wrote the tail");
    failAllocateCall = 0u;
    Expect(LaiueNavGridBuildSightTree(grid, &large, start, nodes, 513u) == LAIUE_NAV_OK &&
               nodes[512].cost == 512u * LAIUE_NAV_SIGHT_SCALE,
           "retry after allocation failure");
    Expect(LaiueNavGridSetCell(grid, 1, 0, 0u) == LAIUE_NAV_OK &&
               LaiueNavGridBuildSightTree(grid, &large, start, nodes, 513u) == LAIUE_NAV_OK &&
               nodes[512].parent == UINT32_MAX,
           "wall separates the next tree");
    LaiueNavGridDestroy(grid);
    Expect(liveAllocations == 0u, "sight workspace leaked");
}

static void CheckCornerAllocation(void)
{
    const LaiueNavRect window = {0, 0, 20u, 20u};
    const LaiueNavGridDesc desc = {sizeof(desc), 1u};
    LaiueNavGrid *grid = NULL;
    const LaiueNavCell from = {0, 0}, to = {19, 19};
    LaiueNavPoint256 points[64] = {{13u, 19u}};
    LaiueNavPathResult result = {.structSize = sizeof(result)};
    Expect(LaiueNavGridCreate(&desc, &grid) == LAIUE_NAV_OK, "create clearance grid");
    for (int32_t y = 1; y < 19; y += 3)
        for (int32_t x = 1; x < 19; x += 3)
            Expect(LaiueNavGridSetCell(grid, x, y, 0u) == LAIUE_NAV_OK, "isolated walls");
    failAllocateCall = allocateCalls + 1u;
    LaiueNavGridClearancePath(grid, &window, from, to, 32u, points, 64u, &result);
    Expect(result.status == LAIUE_NAV_OUT_OF_MEMORY && result.pathStatus == LAIUE_NAV_PATH_ERROR &&
               result.count == 0u && points[0].x == 13u && points[0].y == 19u,
           "failed clearance path published output");
    failAllocateCall = 0u;
    LaiueNavGridClearancePath(grid, &window, from, to, 32u, points, 64u, &result);
    Expect(result.status == LAIUE_NAV_OK && result.pathStatus == LAIUE_NAV_PATH_FOUND &&
               result.count > 2u,
           "retry clearance search");
    LaiueNavGridDestroy(grid);
    Expect(liveAllocations == 0u, "clearance workspace leaked");
}

LAIUE_TEST_ENTRY(NavigationFailureTestEntryPoint)
{
    CheckGraphAllocation();
    CheckSightAllocation();
    CheckCornerAllocation();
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
