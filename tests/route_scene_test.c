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

static void CheckTraveller(const Route *route, Point goal)
{
    bool moving = false;
    const Point a = Traveller(route, 0, &moving);
    Check(moving && a.x == Center(route->start).x && a.y == Center(route->start).y, "Start");
    const Point b = Traveller(route, 100000, &moving);
    const Point last = Waypoint(route, route->smoothCount - 1u);
    Check(!moving && b.x == goal.x && b.y == goal.y && last.x == goal.x && last.y == goal.y,
          "Finish");
}

static void CheckFirstTurn(Route *route, Mesh *mesh)
{
    Check(RouteSupportsCorners(route) && RouteCorners(route) && route->corners &&
              route->smoothCount == 10u && route->cornerCost == 2495418u && Compose(mesh, route),
          "Corner route unavailable");
    /* The first bend is 5.25 cells from the first cell centre on both axes. */
    const Point turn = Grid(5.75f, 5.75f);
    bool moving = false;
    const Point p = Traveller(route, Distance(Center(route->start), turn), &moving);
    Check(moving && p.x == turn.x && p.y == turn.y, "Traveller missed the first bend");
    bool drawn = false;
    for (uint32_t i = mesh->scenery; i < mesh->marker; ++i)
        if (mesh->vertices[i].position[0] == turn.x && mesh->vertices[i].position[1] == turn.y)
            drawn = true;
    Check(drawn, "No waypoint at the first bend");

    LaiueNavPoint256 saved[10];
    memcpy(saved, route->turns, sizeof(saved));
    const LaiueNavCell goal = route->goal;
    Check(route->nav->gridSetCell(route->grid, goal.x, goal.y, LAIUE_NAV_CELL_BLOCKED) ==
                  LAIUE_NAV_OK &&
              !RouteCorners(route) && route->corners && route->smoothCount == 10u &&
              route->cornerCost == 2495418u && !memcmp(saved, route->turns, sizeof(saved)),
          "Unreachable goal replaced the displayed path");
    Check(route->nav->gridSetCell(route->grid, goal.x, goal.y, 1u) == LAIUE_NAV_OK,
          "Failed to restore the flag");
}

LAIUE_TEST_ENTRY(RouteSceneEntry)
{
    static Route route;
    static Mesh mesh, rebuilt;
    Check(!RouteOpen(&route, NULL), "A missing provider must fail cleanly");
    LaiueNavigationServiceV1 legacy = *LaiueNavigationGetStaticServiceV1();
    legacy.structSize = LAIUE_NAVIGATION_SERVICE_V1_BASE_SIZE;
    Check(RouteOpen(&route, &legacy) && !RouteSupportsSight(&route) &&
              !RouteSupportsCorners(&route) && !RouteCorners(&route) && !route.corners &&
              route.smoothCount == 10u,
          "The original service still supports quick smoothing");
    legacy.structSize = (uint32_t)offsetof(LaiueNavigationServiceV1, gridClearancePath);
    Check(RouteSupportsSight(&route) && !RouteSupportsCorners(&route),
          "A sight-only service must not expose corner paths");
    legacy.structSize = (uint32_t)sizeof(legacy);
    legacy.gridClearancePath = NULL;
    Check(!RouteSupportsCorners(&route) && !RouteCorners(&route), "Missing clearance function");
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
    CheckFirstTurn(&route, &mesh);
    memcpy(route.scratch, route.path, route.pathCount * sizeof(*route.path));
    Check(RouteSmooth(&route, route.pathCount) && !route.corners && route.smoothCount == 10u,
          "Back to quick");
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
                Check(!route.corners && Compose(&mesh, &route) && mesh.marker > 0 &&
                          mesh.marker < mesh.count,
                      "Mesh overflow");
                CheckTraveller(&route, p);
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
                    Check(RouteCorners(&route) && route.corners && Compose(&mesh, &route),
                          "Corner route unavailable");
                    CheckTraveller(&route, p);
                    Check(RouteShortest(&route, nodes) && !route.corners && Compose(&mesh, &route),
                          "Shortest route unavailable");
                    CheckTraveller(&route, p);
                }
            }
        Check(changedTiles == 255u, "Every free tile except the start is reachable");
        Check(RouteCorners(&route) && RouteTarget(&route, (int)initial.x, (int)initial.y) &&
                  !route.corners && route.pathCount == 35 && route.smoothCount == 10,
              "Reset failed");
    }
    route.nav->flowFieldDestroy(distances);
    RouteClose(&route);
    LAIUE_TEST_SUCCESS();
}
