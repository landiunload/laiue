/* Same window and origin, different obstacles. Time rebuilding the tree
 * separately from finding a first waypoint for a moving target. */
#include "../sdk/route/route.h"
#include "benchmark_csv.h"
#include "platform/system.h"

static const LaiueNavRect bounds = {0, 0, RouteWidth, RouteHeight};
static LaiueNavSightNode nodes[RouteCells], reference[RouteCells];
static uint32_t goals[RouteCells];

static void Check(bool ok, const char *why)
{
    if (!ok)
    {
        LaiueTestRuntimeWrite(why);
        LaiueTestRuntimeExit(1);
    }
}

static void CheckEdge(const LaiueNavGrid *grid, uint32_t from, uint32_t to, uint64_t cost)
{
    const int ax = (int)(from % RouteWidth), ay = (int)(from / RouteWidth);
    const int bx = (int)(to % RouteWidth), by = (int)(to / RouteWidth);
    const int dx = bx - ax, dy = by - ay;
    const uint64_t squared =
        (uint64_t)(dx * dx + dy * dy) * LAIUE_NAV_SIGHT_SCALE * LAIUE_NAV_SIGHT_SCALE;
    Check(cost && (cost - 1u) * (cost - 1u) < squared && squared <= cost * cost, "Edge cost");

    /* A unit square in the segment's bounding box intersects the segment
     * if its projection on the normal reaches the line. Equality touches a corner. */
    const int limit = (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
    for (int y = ay < by ? ay : by; y <= (ay > by ? ay : by); ++y)
        for (int x = ax < bx ? ax : bx; x <= (ax > bx ? ax : bx); ++x)
        {
            const int cross = 2 * (dx * (y - ay) - dy * (x - ax));
            if (cross >= -limit && cross <= limit)
                Check(LaiueNavGridGetCell(grid, x, y) != 0u, "Edge touches wall");
        }
}

static uint32_t Verify(const LaiueNavGrid *grid, LaiueNavCell origin, uint32_t root)
{
    /* Ordinary grid paths have the same reachability, but different costs. */
    LaiueNavFlowField *field = NULL;
    Check(LaiueNavFlowFieldCreate(&field) == LAIUE_NAV_OK &&
              LaiueNavFlowFieldBuild(field, grid, &bounds, &origin, 1u) == LAIUE_NAV_OK,
          "Reachability");
    Check(reference[root].parent == root && reference[root].cost == 0u, "Root");
    uint32_t count = 0u;
    for (uint32_t i = 0u; i < RouteCells; ++i)
    {
        const LaiueNavSightNode node = reference[i];
        const uint32_t cost = LaiueNavFlowFieldCost(field, i % RouteWidth, i / RouteWidth);
        if (cost == LAIUE_NAV_FLOW_UNREACHABLE)
            Check(node.parent == UINT32_MAX && node.cost == UINT32_MAX, "Unreachable");
        else if (i != root)
        {
            Check(node.parent < RouteCells && reference[node.parent].cost < node.cost, "Parent");
            CheckEdge(grid, node.parent, i, node.cost - reference[node.parent].cost);
            goals[count++] = i;
        }
    }
    LaiueNavFlowFieldDestroy(field);
    Check(count > 0u, "No targets");
    /* With no walls the direct segment gives the exact optimum. */
    if (count == RouteCells - 1u)
        for (uint32_t i = 0u; i < count; ++i)
            CheckEdge(grid, root, goals[i], reference[goals[i]].cost);
    return count;
}

static void Measure(const char *scenario, const LaiueNavGrid *grid, LaiueNavCell origin)
{
    const uint32_t root = (uint32_t)origin.y * RouteWidth + (uint32_t)origin.x;
    Check(LaiueNavGridBuildSightTree(grid, &bounds, origin, reference, RouteCells) == LAIUE_NAV_OK,
          "Initial build");
    const uint32_t count = Verify(grid, origin, root);
    const uint32_t builds = 8u;
    uint64_t elapsed = 0u;
    for (uint32_t pass = 0u; pass < builds; ++pass)
    {
        memset(nodes, 0xA5, sizeof(nodes));
        const uint64_t start = PlatformMonotonicNanoseconds();
        const LaiueNavStatus status =
            LaiueNavGridBuildSightTree(grid, &bounds, origin, nodes, RouteCells);
        elapsed += PlatformMonotonicNanoseconds() - start;
        Check(status == LAIUE_NAV_OK && !memcmp(nodes, reference, sizeof(nodes)), "Tree changed");
    }

    uint64_t checksum = 0u;
    for (uint32_t i = 0u; i < RouteCells; ++i)
        checksum = (checksum * 31u + nodes[i].parent) * 31u + nodes[i].cost;
    /* Shuffle once outside the timer. Every pass uses each reachable destination. */
    uint32_t seed = 42u;
    for (uint32_t i = 1u; i < count; ++i)
    {
        seed = seed * 1664525u + 1013904223u;
        const uint32_t j = seed % (i + 1u);
        const uint32_t tmp = goals[i];
        goals[i] = goals[j];
        goals[j] = tmp;
    }
    const uint32_t repeats = 1024u;
    const uint64_t start = PlatformMonotonicNanoseconds();
    for (uint32_t pass = 0u; pass < repeats; ++pass)
        for (uint32_t i = 0u; i < count; ++i)
        {
            uint32_t next = goals[i];
            while (nodes[next].parent != root)
                next = nodes[next].parent;
            checksum = checksum * 31u + next;
        }
    const uint64_t queryTime = PlatformMonotonicNanoseconds() - start;
    LaiueTestRuntimeWrite(scenario);
    BenchmarkColumn(RouteCells);
    BenchmarkColumn(count);
    BenchmarkColumn(sizeof(nodes));
    BenchmarkColumn(builds);
    BenchmarkColumn(elapsed);
    BenchmarkColumn((uint64_t)repeats * count);
    BenchmarkColumn(queryTime);
    BenchmarkColumn(checksum);
    LaiueTestRuntimeWrite("\n");
}

LAIUE_TEST_ENTRY(NavigationSightEntry)
{
    static Route route;
    Check(RouteOpen(&route, LaiueNavigationGetStaticServiceV1()), "Route setup");
    LaiueTestRuntimeWrite(
        "scenario,cells,goals,tree_bytes,builds,build_ns,queries,first_step_ns,checksum\n");
    Measure("route", route.grid, route.start);
    Check(LaiueNavGridFillRect(route.grid, &bounds, 1u) == LAIUE_NAV_OK, "Clear grid");
    Measure("open", route.grid, route.start);
    /* Alternate narrow passages at opposite ends. Isolate the top row. */
    for (int y = 1; y < RouteHeight; y += 2)
    {
        const uint32_t width = y == 1 ? RouteWidth : RouteWidth - 1u;
        const LaiueNavRect wall = {(y & 2) ? 1 : 0, y, width, 1u};
        Check(LaiueNavGridFillRect(route.grid, &wall, 0u) == LAIUE_NAV_OK, "Wall");
    }
    Measure("corridors", route.grid, route.start);
    RouteClose(&route);
    LAIUE_TEST_SUCCESS();
}
