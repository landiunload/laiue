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

    static Route route;
    const bool ready = RouteOpen(&route, nav);
    if (ready)
        PrintRoute(&route);
    else
        fprintf(stderr, "%s\n", route.error);
    RouteClose(&route);
    LaiueModuleHostDestroy(host);
    return ready ? 0 : 1;
}
