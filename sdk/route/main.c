#include "mod/module_host.h"
#include "route.h"

#include <inttypes.h>
#include <stdio.h>

static void MarkPath(char map[][RouteWidth + 1], const LaiueNavCell *path, uint32_t count,
                     char mark)
{
    for (uint32_t i = 1u; i + 1u < count; ++i)
        map[path[i].y][path[i].x] = mark;
}

static void PrintRoute(const Route *route)
{
    char map[RouteHeight][RouteWidth + 1];
    memcpy(map, RouteMap, sizeof(map));
    MarkPath(map, route->path, route->pathCount, '*');
    MarkPath(map, route->smooth, route->smoothCount, 'o');
    printf("A*  %" PRIu32 " cells  ->  %" PRIu32 " waypoints\n\n", route->pathCount,
           route->smoothCount);
    for (int y = 0; y < RouteHeight; ++y)
        puts(map[y]);
    puts("\nS start   G goal   # wall   * route   o waypoint");
}

static int PrintShortest(Route *route)
{
#if defined(LAIUE_NAV_SIGHT_SCALE)
    if (!RouteSupportsSight(route))
    {
        fputs("This navigation module lacks sight trees.\n", stderr);
        return 125;
    }
    LaiueNavSightNode nodes[RouteCells];
    if (!RouteBuildSight(route, nodes) || !RouteShortest(route, nodes))
    {
        fputs("Shortest route unavailable. Check the navigation module and map.\n", stderr);
        return 1;
    }
    const double length = (double)nodes[RouteIndex(route->goal)].cost / LAIUE_NAV_SIGHT_SCALE;
    printf("Shortest  %.2f cells  ->  %" PRIu32 " waypoints\n", length, route->smoothCount);
    for (uint32_t i = 0; i < route->smoothCount; ++i)
        printf("(%" PRId64 ",%" PRId64 ")%c", route->smooth[i].x, route->smooth[i].y,
               i + 1u == route->smoothCount ? '\n' : ' ');
    return 0;
#else
    (void)route;
    fputs("This SDK lacks sight trees.\n", stderr);
    return 125;
#endif
}

static int PrintCorners(Route *route)
{
#if defined(LAIUE_NAV_CLEARANCE_SCALE)
    if (!RouteSupportsCorners(route))
    {
        fputs("This navigation module lacks clearance paths.\n", stderr);
        return 125;
    }
    if (!RouteCorners(route))
    {
        fputs("Could not find a route with this clearance.\n", stderr);
        return 1;
    }
    const double scale = LAIUE_NAV_CLEARANCE_SCALE;
    printf("Corners  %.2f cells  ->  %" PRIu32 " waypoints\n",
           (double)route->cornerCost / LAIUE_NAV_SIGHT_SCALE, route->smoothCount);
    /* Match --shortest, where (0,0) is the centre of the first cell. */
    for (uint32_t i = 0; i < route->smoothCount; ++i)
        printf("(%.10g,%.10g)%c", route->turns[i].x / scale - 0.5, route->turns[i].y / scale - 0.5,
               i + 1u == route->smoothCount ? '\n' : ' ');
    return 0;
#else
    (void)route;
    fputs("This SDK lacks clearance paths.\n", stderr);
    return 125;
#endif
}

int main(int argc, char **argv)
{
    const bool shortest = argc == 2 && strcmp(argv[1], "--shortest") == 0;
    const bool corners = argc == 2 && strcmp(argv[1], "--corners") == 0;
    if (argc != 1 && !shortest && !corners)
    {
        fputs("Usage: find_route [--shortest | --corners]\n", stderr);
        return 1;
    }
    LaiueModuleHost *host = NULL;
    LaiueModuleDiagnostic error = {0};
    const LaiueNavigationServiceV1 *nav = LaiueModuleOpenServiceV1(
        "navigation", LAIUE_NAVIGATION_SERVICE_NAME, LAIUE_NAVIGATION_SERVICE_ABI_VERSION_1,
        offsetof(LaiueNavigationServiceV1, gridSmoothPath) + sizeof(nav->gridSmoothPath), &host,
        &error);
    if (!nav)
    {
        fprintf(stderr, "%s\n", error.message);
        return 1;
    }

    static Route route;
    int result = 0;
    if (!RouteOpen(&route, nav))
    {
        fprintf(stderr, "%s\n", route.error);
        result = 1;
    }
    else if (shortest)
        result = PrintShortest(&route);
    else if (corners)
        result = PrintCorners(&route);
    else
        PrintRoute(&route);
    RouteClose(&route);
    LaiueModuleHostDestroy(host);
    return result;
}
