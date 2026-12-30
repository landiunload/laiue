#include "mod/module_host.h"
#include "navigation/navigation_service.h"

#include <inttypes.h>
#include <stdio.h>

enum
{
    Width = 35,
    Height = 13
};

// clang-format off
static char map[Height][Width + 1] = {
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

static void MarkPath(const LaiueNavCell *path, uint32_t count, char mark)
{
    for (uint32_t i = 1u; i + 1u < count; ++i)
        map[path[i].y][path[i].x] = mark;
}

static const char *Route(const LaiueNavigationServiceV1 *nav, LaiueNavGrid *grid,
                         LaiueNavQuery *query)
{
    LaiueNavGridPathRequest request = {.structSize = sizeof(request),
                                       .bounds = {0, 0, Width, Height}};
    int starts = 0, goals = 0;
    for (int y = 0; y < Height; ++y)
    {
        if (map[y][Width] != '\0')
            return "Map row is too long.";
        for (int x = 0; x < Width; ++x)
        {
            const char tile = map[y][x];
            if (tile == '#')
            {
                if (nav->gridSetCell(grid, x, y, LAIUE_NAV_CELL_BLOCKED) != LAIUE_NAV_OK)
                    return "Cannot place a wall.";
            }
            else if (tile == 'S')
            {
                request.start = (LaiueNavCell){x, y};
                ++starts;
            }
            else if (tile == 'G')
            {
                request.goal = (LaiueNavCell){x, y};
                ++goals;
            }
            else if (tile != '.')
                return "Invalid tile or row width.";
        }
    }
    if (starts != 1 || goals != 1)
        return "Mark exactly one start (S) and one goal (G).";

    LaiueNavCell path[Width * Height];
    LaiueNavPathResult result = {.structSize = sizeof(result)};
    nav->gridFindPath(grid, query, &request, path, Width * Height, &result);
    if (result.status != LAIUE_NAV_OK || result.pathStatus != LAIUE_NAV_PATH_FOUND)
        return "Could not find a path from S to G.";

    MarkPath(path, result.count, '*');
    const uint32_t count = nav->gridSmoothPath(grid, path, result.count);
    if (count < 2 || count > result.count)
        return "Invalid waypoint count.";
    MarkPath(path, count, 'o');
    printf("A*  %" PRIu32 " cells  ->  %" PRIu32 " waypoints\n\n", result.count, count);
    for (int y = 0; y < Height; ++y)
        puts(map[y]);
    puts("\nS start   G goal   # wall   * route   o waypoint");
    return NULL;
}

int main(void)
{
    LaiueModuleHost *host = NULL;
    LaiueModuleDiagnostic error = {0};
    const LaiueNavigationServiceV1 *nav = LaiueModuleOpenServiceV1(
        "navigation", LAIUE_NAVIGATION_SERVICE_NAME, LAIUE_NAVIGATION_SERVICE_ABI_VERSION_1,
        sizeof(*nav), &host, &error);
    if (!nav)
    {
        fprintf(stderr, "%s\n", error.message);
        return 1;
    }

    const LaiueNavGridDesc desc = {sizeof(desc), 1};
    LaiueNavGrid *grid = NULL;
    LaiueNavQuery *query = NULL;
    const char *failure = "Cannot create the grid or query.";
    if (nav->gridCreate(&desc, &grid) == LAIUE_NAV_OK && nav->queryCreate(&query) == LAIUE_NAV_OK)
        failure = Route(nav, grid, query);
    if (failure)
        fprintf(stderr, "%s\n", failure);
    nav->queryDestroy(query);
    nav->gridDestroy(grid);
    LaiueModuleHostDestroy(host);
    return failure != NULL;
}
