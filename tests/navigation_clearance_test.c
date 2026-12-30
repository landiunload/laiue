#include "navigation/navigation_service.h"
#include "test_runtime.h"

#include <stddef.h>
#include <string.h>

typedef LaiueNavPoint256 Point;
enum
{
    MaxCells = 25,
    MaxPoints = 5 * MaxCells
};

static void Check(bool ok, const char *why)
{
    if (!ok)
    {
        LaiueTestRuntimeWrite(why);
        LaiueTestRuntimeExit(1);
    }
}

static LaiueNavCell Cell(LaiueNavRect r, uint32_t i)
{
    return (LaiueNavCell){r.x + i % r.width, r.y + i / r.width};
}

static Point Center(uint32_t i, uint32_t width)
{
    return (Point){256u * (i % width) + 128u, 256u * (i / width) + 128u};
}

static bool Same(Point a, Point b)
{
    return a.x == b.x && a.y == b.y;
}

static int64_t Magnitude(int64_t x)
{
    return x < 0 ? -x : x;
}

/* Test the open interior of every expanded wall. Separation on X, Y or
 * the segment normal suffices. Equality on any axis allows tangency. */
static bool Clear(Point a, Point b, uint32_t width, uint32_t walls, int64_t half)
{
    const int64_t dx = (int64_t)b.x - a.x, dy = (int64_t)b.y - a.y;
    for (uint32_t i = 0u; walls; ++i, walls >>= 1)
    {
        if (!(walls & 1u))
            continue;
        const Point c = Center(i, width);
        const int64_t x = (int64_t)c.x - a.x, y = (int64_t)c.y - a.y;
        if ((x >= half && x - dx >= half) || (x <= -half && x - dx <= -half) ||
            (y >= half && y - dy >= half) || (y <= -half && y - dy <= -half))
            continue;
        if ((!dx && !dy) || Magnitude(x * dy - y * dx) < half * (Magnitude(dx) + Magnitude(dy)))
            return false;
    }
    return true;
}

/* Least Q16 integer whose square covers the exact squared length. */
static uint32_t Length(Point a, Point b)
{
    const int64_t dx = (int64_t)b.x - a.x, dy = (int64_t)b.y - a.y;
    const uint64_t square = (uint64_t)(dx * dx + dy * dy) << 16;
    uint32_t lo = 0u, hi = (uint32_t)(Magnitude(dx) + Magnitude(dy)) * 256u;
    while (lo < hi)
    {
        const uint32_t mid = lo + (hi - lo) / 2u;
        if ((uint64_t)mid * mid < square)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo;
}

static bool InsideMap(Point p, LaiueNavRect r, uint32_t radius)
{
    return p.x >= radius && p.x <= 256u * r.width - radius && p.y >= radius &&
           p.y <= 256u * r.height - radius;
}

static void CheckMap(LaiueNavGrid *grid, LaiueNavRect r, uint32_t walls, uint32_t radius)
{
    static Point vertices[MaxPoints], path[MaxPoints + 1];
    static uint32_t cost[MaxPoints][MaxPoints];
    const uint32_t cells = r.width * r.height;
    Check(cells <= MaxCells && !(walls >> cells), "Bad map fixture");
    const int32_t half = 128 + (int32_t)radius;
    uint32_t count = cells;
    for (uint32_t i = 0; i < cells; ++i)
    {
        const LaiueNavCell cell = Cell(r, i);
        const bool wall = ((walls >> i) & 1u) != 0u;
        const uint8_t value = (uint8_t)(wall ? 0u : (i & 1u) ? 1u : 255u);
        Check(LaiueNavGridSetCell(grid, cell.x, cell.y, value) == LAIUE_NAV_OK, "Set cell");
        vertices[i] = Center(i, r.width);
        if (!wall)
            continue;
        /* Enumerate even redundant corners on the same straight wall. */
        for (int x = -half; x <= half; x += 2 * half)
            for (int y = -half; y <= half; y += 2 * half)
            {
                const Point p = {(uint32_t)((int)vertices[i].x + x),
                                 (uint32_t)((int)vertices[i].y + y)};
                if (InsideMap(p, r, radius) && Clear(p, p, r.width, walls, half))
                    vertices[count++] = p;
            }
    }
    /* Floyd-Warshall. Centres are endpoints, only corners are bends. */
    for (uint32_t i = 0; i < count; ++i)
        for (uint32_t j = 0; j <= i; ++j)
        {
            const Point a = vertices[i], b = vertices[j];
            cost[i][j] = Clear(a, b, r.width, walls, half) ? Length(a, b) : UINT32_MAX;
            cost[j][i] = cost[i][j];
        }
    for (uint32_t k = cells; k < count; ++k)
        for (uint32_t i = 0; i < count; ++i)
            for (uint32_t j = 0; j < count; ++j)
            {
                const uint64_t via = (uint64_t)cost[i][k] + cost[k][j];
                if (via < cost[i][j])
                    cost[i][j] = (uint32_t)via;
            }

    const uint64_t revision = LaiueNavGridRevision(grid);
    for (uint32_t i = 0; i < cells; ++i)
        for (uint32_t j = 0; j < cells; ++j)
        {
            LaiueNavPathResult result = {.structSize = sizeof(result)};
            const Point guard = {UINT32_MAX, UINT32_MAX};
            path[0] = path[MaxPoints] = guard;
            LaiueNavGridClearancePath(grid, &r, Cell(r, i), Cell(r, j), radius, path, MaxPoints,
                                      &result);
            Check(result.status == LAIUE_NAV_OK && Same(path[MaxPoints], guard), "Bad search");
            if (cost[i][j] == UINT32_MAX)
            {
                Check(result.pathStatus == LAIUE_NAV_PATH_NO_PATH && !result.count &&
                          !result.cost && Same(path[0], guard),
                      "Unreachable goal accepted");
                continue;
            }
            Check(result.pathStatus == LAIUE_NAV_PATH_FOUND && result.cost == cost[i][j] &&
                      result.count && result.count <= count && (result.count == 1u) == (i == j) &&
                      Same(path[0], vertices[i]) && Same(path[result.count - 1u], vertices[j]),
                  "Wrong shortest distance or endpoints");
            uint64_t total = 0u;
            for (uint32_t k = 1u; k < result.count; ++k)
            {
                const Point a = path[k - 1u], b = path[k];
                Check(InsideMap(b, r, radius) && !Same(a, b) && Clear(a, b, r.width, walls, half),
                      "Route intersects a wall or leaves the map");
                total += Length(a, b);
            }
            Check(total == result.cost, "Reported cost differs from path length");
        }
    Check(revision == LaiueNavGridRevision(grid), "Search changed the grid");
}

static void Reject(const LaiueNavGrid *grid, const LaiueNavRect *r, uint32_t radius,
                   LaiueNavStatus expected)
{
    Point out[3], saved[3];
    memset(saved, 0x5a, sizeof(saved));
    memcpy(out, saved, sizeof(out));
    const LaiueNavCell start = {0, 0}, goal = {1, 0};
    LaiueNavPathResult result = {.structSize = sizeof(result)};
    LaiueNavGridClearancePath(grid, r, start, goal, radius, out, 3u, &result);
    Check(result.status == expected &&
              result.pathStatus ==
                  (expected == LAIUE_NAV_OK ? LAIUE_NAV_PATH_NO_PATH : LAIUE_NAV_PATH_ERROR) &&
              !result.count && !result.cost && !memcmp(out, saved, sizeof(out)),
          "Rejected call changed output or returned the wrong status");
}

static void CheckLimits(LaiueNavGrid *grid, const LaiueNavigationServiceV1 *nav)
{
    const LaiueNavRect r = {0, 0, 3, 3};
    Reject(NULL, &r, 1, LAIUE_NAV_INVALID_ARGUMENT);
    Reject(grid, NULL, 1, LAIUE_NAV_INVALID_ARGUMENT);
    Reject(grid, &r, 0, LAIUE_NAV_INVALID_ARGUMENT);
    Reject(grid, &r, 128, LAIUE_NAV_INVALID_ARGUMENT);
    Reject(grid, &r, UINT32_MAX, LAIUE_NAV_INVALID_ARGUMENT);
    const LaiueNavRect invalid[] = {
        {0, 0, 0, 1}, {0, 0, 1, 0}, {INT64_MAX - 1, 0, 2, 1}, {0, INT64_MAX, 1, 1}};
    for (unsigned i = 0u; i < sizeof(invalid) / sizeof(*invalid); ++i)
        Reject(grid, &invalid[i], 32, LAIUE_NAV_INVALID_ARGUMENT);
    Reject(grid, &(LaiueNavRect){0, 0, 4097, 1}, 32, LAIUE_NAV_LIMIT_REACHED);
    Reject(grid, &(LaiueNavRect){0, 0, 0x80000001u, 2}, 32, LAIUE_NAV_LIMIT_REACHED);
    Reject(grid, &(LaiueNavRect){1, 0, 1, 1}, 32, LAIUE_NAV_OK);
    Reject(grid, &(LaiueNavRect){0, 0, 1, 1}, 32, LAIUE_NAV_OK);

    const LaiueNavCell a = {0, 1}, b = {2, 1};
    Check(LaiueNavGridFillRect(grid, &r, 1u) == LAIUE_NAV_OK &&
              LaiueNavGridSetCell(grid, 1, 1, 0u) == LAIUE_NAV_OK,
          "Set centre wall");
    LaiueNavPathResult result = {.structSize = sizeof(result)};
    LaiueNavGridClearancePath(grid, &r, a, b, 32, NULL, 1u, &result);
    Check(result.status == LAIUE_NAV_INVALID_ARGUMENT && result.pathStatus == LAIUE_NAV_PATH_ERROR,
          "Accepted missing output");
    LaiueNavGridClearancePath(grid, &r, a, b, 32, NULL, 0u, &result);
    Check(result.status == LAIUE_NAV_OK && result.pathStatus == LAIUE_NAV_PATH_BUFFER_TOO_SMALL &&
              result.count == 4u && result.cost != 0u,
          "Size query failed");
    const uint64_t cost = result.cost;
    Point path[5], saved[5];
    memset(saved, 0x5a, sizeof(saved));
    memcpy(path, saved, sizeof(path));
    nav->gridClearancePath(grid, &r, a, b, 32, path, 3u, &result);
    Check(result.status == LAIUE_NAV_OK && result.pathStatus == LAIUE_NAV_PATH_BUFFER_TOO_SMALL &&
              result.count == 4u && result.cost == cost && !memcmp(path, saved, sizeof(path)),
          "Short buffer modified");
    nav->gridClearancePath(grid, &r, a, b, 32, path, 4u, &result);
    Check(result.status == LAIUE_NAV_OK && result.pathStatus == LAIUE_NAV_PATH_FOUND &&
              result.count == 4u && result.cost == cost && Same(path[4], saved[4]),
          "Exact buffer failed");
    Check(result.expansions == 4u && result.cost == 177456u && Same(path[1], (Point){224u, 224u}) &&
              Same(path[2], (Point){544u, 224u}),
          "Equal detours must keep the first upper corners");
    LaiueNavGridClearancePath(grid, &r, a, b, 32, saved, 4u, &result);
    Check(!memcmp(path, saved, sizeof(path)), "Inconsistent tie or service result");
    LaiueNavGridClearancePath(grid, &r, a, a, 32, NULL, 0u, &result);
    Check(result.status == LAIUE_NAV_OK && result.pathStatus == LAIUE_NAV_PATH_BUFFER_TOO_SMALL &&
              result.count == 1u && !result.cost,
          "One-point size query failed");

    const LaiueNavRect row = {INT64_MAX - 4096, INT64_MIN, 4096, 1};
    LaiueNavGridClearancePath(grid, &row, Cell(row, 0), Cell(row, 4095), 127, path, 2u, &result);
    Check(result.status == LAIUE_NAV_OK && result.pathStatus == LAIUE_NAV_PATH_FOUND &&
              result.count == 2u && result.cost == UINT64_C(4095) * 65536u &&
              Same(path[0], Center(0, 4096)) && Same(path[1], Center(4095, 4096)),
          "Inclusive area limit or large local coordinates");
}

/* The middle chunk starts at local column 63 and ends just before 127.
 * Both turns cross word boundaries, with a different bit offset per row. */
static void CheckChunkEdges(uint8_t defaultCost)
{
    const LaiueNavGridDesc desc = {sizeof(desc), defaultCost};
    LaiueNavGrid *grid = NULL;
    Check(LaiueNavGridCreate(&desc, &grid) == LAIUE_NAV_OK, "Create chunk grid");
    const LaiueNavRect window = {-63, 23, 130, 3}, middle = {0, 0, 64, 64};
    const LaiueNavCell from = {-63, 24}, to = {66, 24};
    const LaiueNavRect left = {-64, 0, 64, 64}, right = {64, 0, 64, 64};
    Check(LaiueNavGridFillRect(grid, &left, 1u) == LAIUE_NAV_OK &&
              LaiueNavGridFillRect(grid, &right, 255u) == LAIUE_NAV_OK &&
              LaiueNavGridFillRect(grid, &middle, 0u) == LAIUE_NAV_OK,
          "Build separated chunks");
    Point path[4];
    LaiueNavPathResult result = {.structSize = sizeof(result)};
    LaiueNavGridClearancePath(grid, &window, from, to, 64u, path, 4u, &result);
    Check(result.status == LAIUE_NAV_OK && result.pathStatus == LAIUE_NAV_PATH_NO_PATH,
          "Missing or uniform blocked chunk was ignored");

    const LaiueNavRect gap = {0, 23, 64, 1};
    Check(LaiueNavGridFillRect(grid, &gap, 1u) == LAIUE_NAV_OK, "Open passage");
    LaiueNavGridClearancePath(grid, &window, from, to, 64u, path, 4u, &result);
    Check(result.pathStatus == LAIUE_NAV_PATH_FOUND && result.count == 4u &&
              Same(path[1], (Point){63u * 256u - 64u, 192u}) &&
              Same(path[2], (Point){127u * 256u + 64u, 192u}),
          "Lost a turn on a word or chunk boundary");
    Check(LaiueNavGridFillRect(grid, &middle, 2u) == LAIUE_NAV_OK, "Remove wall");
    LaiueNavGridClearancePath(grid, &window, from, to, 64u, path, 4u, &result);
    Check(result.pathStatus == LAIUE_NAV_PATH_FOUND && result.count == 2u &&
              result.cost == UINT64_C(129) * LAIUE_NAV_SIGHT_SCALE && !result.expansions,
          "Uniform open chunks did not give a direct path");
    LaiueNavGridDestroy(grid);
}

LAIUE_TEST_ENTRY(NavigationClearanceEntry)
{
    const LaiueNavigationServiceV1 *nav = LaiueNavigationGetStaticServiceV1();
    Check(nav &&
              nav->structSize >= offsetof(LaiueNavigationServiceV1, gridClearancePath) +
                                     sizeof(nav->gridClearancePath) &&
              nav->gridClearancePath && LAIUE_NAV_CLEARANCE_SCALE == 256u,
          "Missing clearance service");
    LaiueNavGrid *grid = NULL;
    const LaiueNavGridDesc desc = {sizeof(desc), 1u};
    Check(LaiueNavGridCreate(&desc, &grid) == LAIUE_NAV_OK, "Create grid");
    CheckLimits(grid, nav);
    CheckChunkEdges(0u);
    CheckChunkEdges(1u);
    const uint32_t radii[] = {1, 32, 64, 127};
    for (uint32_t walls = 0; walls < 512u; ++walls)
        for (unsigned i = 0; i < sizeof(radii) / sizeof(*radii); ++i)
            CheckMap(grid, (LaiueNavRect){-1, 63, 3, 3}, walls, radii[i]);

    /* The segment from (0,0) to (3,1) grazes the wall at exactly r = 64. */
    for (uint32_t radius = 63u; radius <= 65u; ++radius)
        CheckMap(grid, (LaiueNavRect){INT64_MIN, INT64_MAX - 2, 4, 2}, 1u << 4, radius);
    /* Two staggered walls leave a winding passage only 2/256 cells wide. */
    const uint32_t column = (1u << 1) | (1u << 6) | (1u << 11) | (1u << 16);
    CheckMap(grid, (LaiueNavRect){INT64_MAX - 5, INT64_MIN, 5, 5}, column | (column << 7), 127);
    LaiueNavGridDestroy(grid);
    LAIUE_TEST_SUCCESS();
}
