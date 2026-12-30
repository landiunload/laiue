// Ручной benchmark навигации: в ALL не входит, в CTest не регистрируется.
//
// Город — решётка 1000 × 1000 перекрёстков (миллион узлов, четыре миллиона
// направленных рёбер) со случайными стоимостями. Меряются: подготовка графа,
// одиночный A* между случайными перекрёстками, тот же пакет на всех ядрах,
// A* по сетке свободного движения и построение поля потока. Из повторов
// берётся минимум. Контрольная сумма путей не должна меняться между
// сборками: это проверка детерминизма. LAIUE_NAV_GRID_BENCH=1 запускает
// только короткую серию по сетке после прогрева, без выбора минимума.

#include "navigation/navigation.h"
#include "platform/system.h"
#include "task/task_pool.h"
#include "test_runtime.h"

#include <stddef.h>
#include <string.h>

#define SIDE 1000u
#define SPACING 100
#define QUERIES 256u
#define SAMPLES 3u

static uint32_t randomState = 0x9e3779b9u;
static LaiueNavNode nodes[SIDE * SIDE];
static LaiueNavBatchItem items[QUERIES];
static LaiueNavEdge pathStorage[QUERIES][8192];

static uint32_t NextRandom(void)
{
    randomState ^= randomState << 13u;
    randomState ^= randomState >> 17u;
    randomState ^= randomState << 5u;
    return randomState;
}

static void WriteUnsigned(uint64_t value)
{
    char digits[21];
    uint32_t length = 0u;
    do
    {
        digits[length++] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value != 0u);
    char text[22];
    for (uint32_t index = 0u; index < length; ++index)
        text[index] = digits[length - 1u - index];
    text[length] = '\0';
    LaiueTestRuntimeWrite(text);
}

static void Report(const char *label, double seconds, uint64_t operations, const char *unit)
{
    LaiueTestRuntimeWrite(label);
    LaiueTestRuntimeWrite(": ");
    WriteUnsigned((uint64_t)(seconds * 1000000.0));
    LaiueTestRuntimeWrite(" us");
    if (operations != 0u && seconds > 0.0)
    {
        LaiueTestRuntimeWrite(", ");
        WriteUnsigned((uint64_t)((double)operations / seconds));
        LaiueTestRuntimeWrite(" ");
        LaiueTestRuntimeWrite(unit);
        LaiueTestRuntimeWrite("/s");
    }
    LaiueTestRuntimeWrite("\n");
}

static void Fail(const char *message)
{
    LaiueTestRuntimeWrite(message);
    LaiueTestRuntimeWrite("\n");
    LaiueTestRuntimeExit(1);
}

/* Односторонняя развязка с fan выходами. Последние lanes выходов
 * продолжаются независимыми дорогами. Цель лежит в конце последней
 * дороги или изолирована. Все цены и ожидаемый путь известны заранее. */
typedef struct RoadCase
{
    const char *label;
    uint32_t fan;
    uint32_t lanes;
    uint32_t depth;
    uint32_t spacing;
    uint32_t step;
    bool isolated;
} RoadCase;

static void MeasureRoad(const RoadCase *road)
{
    const uint32_t reachable = 1u + road->fan + (road->depth - 1u) * road->lanes;
    const LaiueNavGraphDesc desc = {sizeof(desc), reachable + 1u, reachable};
    LaiueNavGraph *graph = NULL;
    LaiueNavQuery *query = NULL;
    if (LaiueNavGraphCreate(&desc, &graph) != LAIUE_NAV_OK ||
        LaiueNavQueryCreate(&query) != LAIUE_NAV_OK)
        Fail(road->label);
    const LaiueNavPosition point = {0, 0, 0};
    for (uint32_t i = 0u; i <= reachable; ++i)
        if (LaiueNavGraphAddNode(graph, &point, 0u, &nodes[i]) != LAIUE_NAV_OK)
            Fail(road->label);
    LaiueNavEdge *expected = pathStorage[0];
    for (uint32_t i = 1u; i < reachable; ++i)
    {
        const uint32_t from = i <= road->fan ? 0u : i - road->lanes;
        const uint32_t cost = from == 0u ? 1u + (i - 1u) * road->spacing : road->step;
        const LaiueNavEdgeDesc edge = {sizeof(edge), cost, 1u, 0u};
        LaiueNavEdge handle;
        if (LaiueNavGraphAddEdge(graph, nodes[from], nodes[i], &edge, &handle) != LAIUE_NAV_OK)
            Fail(road->label);
        if (i >= road->fan && (i - road->fan) % road->lanes == 0u)
            expected[(i - road->fan) / road->lanes] = handle;
    }
    if (LaiueNavGraphPrepare(graph) != LAIUE_NAV_OK)
        Fail(road->label);
    const LaiueNavPathRequest request = {.structSize = sizeof(request),
                                         .start = nodes[0],
                                         .goal = nodes[road->isolated ? reachable : reachable - 1u],
                                         .modes = 1u};
    const uint64_t cost =
        1u + (uint64_t)(road->fan - 1u) * road->spacing + (uint64_t)(road->depth - 1u) * road->step;
    LaiueNavPathResult result = {.structSize = sizeof(result)};
    LaiueNavEdge *path = pathStorage[1];
    const uint32_t repeats = 64u;
    double best = 1e30;
    for (uint32_t sample = 0u; sample < SAMPLES; ++sample)
    {
        const double begin = PlatformMonotonicSeconds();
        for (uint32_t n = 0u; n < repeats; ++n)
            LaiueNavFindPath(graph, query, &request, path, road->depth, &result);
        const double elapsed = PlatformMonotonicSeconds() - begin;
        best = elapsed < best ? elapsed : best;
        if (result.status != LAIUE_NAV_OK || result.expansions != reachable ||
            (road->isolated ? result.pathStatus != LAIUE_NAV_PATH_NO_PATH
                            : result.pathStatus != LAIUE_NAV_PATH_FOUND || result.cost != cost ||
                                  result.count != road->depth ||
                                  memcmp(path, expected, road->depth * sizeof(*path)) != 0))
            Fail(road->label);
    }
    Report(road->label, best, repeats, "queries");
    LaiueNavQueryDestroy(query);
    LaiueNavGraphDestroy(graph);
}

static void MeasureRoads(void)
{
    static const RoadCase cases[] = {
        {"road narrow", 1u, 1u, 4096u, 0u, 511u, false},
        {"road narrow after junction", 256u, 2u, 2048u, 1u, 511u, false},
        {"road wide", 256u, 256u, 16u, 1u, 256u, false},
        {"road equal costs", 256u, 256u, 16u, 0u, 1u, false},
        {"road wide cost spread", 256u, 256u, 16u, 1000000u, 1000000u, false},
        {"road unreachable", 256u, 256u, 16u, 1u, 256u, true},
    };
    for (uint32_t i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i)
        MeasureRoad(&cases[i]);
}

static LaiueNavGraph *BuildGraph(void)
{
    LaiueNavGraphDesc desc = {sizeof(desc), SIDE * SIDE, SIDE * SIDE * 4u};
    LaiueNavGraph *graph = NULL;
    if (LaiueNavGraphCreate(&desc, &graph) != LAIUE_NAV_OK)
        Fail("graph create");
    for (uint32_t y = 0u; y < SIDE; ++y)
        for (uint32_t x = 0u; x < SIDE; ++x)
        {
            const LaiueNavPosition position = {(int64_t)x * SPACING, (int64_t)y * SPACING, 0};
            if (LaiueNavGraphAddNode(graph, &position, 0u, &nodes[y * SIDE + x]) != LAIUE_NAV_OK)
                Fail("add node");
        }
    for (uint32_t y = 0u; y < SIDE; ++y)
        for (uint32_t x = 0u; x < SIDE; ++x)
        {
            const uint32_t here = y * SIDE + x;
            LaiueNavEdgeDesc edge = {sizeof(edge), 0u, 1u, 0u};
            LaiueNavEdge handle;
            if (x + 1u < SIDE)
            {
                edge.cost = SPACING + NextRandom() % 200u;
                (void)LaiueNavGraphAddEdge(graph, nodes[here], nodes[here + 1u], &edge, &handle);
                edge.cost = SPACING + NextRandom() % 200u;
                (void)LaiueNavGraphAddEdge(graph, nodes[here + 1u], nodes[here], &edge, &handle);
            }
            if (y + 1u < SIDE)
            {
                edge.cost = SPACING + NextRandom() % 200u;
                (void)LaiueNavGraphAddEdge(graph, nodes[here], nodes[here + SIDE], &edge, &handle);
                edge.cost = SPACING + NextRandom() % 200u;
                (void)LaiueNavGraphAddEdge(graph, nodes[here + SIDE], nodes[here], &edge, &handle);
            }
        }
    return graph;
}

static void FillItems(uint32_t maximumDistance)
{
    for (uint32_t index = 0u; index < QUERIES; ++index)
    {
        const uint32_t startX = NextRandom() % SIDE;
        const uint32_t startY = NextRandom() % SIDE;
        uint32_t goalX = startX + NextRandom() % maximumDistance;
        uint32_t goalY = startY + NextRandom() % maximumDistance;
        goalX = goalX >= SIDE ? SIDE - 1u : goalX;
        goalY = goalY >= SIDE ? SIDE - 1u : goalY;
        LaiueNavBatchItem *item = &items[index];
        memset(item, 0, sizeof(*item));
        item->request.structSize = sizeof(item->request);
        item->request.start = nodes[startY * SIDE + startX];
        item->request.goal = nodes[goalY * SIDE + goalX];
        item->request.modes = 1u;
        item->request.heuristicNumerator = 1u;
        item->request.heuristicDenominator = 1u;
        item->edges = pathStorage[index];
        item->capacity = 8192u;
    }
}

static uint64_t Checksum(void)
{
    uint64_t sum = 0u;
    for (uint32_t index = 0u; index < QUERIES; ++index)
    {
        if (items[index].result.pathStatus != LAIUE_NAV_PATH_FOUND)
            Fail("batch path not found");
        const LaiueNavBatchItem *item = &items[index];
        if (item->result.count > item->capacity || item->result.status != LAIUE_NAV_OK)
            Fail("invalid batch result");
        sum = sum * 31u + item->result.cost;
        sum = sum * 31u + item->result.expansions;
        sum = sum * 31u + item->result.count;
        for (uint32_t edge = 0u; edge < item->result.count; ++edge)
            sum = sum * 31u + item->edges[edge];
    }
    return sum;
}

/* На открытой карте остаются концы отрезка. В коридоре шириной в одну
 * клетку остаётся каждый поворот, включая случай без единого сокращения. */
static void MeasureSmooth(const char *label, uint32_t turn, uint32_t rise, uint32_t batches)
{
    enum
    {
        length = 257,
        batch = 16
    };
    static LaiueNavCell source[length], paths[batch][length];
    const LaiueNavGridDesc desc = {sizeof(desc), (uint8_t)(turn ? 0u : 1u)};
    LaiueNavGrid *grid = NULL;
    if (LaiueNavGridCreate(&desc, &grid) != LAIUE_NAV_OK)
        Fail(label);
    for (uint32_t i = 1u; i < length; ++i)
    {
        const bool vertical = turn && ((i - 1u) / turn) % 2u;
        source[i].x = source[i - 1u].x + !vertical;
        source[i].y = source[i - 1u].y + (vertical || (rise && i % rise == 0u));
    }
    if (turn)
        for (uint32_t i = 0u; i < length; ++i)
            if (LaiueNavGridSetCell(grid, source[i].x, source[i].y, 1u) != LAIUE_NAV_OK)
                Fail(label);

    const uint32_t stride = turn ? turn : length - 1u;
    double seconds = 0.0;
    for (uint32_t n = 0u; n <= batches; ++n)
    {
        uint32_t counts[batch];
        for (uint32_t i = 0u; i < batch; ++i)
            memcpy(paths[i], source, sizeof(source));
        const double start = PlatformMonotonicSeconds();
        for (uint32_t i = 0u; i < batch; ++i)
            counts[i] = LaiueNavGridSmoothPath(grid, paths[i], length);
        const double elapsed = PlatformMonotonicSeconds() - start;
        if (n != 0u)
            seconds += elapsed;
        for (uint32_t i = 0u; i < batch; ++i)
        {
            if (counts[i] != 1u + (length - 1u) / stride)
                Fail(label);
            for (uint32_t j = 0u; j < counts[i]; ++j)
                if (paths[i][j].x != source[j * stride].x || paths[i][j].y != source[j * stride].y)
                    Fail(label);
        }
    }
    Report(label, seconds, batches * batch, "paths");
    LaiueNavGridDestroy(grid);
}

static void MeasureGrid(void)
{
    MeasureSmooth("smooth straight", 0u, 0u, 16u);
    MeasureSmooth("smooth diagonal", 0u, 1u, 8u);
    MeasureSmooth("smooth stairs", 0u, 3u, 8u);
    MeasureSmooth("smooth turns", 16u, 0u, 64u);
    MeasureSmooth("smooth tight", 1u, 0u, 128u);

    const LaiueNavGridDesc desc = {sizeof(desc), 1u};
    const LaiueNavRect wall = {64, 0, 1u, 74u};
    const LaiueNavCell goal = {127, 127};
    LaiueNavGrid *grid = NULL;
    LaiueNavQuery *query = NULL;
    if (LaiueNavGridCreate(&desc, &grid) != LAIUE_NAV_OK ||
        LaiueNavGridFillRect(grid, &wall, 0u) != LAIUE_NAV_OK ||
        LaiueNavQueryCreate(&query) != LAIUE_NAV_OK)
        Fail("grid setup");

    /* Обход через (63,74) и (65,74), без срезания углов. */
    const uint32_t cost = 116u * LAIUE_NAV_GRID_DIAGONAL_STEP + 22u * LAIUE_NAV_GRID_STRAIGHT_STEP;
    static LaiueNavCell path[256];
    for (uint32_t route = 0u; route < 2u; ++route)
    {
        const char *label = route ? "grid detour" : "grid same";
        const uint32_t repeats = route ? 160u : 500000u;
        LaiueNavGridPathRequest request = {.structSize = sizeof(request),
                                           .bounds = {0, 0, 512u, 512u}};
        if (route)
            request.goal = goal;
        LaiueNavPathResult result = {.structSize = sizeof(result)};
        LaiueNavGridFindPath(grid, query, &request, path, 256u, &result);
        const double start = PlatformMonotonicSeconds();
        for (uint32_t i = 0u; i < repeats; ++i)
            LaiueNavGridFindPath(grid, query, &request, path, 256u, &result);
        const double elapsed = PlatformMonotonicSeconds() - start;
        if (result.status != LAIUE_NAV_OK || result.pathStatus != LAIUE_NAV_PATH_FOUND ||
            result.cost != (route ? cost : 0u) || result.count != (route ? 139u : 1u) ||
            path[0].x != 0 || path[0].y != 0 || path[result.count - 1u].x != request.goal.x ||
            path[result.count - 1u].y != request.goal.y)
            Fail(label);
        Report(label, elapsed, repeats, "paths");
        uint64_t sum = result.expansions;
        for (uint32_t i = 0u; i < result.count; ++i)
            sum = sum * 31u + (uint64_t)path[i].x * 512u + (uint64_t)path[i].y;
        LaiueTestRuntimeWrite("  checksum ");
        WriteUnsigned(sum);
        LaiueTestRuntimeWrite("\n");
    }
    LaiueNavQueryDestroy(query);

    const LaiueNavRect bounds = {0, 0, 128u, 128u};
    LaiueNavFlowField *field = NULL;
    if (LaiueNavFlowFieldCreate(&field) != LAIUE_NAV_OK)
        Fail("flow setup");
    /* Сначала заполняем поле, чтобы проверить сброс при удалении целей. */
    for (uint32_t empty = 0u; empty < 2u; ++empty)
    {
        const char *label = empty ? "flow empty" : "flow detour";
        const uint32_t repeats = empty ? 65536u : 20u;
        if (LaiueNavFlowFieldBuild(field, grid, &bounds, &goal, 1u - empty) != LAIUE_NAV_OK)
            Fail(label);
        const double start = PlatformMonotonicSeconds();
        for (uint32_t i = 0u; i < repeats; ++i)
            if (LaiueNavFlowFieldBuild(field, grid, &bounds, &goal, 1u - empty) != LAIUE_NAV_OK)
                Fail(label);
        const double elapsed = PlatformMonotonicSeconds() - start;
        if (LaiueNavFlowFieldCost(field, 0, 0) != (empty ? LAIUE_NAV_FLOW_UNREACHABLE : cost) ||
            LaiueNavFlowFieldCost(field, goal.x, goal.y) !=
                (empty ? LAIUE_NAV_FLOW_UNREACHABLE : 0u) ||
            (LaiueNavFlowFieldDirection(field, 0, 0) == LAIUE_NAV_FLOW_NONE) != (empty != 0u))
            Fail(label);
        Report(label, elapsed, repeats, "fields");
    }
    LaiueNavFlowFieldDestroy(field);
    LaiueNavGridDestroy(grid);
}

LAIUE_TEST_ENTRY(NavigationBenchmarkEntryPoint)
{
    char option[2] = {0};
    if (PlatformGetEnvironmentUtf8("LAIUE_NAV_GRID_BENCH", option, sizeof(option)) == 1u &&
        option[0] == '1')
    {
        MeasureGrid();
        LAIUE_TEST_SUCCESS();
    }

    double begin = PlatformMonotonicSeconds();
    LaiueNavGraph *graph = BuildGraph();
    Report("build 1M nodes / 4M edges", PlatformMonotonicSeconds() - begin, 0u, "");
    begin = PlatformMonotonicSeconds();
    if (LaiueNavGraphPrepare(graph) != LAIUE_NAV_OK)
        Fail("prepare");
    Report("prepare", PlatformMonotonicSeconds() - begin, 0u, "");

    const uint32_t threads =
        LaiueTaskLogicalProcessorCount() > 64u ? 64u : LaiueTaskLogicalProcessorCount();
    LaiueTaskPool *pool = LaiueTaskPoolCreate(threads);
    LaiueTaskExecutor executor;
    memset(&executor, 0, sizeof(executor));
    executor.structSize = sizeof(executor);
    if (pool == NULL || !LaiueTaskPoolGetExecutor(pool, &executor))
        Fail("pool");
    LaiueNavQuery *queries[64];
    for (uint32_t index = 0u; index < threads; ++index)
        if (LaiueNavQueryCreate(&queries[index]) != LAIUE_NAV_OK)
            Fail("query");

    LaiueNavBatchItem single = {0};
    single.request.structSize = sizeof(single.request);
    single.request.start = nodes[0];
    single.request.goal = nodes[0];
    single.request.modes = 1u;
    begin = PlatformMonotonicSeconds();
    for (uint32_t repeat = 0u; repeat < 10000u; ++repeat)
    {
        single.result.pathStatus = LAIUE_NAV_PATH_ERROR;
        if (LaiueNavFindPathsBatch(graph, &executor, queries, threads, &single, 1u) !=
                LAIUE_NAV_OK ||
            single.result.pathStatus != LAIUE_NAV_PATH_FOUND || single.result.count != 0u)
            Fail("single path");
    }
    Report("single-item batches", PlatformMonotonicSeconds() - begin, 10000u, "paths");

    static const uint32_t distances[] = {20u, 100u, 400u};
    static const char *const labels[][2] = {
        {"A* local (<=20 blocks), 1 thread", "A* local (<=20 blocks), all threads"},
        {"A* district (<=100 blocks), 1 thread", "A* district (<=100 blocks), all threads"},
        {"A* city (<=400 blocks), 1 thread", "A* city (<=400 blocks), all threads"},
    };
    for (uint32_t distance = 0u; distance < 3u; ++distance)
    {
        FillItems(distances[distance]);
        double serial = 1e30;
        double parallel = 1e30;
        uint64_t serialSum = 0u;
        uint64_t parallelSum = 0u;
        for (uint32_t sample = 0u; sample < SAMPLES; ++sample)
        {
            begin = PlatformMonotonicSeconds();
            (void)LaiueNavFindPathsBatch(graph, NULL, queries, 1u, items, QUERIES);
            const double one = PlatformMonotonicSeconds() - begin;
            serial = one < serial ? one : serial;
            serialSum = Checksum();
            begin = PlatformMonotonicSeconds();
            (void)LaiueNavFindPathsBatch(graph, &executor, queries, threads, items, QUERIES);
            const double all = PlatformMonotonicSeconds() - begin;
            parallel = all < parallel ? all : parallel;
            parallelSum = Checksum();
            if (serialSum != parallelSum)
                Fail("batch result depends on thread count");
        }
        Report(labels[distance][0], serial, QUERIES, "paths");
        Report(labels[distance][1], parallel, QUERIES, "paths");
        LaiueTestRuntimeWrite("  checksum ");
        WriteUnsigned(serialSum);
        LaiueTestRuntimeWrite("\n");
    }

    LaiueNavGridDesc gridDesc = {sizeof(gridDesc), 1u};
    LaiueNavGrid *grid = NULL;
    if (LaiueNavGridCreate(&gridDesc, &grid) != LAIUE_NAV_OK)
        Fail("grid");
    for (uint32_t wall = 0u; wall < 2000u; ++wall)
    {
        const LaiueNavRect rect = {(int64_t)(NextRandom() % 1024u) - 512,
                                   (int64_t)(NextRandom() % 1024u) - 512, 1u + NextRandom() % 40u,
                                   1u + NextRandom() % 3u};
        (void)LaiueNavGridFillRect(grid, &rect, 0u);
    }
    static LaiueNavCell cells[1u << 16];
    LaiueNavGridPathRequest request;
    memset(&request, 0, sizeof(request));
    request.structSize = sizeof(request);
    request.start.x = -400;
    request.start.y = -400;
    request.goal.x = 400;
    request.goal.y = 400;
    request.margin = 100u;
    (void)LaiueNavGridSetCell(grid, -400, -400, 1u);
    (void)LaiueNavGridSetCell(grid, 400, 400, 1u);
    double best = 1e30;
    LaiueNavPathResult result;
    memset(&result, 0, sizeof(result));
    result.structSize = sizeof(result);
    for (uint32_t sample = 0u; sample < SAMPLES; ++sample)
    {
        begin = PlatformMonotonicSeconds();
        LaiueNavGridFindPath(grid, queries[0], &request, cells, 1u << 16, &result);
        const double elapsed = PlatformMonotonicSeconds() - begin;
        best = elapsed < best ? elapsed : best;
    }
    if (result.pathStatus != LAIUE_NAV_PATH_FOUND)
        Fail("grid path");
    Report("grid A* 800x800 diagonal with walls", best, result.expansions, "cells");

    LaiueNavFlowField *field = NULL;
    if (LaiueNavFlowFieldCreate(&field) != LAIUE_NAV_OK)
        Fail("flow");
    const LaiueNavRect bounds = {-256, -256, 512u, 512u};
    const LaiueNavCell goal = {0, 0};
    (void)LaiueNavGridSetCell(grid, 0, 0, 1u);
    best = 1e30;
    for (uint32_t sample = 0u; sample < SAMPLES; ++sample)
    {
        begin = PlatformMonotonicSeconds();
        if (LaiueNavFlowFieldBuild(field, grid, &bounds, &goal, 1u) != LAIUE_NAV_OK)
            Fail("flow build");
        const double elapsed = PlatformMonotonicSeconds() - begin;
        best = elapsed < best ? elapsed : best;
    }
    Report("flow field 512x512", best, 512u * 512u, "cells");

    LaiueNavFlowFieldDestroy(field);
    LaiueNavGridDestroy(grid);
    for (uint32_t index = 0u; index < threads; ++index)
        LaiueNavQueryDestroy(queries[index]);
    LaiueTaskPoolDestroy(pool);
    LaiueNavGraphDestroy(graph);
    MeasureRoads();
    LAIUE_TEST_SUCCESS();
}
