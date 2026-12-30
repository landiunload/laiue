#pragma once

#include "navigation/navigation_service.h"

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

enum
{
    RouteWidth = 35,
    RouteHeight = 13,
    RouteCells = RouteWidth * RouteHeight
};

// clang-format off
static const char RouteMap[RouteHeight][RouteWidth + 1] = {
    "######...###.#######..##...####....",
    "######...###.#######.......####....",
    "####......#..#######........###....",
    "####.........#######........###..G.",
    "##...........#######...##...###....",
    "..............###.....##.....##....",
    "......##......###.....##...........",
    ".....####.....###....###.........##",
    ".S...####......##....######......##",
    ".....######..........######.....###",
    ".....######........########.....###",
    "####.######........########.....###",
    "####.######........########.....###",
};
// clang-format on

/* Use zero-initialized storage outside the stack. Keep the service loaded until close. */
typedef struct Route
{
    const LaiueNavigationServiceV1 *nav;
    LaiueNavGrid *grid;
    LaiueNavQuery *query;
    LaiueNavCell start, goal;
    LaiueNavCell path[RouteCells];
    uint32_t pathCount, smoothCount;
    /* Only one line is active. Stage changes separately so a rejected
     * request never alters the path on screen. */
    union
    {
        LaiueNavCell smooth[RouteCells];
#if defined(LAIUE_NAV_CLEARANCE_SCALE)
        LaiueNavPoint256 turns[RouteCells];
#endif
    };
    union
    {
        LaiueNavCell scratch[RouteCells];
#if defined(LAIUE_NAV_CLEARANCE_SCALE)
        LaiueNavPoint256 candidate[RouteCells];
#endif
    };
    uint64_t cornerCost;
    bool corners;
    const char *error;
} Route;

static bool RouteBlocked(int x, int y)
{
    return x < 0 || y < 0 || x >= RouteWidth || y >= RouteHeight || RouteMap[y][x] == '#';
}

static void RouteClose(Route *route)
{
    if (!route || !route->nav)
        return;
    if (route->query)
        route->nav->queryDestroy(route->query);
    if (route->grid)
        route->nav->gridDestroy(route->grid);
    route->query = NULL;
    route->grid = NULL;
    route->nav = NULL;
    route->pathCount = route->smoothCount = 0u;
    route->corners = false;
}

static bool RouteSmooth(Route *route, uint32_t pathCount)
{
    const uint32_t count = route->nav->gridSmoothPath(route->grid, route->scratch, pathCount);
    if (count < 2u || count > pathCount)
    {
        route->error = "Invalid waypoint count.";
        return false;
    }
    memcpy(route->smooth, route->scratch, count * sizeof(*route->smooth));
    route->smoothCount = count;
    route->corners = false;
    return true;
}

static bool RouteTarget(Route *route, int x, int y)
{
    if (!route || !route->nav || RouteBlocked(x, y) ||
        (route->start.x == x && route->start.y == y) ||
        (route->pathCount && route->goal.x == x && route->goal.y == y))
        return false;
    const LaiueNavGridPathRequest request = {.structSize = sizeof(request),
                                             .start = route->start,
                                             .goal = {x, y},
                                             .bounds = {0, 0, RouteWidth, RouteHeight}};
    LaiueNavPathResult result = {.structSize = sizeof(result)};
    route->nav->gridFindPath(route->grid, route->query, &request, route->scratch, RouteCells,
                             &result);
    route->error = "Could not find a path from S to G.";
    if (result.status != LAIUE_NAV_OK || result.pathStatus != LAIUE_NAV_PATH_FOUND ||
        result.count < 2u || result.count > RouteCells)
        return false;

    /* Smoothing edits its input. Save the original cells compactly and publish
     * both paths together only after the new route succeeds. */
    uint8_t raw[RouteCells][2];
    for (uint32_t i = 0u; i < result.count; ++i)
    {
        const LaiueNavCell cell = route->scratch[i];
        if ((uint64_t)cell.x >= RouteWidth || (uint64_t)cell.y >= RouteHeight)
            return false;
        raw[i][0] = (uint8_t)cell.x;
        raw[i][1] = (uint8_t)cell.y;
    }
    if (!RouteSmooth(route, result.count))
        return false;
    for (uint32_t i = 0u; i < result.count; ++i)
        route->path[i] = (LaiueNavCell){raw[i][0], raw[i][1]};
    route->pathCount = result.count;
    route->goal = request.goal;
    route->error = NULL;
    return true;
}

static const char *RouteLoadMap(Route *route)
{
    int starts = 0, goals = 0;
    for (int y = 0; y < RouteHeight; ++y)
    {
        if (RouteMap[y][RouteWidth] != '\0')
            return "Map row is too long.";
        for (int x = 0; x < RouteWidth; ++x)
        {
            const char tile = RouteMap[y][x];
            if (tile == '#')
            {
                if (route->nav->gridSetCell(route->grid, x, y, LAIUE_NAV_CELL_BLOCKED) !=
                    LAIUE_NAV_OK)
                    return "Cannot place a wall.";
            }
            else if (tile == 'S')
            {
                route->start = (LaiueNavCell){x, y};
                ++starts;
            }
            else if (tile == 'G')
            {
                route->goal = (LaiueNavCell){x, y};
                ++goals;
            }
            else if (tile != '.')
                return "Invalid tile or row width.";
        }
    }
    if (starts != 1 || goals != 1)
        return "Mark exactly one start (S) and one goal (G).";
    return NULL;
}

static bool RouteOpen(Route *route, const LaiueNavigationServiceV1 *nav)
{
    if (!route || route->nav)
        return false;
    route->error = "Cannot create the grid or query.";
    if (!nav || nav->abiVersion != LAIUE_NAVIGATION_SERVICE_ABI_VERSION_1 ||
        nav->structSize <
            offsetof(LaiueNavigationServiceV1, gridSmoothPath) + sizeof(nav->gridSmoothPath) ||
        !nav->gridCreate || !nav->gridDestroy || !nav->queryCreate || !nav->queryDestroy ||
        !nav->gridSetCell || !nav->gridFindPath || !nav->gridSmoothPath)
        return false;
    route->nav = nav;
    const LaiueNavGridDesc desc = {sizeof(desc), 1u};
    if (nav->gridCreate(&desc, &route->grid) == LAIUE_NAV_OK &&
        nav->queryCreate(&route->query) == LAIUE_NAV_OK)
    {
        route->error = RouteLoadMap(route);
        if (!route->error && RouteTarget(route, (int)route->goal.x, (int)route->goal.y))
            return true;
    }
    RouteClose(route);
    return false;
}

#if defined(LAIUE_NAV_SIGHT_SCALE)
static inline bool RouteSupportsSight(const Route *route)
{
    const LaiueNavigationServiceV1 *nav = route->nav;
    return nav &&
           nav->structSize >=
               LAIUE_NAVIGATION_SERVICE_V1_BASE_SIZE + sizeof(nav->gridBuildSightTree) &&
           nav->gridBuildSightTree;
}

static inline bool RouteBuildSight(const Route *route, LaiueNavSightNode nodes[RouteCells])
{
    const LaiueNavRect bounds = {0, 0, RouteWidth, RouteHeight};
    return RouteSupportsSight(route) &&
           route->nav->gridBuildSightTree(route->grid, &bounds, route->start, nodes, RouteCells) ==
               LAIUE_NAV_OK;
}

static inline uint32_t RouteIndex(LaiueNavCell cell)
{
    return (uint32_t)(cell.y * RouteWidth + cell.x);
}

/* Follow parents backwards. Leave the displayed line intact on failure. */
static inline bool RouteShortest(Route *route, const LaiueNavSightNode nodes[RouteCells])
{
    const uint32_t start = RouteIndex(route->start);
    uint32_t first = RouteCells;
    for (uint32_t i = RouteIndex(route->goal);; i = nodes[i].parent)
    {
        if (i >= RouteCells || !first || nodes[i].cost == UINT32_MAX)
            return false;
        route->scratch[--first] = (LaiueNavCell){i % RouteWidth, i / RouteWidth};
        if (i == start)
            break;
    }
    route->corners = false;
    route->smoothCount = RouteCells - first;
    memcpy(route->smooth, route->scratch + first, route->smoothCount * sizeof(*route->smooth));
    return true;
}
#endif

#if defined(LAIUE_NAV_CLEARANCE_SCALE)
static inline bool RouteSupportsCorners(const Route *route)
{
    const LaiueNavigationServiceV1 *nav = route->nav;
    return nav &&
           nav->structSize >= offsetof(LaiueNavigationServiceV1, gridClearancePath) +
                                  sizeof(nav->gridClearancePath) &&
           nav->gridClearancePath;
}

static inline bool RouteCorners(Route *route)
{
    if (!RouteSupportsCorners(route))
        return false;
    const LaiueNavRect bounds = {0, 0, RouteWidth, RouteHeight};
    /* Keep a half-cell wide square for every flag on the map. */
    const uint32_t radius = LAIUE_NAV_CLEARANCE_SCALE / 4u;
    LaiueNavPathResult result = {.structSize = sizeof(result)};
    route->nav->gridClearancePath(route->grid, &bounds, route->start, route->goal, radius,
                                  route->candidate, RouteCells, &result);
    if (result.status != LAIUE_NAV_OK || result.pathStatus != LAIUE_NAV_PATH_FOUND ||
        result.count < 2u || result.count > RouteCells)
        return false;
    memcpy(route->turns, route->candidate, result.count * sizeof(*route->turns));
    route->smoothCount = result.count;
    route->cornerCost = result.cost;
    route->corners = true;
    return true;
}
#endif
