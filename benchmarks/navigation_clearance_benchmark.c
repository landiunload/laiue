/* One start-to-goal query per timed call. Geometry checks stay outside the timer. */
#include "../sdk/route/route.h"
#include "benchmark_csv.h"
#include "platform/system.h"

static const LaiueNavRect bounds = {0, 0, RouteWidth, RouteHeight};
static LaiueNavPoint256 points[RouteCells], reference[RouteCells];

static void Check(bool ok, const char *why)
{
    if (!ok)
    {
        LaiueTestRuntimeWrite(why);
        LaiueTestRuntimeExit(1);
    }
}

static bool AtCentre(LaiueNavPoint256 p, LaiueNavCell cell)
{
    return p.x == cell.x * 256 + 128 && p.y == cell.y * 256 + 128;
}

static uint64_t EdgeCost(const LaiueNavGrid *grid, LaiueNavPoint256 a, LaiueNavPoint256 b,
                         uint32_t clearance)
{
    const int64_t dx = (int64_t)b.x - a.x, dy = (int64_t)b.y - a.y;
    const int64_t span = (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
    Check(span > 0, "Duplicate waypoint");
    /* A segment enters an expanded wall only if its projections overlap the
     * open square on both grid axes and the segment normal. Contact is safe. */
    const int64_t half = 128 + clearance;
    const int64_t left = (a.x < b.x ? a.x : b.x) - half;
    const int64_t right = (a.x > b.x ? a.x : b.x) + half;
    const int64_t top = (a.y < b.y ? a.y : b.y) - half;
    const int64_t bottom = (a.y > b.y ? a.y : b.y) + half;
    for (int y = 0; y < RouteHeight; ++y)
        for (int x = 0; x < RouteWidth; ++x)
        {
            const int64_t cx = x * 256 + 128, cy = y * 256 + 128;
            if (cx <= left || cx >= right || cy <= top || cy >= bottom)
                continue;
            const int64_t cross = (cx - a.x) * dy - (cy - a.y) * dx;
            if (cross > -half * span && cross < half * span &&
                LaiueNavGridGetCell(grid, x, y) == 0u)
                return 0u;
        }

    /* Binary search the smallest Q16 length whose square covers this Q8 edge. */
    const uint64_t square = (uint64_t)(dx * dx + dy * dy) << 16;
    uint64_t lo = 1u, hi = (uint64_t)span << 8;
    while (lo < hi)
    {
        const uint64_t mid = (lo + hi) / 2u;
        if (mid * mid < square)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo;
}

/* Hold the body width fixed. Independently solve the same map with
 * turns restricted to tile centres, then compare every reachable goal. */
static void CheckCentreBaseline(const Route *route)
{
    static uint64_t cost[RouteCells];
    static LaiueNavPoint256 centres[RouteCells];
    bool done[RouteCells];
    for (uint32_t i = 0u; i < RouteCells; ++i)
    {
        const uint32_t x = i % RouteWidth, y = i / RouteWidth;
        centres[i] = (LaiueNavPoint256){256u * x + 128u, 256u * y + 128u};
        done[i] = RouteBlocked((int)x, (int)y);
        cost[i] = UINT64_MAX;
    }
    cost[RouteIndex(route->start)] = 0u;
    uint32_t shorter = 0u, equal = 0u;
    for (;;)
    {
        uint32_t first = RouteCells;
        uint64_t best = UINT64_MAX;
        for (uint32_t i = 0u; i < RouteCells; ++i)
            if (!done[i] && cost[i] < best)
            {
                first = i;
                best = cost[i];
            }
        if (first == RouteCells)
            break;
        done[first] = true;
        if (best)
        {
            LaiueNavPathResult result = {.structSize = sizeof(result)};
            const LaiueNavCell goal = {first % RouteWidth, first / RouteWidth};
            LaiueNavGridClearancePath(route->grid, &bounds, route->start, goal, 64u, points,
                                      RouteCells, &result);
            Check(result.status == LAIUE_NAV_OK && result.pathStatus == LAIUE_NAV_PATH_FOUND &&
                      result.cost <= best,
                  "Fixed-width centre path was shorter");
            shorter += result.cost < best;
            equal += result.cost == best;
        }
        for (uint32_t i = 0u; i < RouteCells; ++i)
            if (!done[i])
            {
                const uint64_t edge = EdgeCost(route->grid, centres[first], centres[i], 64u);
                if (edge && best + edge < cost[i])
                    cost[i] = best + edge;
            }
    }
    Check(cost[RouteIndex(route->goal)] == 2608477u && shorter == 207u && equal == 48u,
          "Route centre reference changed");
}

static LaiueNavPathResult Measure(const char *scenario, const Route *route, uint32_t clearance,
                                  bool reachable)
{
    LaiueNavPathResult expected = {.structSize = sizeof(expected)};
    LaiueNavGridClearancePath(route->grid, &bounds, route->start, route->goal, clearance, reference,
                              RouteCells, &expected);
    Check(expected.status == LAIUE_NAV_OK, "Search failed");
    if (reachable)
    {
        Check(expected.pathStatus == LAIUE_NAV_PATH_FOUND && expected.count >= 2u &&
                  expected.count <= RouteCells,
              "Path not found");
        Check(AtCentre(reference[0], route->start) &&
                  AtCentre(reference[expected.count - 1u], route->goal),
              "Wrong endpoints");
    }
    else
    {
        Check(expected.pathStatus == LAIUE_NAV_PATH_NO_PATH && !expected.count &&
                  expected.expansions > 1u,
              "Expected an exhaustive search behind a sealed gate");
        memset(reference, 0xa5, sizeof(reference));
    }
    uint64_t cost = 0u, checksum = 0u;
    for (uint32_t i = 0u; i < expected.count; ++i)
    {
        const LaiueNavPoint256 p = reference[i];
        Check(p.x >= clearance && p.x <= RouteWidth * LAIUE_NAV_CLEARANCE_SCALE - clearance &&
                  p.y >= clearance && p.y <= RouteHeight * LAIUE_NAV_CLEARANCE_SCALE - clearance,
              "Outside window");
        if (i)
        {
            const uint64_t edge = EdgeCost(route->grid, reference[i - 1u], p, clearance);
            Check(edge != 0u, "Segment enters wall");
            cost += edge;
        }
        checksum = (checksum * 31u + p.x) * 31u + p.y;
    }
    Check(cost == expected.cost, "Incorrect Q16 distance");

    const size_t bytes = reachable ? expected.count * sizeof(*points) : sizeof(points);
    const uint32_t searches = 32u;
    uint64_t elapsed = 0u;
    for (uint32_t i = 0; i < searches; ++i)
    {
        LaiueNavPathResult result = {.structSize = sizeof(result)};
        memset(points, 0xa5, sizeof(points));
        const uint64_t begin = PlatformMonotonicNanoseconds();
        LaiueNavGridClearancePath(route->grid, &bounds, route->start, route->goal, clearance,
                                  points, RouteCells, &result);
        elapsed += PlatformMonotonicNanoseconds() - begin;
        Check(result.status == expected.status && result.pathStatus == expected.pathStatus &&
                  result.count == expected.count && result.cost == cost &&
                  result.expansions == expected.expansions && !memcmp(points, reference, bytes),
              "Path changed");
    }
    LaiueTestRuntimeWrite(scenario);
    BenchmarkColumn(clearance);
    BenchmarkColumn(expected.count);
    BenchmarkColumn(expected.expansions);
    BenchmarkColumn(cost);
    BenchmarkColumn(searches);
    BenchmarkColumn(elapsed);
    BenchmarkColumn(checksum);
    LaiueTestRuntimeWrite("\n");
    return expected;
}

LAIUE_TEST_ENTRY(NavigationClearanceEntry)
{
    static Route route;
    Check(RouteOpen(&route, LaiueNavigationGetStaticServiceV1()), "Route setup");
    LaiueTestRuntimeWrite(
        "scenario,clearance_q8,points,expansions,cost_q16,searches,total_ns,checksum\n");
    CheckCentreBaseline(&route);
    const uint64_t original = Measure("route", &route, 64u, true).cost;
    Check(original == 2495418u, "Route corner reference changed");
    Measure("route", &route, 16u, true);
    Measure("route", &route, 1u, true);
    Check(LaiueNavGridFillRect(route.grid, &bounds, 1u) == LAIUE_NAV_OK, "Clear grid");
    const uint64_t direct = Measure("open", &route, 64u, true).cost;
    Check(original > direct && AtCentre(reference[1], route.goal), "Expected direct segment");
    for (int x = 5; x < RouteWidth - 1; x += 6)
    {
        const LaiueNavRect wall = {x, (x / 6) % 2, 1u, RouteHeight - 1u};
        Check(LaiueNavGridFillRect(route.grid, &wall, 0u) == LAIUE_NAV_OK, "Build corridor");
    }
    Check(Measure("corridors", &route, 64u, true).cost > direct, "Expected detour");

    /* Two endpoints, 15 isolated walls and one edge wall give 64 nodes.
     * A remote corner adds just one node without changing the route. */
    Check(LaiueNavGridFillRect(route.grid, &bounds, 1u) == LAIUE_NAV_OK, "Clear grid");
    for (int x = 3; x <= 31; x += 2)
        Check(LaiueNavGridSetCell(route.grid, x, 6, 0u) == LAIUE_NAV_OK, "Build wall row");
    Check(LaiueNavGridSetCell(route.grid, 0, 2, 0u) == LAIUE_NAV_OK, "Set edge wall");
    const LaiueNavPathResult local = Measure("nodes_64", &route, 64u, true);
    memcpy(route.turns, reference, local.count * sizeof(*reference));
    Check(LaiueNavGridSetCell(route.grid, 34, 12, 0u) == LAIUE_NAV_OK, "Set corner wall");
    const LaiueNavPathResult extra = Measure("nodes_65", &route, 64u, true);
    Check(local.cost > direct && local.cost == extra.cost && local.count == extra.count &&
              local.expansions == extra.expansions &&
              !memcmp(route.turns, reference, local.count * sizeof(*reference)),
          "Remote corner changed the search");

    Check(LaiueNavGridFillRect(route.grid, &bounds, 1u) == LAIUE_NAV_OK, "Clear grid");
    for (int y = 2; y <= 10; y += 2)
        for (int x = 2; x <= 32; x += 2)
            Check(LaiueNavGridSetCell(route.grid, x, y, 0u) == LAIUE_NAV_OK, "Set dense walls");
    const uint64_t narrow = Measure("dense", &route, 1u, true).cost;
    const uint64_t wide = Measure("dense", &route, 127u, true).cost;
    Check(narrow > direct && wide > narrow, "Expected a wider detour");
    const LaiueNavRect barrier = {31, 0, 1u, RouteHeight - 1u};
    Check(LaiueNavGridFillRect(route.grid, &barrier, 0u) == LAIUE_NAV_OK, "Build barrier");
    Check(Measure("gate", &route, 127u, true).cost > wide, "Expected a detour through the gate");
    Check(LaiueNavGridSetCell(route.grid, 31, RouteHeight - 1, 0u) == LAIUE_NAV_OK, "Seal gate");
    Measure("sealed", &route, 127u, false);
    RouteClose(&route);
    LAIUE_TEST_SUCCESS();
}
