#include "../examples/route/scene.h"
#include "test_runtime.h"

static void Check(bool ok, const char *why)
{
    if (!ok)
    {
        LaiueTestRuntimeWrite(why);
        LaiueTestRuntimeExit(1);
    }
}

/* All walkable cells on this map have unit cost. Reverse distances from
 * the start therefore give the minimum cost to every possible flag. */
static void CheckShortest(const Route *route, const LaiueNavFlowField *distances)
{
    uint32_t cost = 0u;
    LaiueNavCell from = route->path[0];
    Check(from.x == route->start.x && from.y == route->start.y, "Wrong start");
    for (uint32_t i = 1; i < route->pathCount; ++i)
    {
        const LaiueNavCell to = route->path[i];
        const int x = (int)to.x, y = (int)to.y;
        const int dx = x - (int)from.x, dy = y - (int)from.y;
        Check(!RouteBlocked(x, y) && dx >= -1 && dx <= 1 && dy >= -1 && dy <= 1 && (dx || dy),
              "Invalid A* step");
        if (dx && dy)
            Check(!RouteBlocked(x, y - dy) && !RouteBlocked(x - dx, y), "Corner cut");
        cost += dx && dy ? LAIUE_NAV_GRID_DIAGONAL_STEP : LAIUE_NAV_GRID_STRAIGHT_STEP;
        from = to;
    }
    Check(from.x == route->goal.x && from.y == route->goal.y &&
              cost == route->nav->flowFieldCost(distances, from.x, from.y),
          "A* missed the shortest grid route");
}

LAIUE_TEST_ENTRY(RouteSceneEntry)
{
    static Route route;
    static Mesh mesh, rebuilt;
    Check(!RouteOpen(&route, NULL), "A missing provider must fail cleanly");
    LaiueNavigationServiceV1 legacy = *LaiueNavigationGetStaticServiceV1();
    legacy.structSize = LAIUE_NAVIGATION_SERVICE_V1_BASE_SIZE;
    Check(RouteOpen(&route, &legacy) && !RouteSupportsSight(&route) && route.smoothCount == 10u,
          "The original service still supports quick smoothing");
    RouteClose(&route);
    Check(RouteOpen(&route, LaiueNavigationGetStaticServiceV1()), "Route did not open");
    Check(route.pathCount == 35 && route.smoothCount == 10, "The cover route changed");
    const LaiueNavCell initial = route.goal;
    const LaiueNavRect bounds = {0, 0, RouteWidth, RouteHeight};
    LaiueNavFlowField *distances = NULL;
    Check(route.nav->flowFieldCreate(&distances) == LAIUE_NAV_OK &&
              route.nav->flowFieldBuild(distances, route.grid, &bounds, &route.start, 1u) ==
                  LAIUE_NAV_OK &&
              route.nav->flowFieldCost(distances, initial.x, initial.y) == 41038u,
          "The cover route cost changed");
    static LaiueNavSightNode nodes[RouteCells];
    Check(RouteBuildSight(&route, nodes) && RouteShortest(&route, nodes) &&
              route.smoothCount == 11u && nodes[RouteIndex(initial)].cost == 2509891u,
          "The shortest visible route changed");
    const LaiueNavSightNode saved = nodes[RouteIndex(initial)];
    nodes[RouteIndex(initial)].parent = RouteIndex(initial);
    Check(!RouteShortest(&route, nodes) && route.smoothCount == 11u, "Cycle in sight tree");
    nodes[RouteIndex(initial)] = saved;
    memcpy(route.scratch, route.path, route.pathCount * sizeof(*route.path));
    Check(RouteSmooth(&route, route.pathCount) && route.smoothCount == 10u, "Back to quick");
    Check(Compose(&mesh, &route), "Cover mesh too large");
    Check(!Pick(&route, Fit(1280, 720), 0, 0), "Outside tap changed the route");
    const View views[] = {Fit(2400, 1080), Fit(1280, 720), Fit(800, 1200)};
    for (unsigned v = 0; v < sizeof(views) / sizeof(views[0]); v++)
    {
        const View view = views[v];
        unsigned changedTiles = 0u;
        for (int y = 0; y < RouteHeight; ++y)
            for (int x = 0; x < RouteWidth; ++x)
            {
                const Point p = Grid((float)x + 0.5f, (float)y + 0.5f);
                const LaiueNavCell before = route.goal;
                const bool changed = Pick(&route, view, (int32_t)(view.left + view.scale * p.x),
                                          (int32_t)(view.top + view.scale * p.y));
                if (!changed)
                {
                    Check(route.goal.x == before.x && route.goal.y == before.y,
                          "Rejected tap moved flag");
                    continue;
                }
                Check(!RouteBlocked(x, y) && route.goal.x == x && route.goal.y == y, "Wrong tile");
                Check(Compose(&mesh, &route) && mesh.marker > 0 && mesh.marker < mesh.count,
                      "Mesh overflow");
                ++changedTiles;
                if (v == 0u)
                {
                    CheckShortest(&route, distances);
                    rebuilt.scenery = 0u;
                    Check(Compose(&rebuilt, &route) && mesh.count == rebuilt.count &&
                              mesh.marker == rebuilt.marker &&
                              memcmp(mesh.vertices, rebuilt.vertices,
                                     mesh.count * sizeof(mesh.vertices[0])) == 0,
                          "The cached and rebuilt scenes must agree");
                }
                if (v == 0u)
                    Check(RouteShortest(&route, nodes) && Compose(&mesh, &route),
                          "Shortest route unavailable");
                bool moving = false;
                const Point a = Traveller(&route, 0, &moving);
                Check(moving && a.x == Center(route.start).x && a.y == Center(route.start).y,
                      "Start");
                const Point b = Traveller(&route, 100000, &moving);
                Check(!moving && b.x == p.x && b.y == p.y, "Finish");
            }
        Check(changedTiles == 255u, "Every free tile except the start is reachable");
        Check(RouteTarget(&route, (int)initial.x, (int)initial.y) && route.pathCount == 35 &&
                  route.smoothCount == 10,
              "Reset failed");
    }
    route.nav->flowFieldDestroy(distances);
    RouteClose(&route);
    LAIUE_TEST_SUCCESS();
}
