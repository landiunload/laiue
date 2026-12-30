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
    LaiueNavCell path[RouteCells], smooth[RouteCells];
    uint32_t pathCount, smoothCount;
    LaiueNavCell scratch[RouteCells];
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
    const uint32_t count = route->nav->gridSmoothPath(route->grid, route->scratch, result.count);
    if (count < 2u || count > result.count)
    {
        route->error = "Invalid waypoint count.";
        return false;
    }
    for (uint32_t i = 0u; i < result.count; ++i)
        route->path[i] = (LaiueNavCell){raw[i][0], raw[i][1]};
    memcpy(route->smooth, route->scratch, count * sizeof(*route->smooth));
    route->pathCount = result.count;
    route->smoothCount = count;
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
