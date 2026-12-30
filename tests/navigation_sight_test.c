#include "navigation/navigation_service.h"
#include "test_runtime.h"

#include <stddef.h>
#include <string.h>

static void Check(bool ok, const char *why)
{
    if (!ok)
    {
        LaiueTestRuntimeWrite(why);
        LaiueTestRuntimeExit(1);
    }
}

static int Magnitude(int n)
{
    return n < 0 ? -n : n;
}

/* Separating axes for a segment and a closed wall square: X, Y and the
 * normal to the segment. Cell centres are integral, so a centre outside
 * the segment's bounding box is at least one full cell away on that axis. */
static uint32_t Edge(uint32_t a, uint32_t b, uint32_t width, uint32_t walls)
{
    const int ax = (int)(a % width), ay = (int)(a / width);
    const int dx = (int)(b % width) - ax, dy = (int)(b / width) - ay;
    for (uint32_t i = 0; walls; ++i, walls >>= 1)
    {
        if (!(walls & 1u))
            continue;
        const int x = (int)(i % width) - ax, y = (int)(i / width) - ay;
        if (x * (x - dx) <= 0 && y * (y - dy) <= 0 &&
            2 * Magnitude(x * dy - y * dx) <= Magnitude(dx) + Magnitude(dy))
            return UINT32_MAX;
    }
    const uint64_t square = (uint64_t)(dx * dx + dy * dy) << 32;
    uint32_t lo = 0, hi = (uint32_t)(Magnitude(dx) + Magnitude(dy)) * 65536u;
    while (lo < hi)
    {
        const uint32_t mid = (lo + hi) / 2u;
        if ((uint64_t)mid * mid < square)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo;
}

static LaiueNavCell Cell(LaiueNavRect r, uint32_t i)
{
    return (LaiueNavCell){r.x + i % r.width, r.y + i / r.width};
}

static void CheckMap(LaiueNavGrid *grid, const LaiueNavigationServiceV1 *nav, LaiueNavRect r,
                     uint32_t walls)
{
    static uint32_t cost[20][20];
    LaiueNavSightNode nodes[21], again[20];
    const uint32_t n = r.width * r.height;
    Check(n <= 20u && !(walls >> n), "Invalid fixture");
    for (uint32_t i = 0; i < n; ++i)
    {
        const LaiueNavCell p = Cell(r, i);
        const uint8_t value = (uint8_t)(((walls >> i) & 1u) ? 0u : ((i & 1u) ? 255u : 1u));
        Check(LaiueNavGridSetCell(grid, p.x, p.y, value) == LAIUE_NAV_OK, "Set cell");
        for (uint32_t j = 0; j < n; ++j)
            cost[i][j] = Edge(i, j, r.width, walls);
    }
    for (uint32_t k = 0; k < n; ++k)
        for (uint32_t i = 0; i < n; ++i)
            for (uint32_t j = 0; j < n; ++j)
            {
                const uint64_t via = (uint64_t)cost[i][k] + cost[k][j];
                if (via < cost[i][j])
                    cost[i][j] = (uint32_t)via;
            }

    const uint64_t revision = LaiueNavGridRevision(grid);
    for (uint32_t root = 0; root < n; ++root)
    {
        if ((walls >> root) & 1u)
            continue;
        const LaiueNavCell origin = Cell(r, root);
        memset(nodes, 0x55, sizeof(nodes));
        memset(again, 0xaa, sizeof(again));
        Check(LaiueNavGridBuildSightTree(grid, &r, origin, nodes, n + 1u) == LAIUE_NAV_OK &&
                  nodes[n].cost == 0x55555555u && nodes[n].parent == 0x55555555u,
              "Build or excess output write");
        Check(nav->gridBuildSightTree(grid, &r, origin, again, n) == LAIUE_NAV_OK &&
                  memcmp(nodes, again, n * sizeof(*nodes)) == 0,
              "Service or repeat mismatch");
        for (uint32_t i = 0; i < n; ++i)
        {
            const uint32_t parent = nodes[i].parent;
            Check(nodes[i].cost == cost[root][i], "Wrong shortest distance");
            if (nodes[i].cost == UINT32_MAX)
                Check(parent == UINT32_MAX, "Unreachable parent");
            else if (i == root)
                Check(parent == root, "Wrong root");
            else
                Check(parent < n && nodes[parent].cost < nodes[i].cost &&
                          Edge(i, parent, r.width, walls) == nodes[i].cost - nodes[parent].cost,
                      "Invalid tree edge");
        }
    }
    Check(revision == LaiueNavGridRevision(grid), "Search modified grid");
}

/* The only connection between these rows is at the far end. The bottom
 * row starts outside the initial search range, even though its leftmost
 * cell is two rows from the root. Cutting either corner is forbidden. */
static void CheckLongDetour(LaiueNavGrid *grid)
{
    enum
    {
        Width = LAIUE_NAV_SIGHT_MAXIMUM_AREA / 3u,
        Area = Width * 3u
    };
    static LaiueNavSightNode nodes[Area];
    const LaiueNavRect r = {-700, -64, Width, 3u};
    const LaiueNavRect wall = {r.x, r.y + 1, Width - 1u, 1u};
    Check(LaiueNavGridFillRect(grid, &r, 255u) == LAIUE_NAV_OK &&
              LaiueNavGridFillRect(grid, &wall, 0u) == LAIUE_NAV_OK &&
              LaiueNavGridBuildSightTree(grid, &r, Cell(r, 0), nodes, Area) == LAIUE_NAV_OK,
          "Long detour");
    for (uint32_t x = 0u; x < Width; ++x)
    {
        Check(nodes[x].parent == 0u && nodes[x].cost == x * LAIUE_NAV_SIGHT_SCALE, "Direct row");
        if (x + 1u < Width)
            Check(nodes[Width + x].cost == UINT32_MAX && nodes[Width + x].parent == UINT32_MAX,
                  "Wall reached");
        const LaiueNavSightNode end = nodes[2u * Width + x];
        Check(end.parent == (x + 1u < Width ? Area - 1u : Width - 1u) &&
                  end.cost == (2u * Width - x) * LAIUE_NAV_SIGHT_SCALE,
              "Wrong turn or skipped row");
    }
}

static void CheckLimits(LaiueNavGrid *grid)
{
    static LaiueNavSightNode nodes[4097], saved[4097];
    const LaiueNavRect r = {0, 100, 4096, 1};
    const LaiueNavCell origin = {4095, 100};
    Check(LaiueNavGridSetCell(grid, origin.x, origin.y, 1) == LAIUE_NAV_OK &&
              LaiueNavGridBuildSightTree(grid, &r, origin, nodes, 4096) == LAIUE_NAV_OK &&
              nodes[4095].cost == 0 && nodes[4095].parent == 4095u && nodes[0].cost == UINT32_MAX &&
              nodes[4094].parent == UINT32_MAX,
          "Inclusive area limit");
    memset(nodes, 0x3c, sizeof(nodes));
    memcpy(saved, nodes, sizeof(nodes));
    Check(LaiueNavGridBuildSightTree(NULL, &r, origin, nodes, 4096) == LAIUE_NAV_INVALID_ARGUMENT &&
              LaiueNavGridBuildSightTree(grid, NULL, origin, nodes, 4096) ==
                  LAIUE_NAV_INVALID_ARGUMENT &&
              LaiueNavGridBuildSightTree(grid, &r, origin, NULL, 4096) ==
                  LAIUE_NAV_INVALID_ARGUMENT &&
              LaiueNavGridBuildSightTree(grid, &r, origin, nodes, 4095) ==
                  LAIUE_NAV_INVALID_ARGUMENT &&
              LaiueNavGridBuildSightTree(grid, &r, Cell(r, 0), nodes, 4096) ==
                  LAIUE_NAV_INVALID_ARGUMENT,
          "Invalid argument accepted");
    const LaiueNavRect invalid[] = {
        {4095, 100, 0, 1}, {4095, 100, 1, 0}, {0, 100, 4095, 1}, {4095, 99, 1, 1}};
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i)
        Check(LaiueNavGridBuildSightTree(grid, &invalid[i], origin, nodes, 4097) ==
                  LAIUE_NAV_INVALID_ARGUMENT,
              "Invalid rectangle or origin");
    const LaiueNavCell last = {INT64_MAX - 1, INT64_MAX - 1};
    const LaiueNavRect wide = {last.x, last.y, 2, 1}, tall = {last.x, last.y, 1, 2};
    Check(LaiueNavGridSetCell(grid, last.x, last.y, 1) == LAIUE_NAV_OK &&
              LaiueNavGridBuildSightTree(grid, &wide, last, nodes, 2) ==
                  LAIUE_NAV_INVALID_ARGUMENT &&
              LaiueNavGridBuildSightTree(grid, &tall, last, nodes, 2) == LAIUE_NAV_INVALID_ARGUMENT,
          "Exclusive upper bound overflow");
    const LaiueNavRect big = {0, 100, 4097, 1}, wrapped = {4095, 100, 0x80000001u, 2};
    Check(LaiueNavGridBuildSightTree(grid, &big, origin, nodes, 4097) == LAIUE_NAV_LIMIT_REACHED &&
              LaiueNavGridBuildSightTree(grid, &wrapped, origin, nodes, 4097) ==
                  LAIUE_NAV_LIMIT_REACHED,
          "Area limit ignored");
    Check(memcmp(nodes, saved, sizeof(nodes)) == 0, "Rejected call modified output");
}

LAIUE_TEST_ENTRY(NavigationSightEntry)
{
    const LaiueNavigationServiceV1 *nav = LaiueNavigationGetStaticServiceV1();
    Check(nav &&
              nav->structSize >= offsetof(LaiueNavigationServiceV1, gridBuildSightTree) +
                                     sizeof(nav->gridBuildSightTree) &&
              nav->gridBuildSightTree,
          "Missing sight service");
    LaiueNavGrid *grid = NULL;
    const LaiueNavGridDesc desc = {sizeof(desc), 0};
    Check(LaiueNavGridCreate(&desc, &grid) == LAIUE_NAV_OK, "Create grid");
    CheckMap(grid, nav, (LaiueNavRect){0, 0, 1, 1}, 0u);
    for (uint32_t walls = 0; walls < 512u; ++walls)
        CheckMap(grid, nav, (LaiueNavRect){-1, 63, 3, 3}, walls);
    const LaiueNavRect extremes = {INT64_MIN, INT64_MAX - 4, 5, 4};
    CheckMap(grid, nav, extremes, 0u);
    for (uint32_t i = 0; i < 20u; ++i)
    {
        CheckMap(grid, nav, extremes, 1u << i);
        /* A 9 by 1 ray touches four cells at its midpoint. An 8 by 1
         * ray crosses one edge there. Check each wall in both orientations. */
        CheckMap(grid, nav, (LaiueNavRect){-3, 63, 10, 2}, 1u << i);
        CheckMap(grid, nav, (LaiueNavRect){63, -3, 2, 10}, 1u << i);
    }
    uint32_t mask = 17u;
    for (uint32_t i = 0; i < 128u; ++i)
    {
        mask = mask * 1664525u + 1013904223u;
        CheckMap(grid, nav, extremes, mask >> 12u);
    }
    CheckLimits(grid);
    CheckLongDetour(grid);
    LaiueNavGridDestroy(grid);
    LAIUE_TEST_SUCCESS();
}
