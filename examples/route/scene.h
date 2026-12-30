#pragma once

#include "../../sdk/route/route.h"
#include "graphics/graphics_device_v2.h"
#include "math/scalar.h"

/* The cover's two grid axes are (21, 2) and (-11, 17). Scene units are
 * independent of screen density. The camera scales only X and Y. */
typedef struct Point
{
    float x, y;
} Point;
typedef struct View
{
    float left, top, scale;
} View;

static View Fit(int32_t width, int32_t height)
{
    const float w = (float)width, h = (float)height;
    const float scale = w / 948.0f < h / 474.0f ? w / 948.0f : h / 474.0f;
    return (View){w * 0.5f - 439.0f * scale, h * 0.5f - 199.0f * scale, scale};
}

static Point Grid(float x, float y)
{
    return (Point){143.0f + 21.0f * x - 11.0f * y, 62.5f + 2.0f * x + 17.0f * y};
}

static Point Center(LaiueNavCell cell)
{
    return Grid((float)cell.x + 0.5f, (float)cell.y + 0.5f);
}

static Point Waypoint(const Route *route, uint32_t i)
{
    if (!route->corners)
        return Center(route->smooth[i]);
    const LaiueNavPoint256 point = route->turns[i];
    return Grid((float)point.x / LAIUE_NAV_CLEARANCE_SCALE,
                (float)point.y / LAIUE_NAV_CLEARANCE_SCALE);
}

static bool Pick(Route *route, View view, int32_t sx, int32_t sy)
{
    const float dx = ((float)sx - view.left) / view.scale - 143.0f;
    const float dy = ((float)sy - view.top) / view.scale - 62.5f;
    const float x = (17.0f * dx + 11.0f * dy) / 379.0f;
    const float y = (21.0f * dy - 2.0f * dx) / 379.0f;
    return x >= 0.0f && x < RouteWidth && y >= 0.0f && y < RouteHeight &&
           RouteTarget(route, (int)x, (int)y);
}

enum
{
    MaxVertices = 16384
};
typedef struct Mesh
{
    LaiueGraphicsVertexV2 vertices[MaxVertices];
    uint32_t count, scenery, marker;
    bool full;
    Point circle[20];
} Mesh;

/* Generic vertices hold linear RGB. Approximate the sRGB transfer curve
 * for these decorative colours with a cubic, rounded to the nearest byte. */
static uint32_t Linear(uint32_t channel)
{
    const float v = (float)(channel & 255u) / 255.0f;
    return (uint32_t)(0.5f + 255.0f * v * (0.012523f + v * (0.682171f + 0.305306f * v)));
}

static uint32_t LinearColour(uint32_t rgb)
{
    return 0xff000000u | Linear(rgb >> 16) | (Linear(rgb >> 8) << 8) | (Linear(rgb) << 16);
}

static LaiueGraphicsVertexV2 Vertex(Point p, float z, uint32_t colour)
{
    return (LaiueGraphicsVertexV2){.position = {p.x, p.y, z}, .colorRGBA = colour};
}

static void Triangle(Mesh *m, Point a, Point b, Point c, uint32_t ca, uint32_t cb, uint32_t cc)
{
    if (m->count > MaxVertices - 3u)
    {
        m->full = true;
        return;
    }
    /* A nearer depth per facet keeps the painter's order with depth testing. */
    const float z = 0.95f - (float)m->count / 32768.0f;
    m->vertices[m->count++] = Vertex(a, z, ca);
    m->vertices[m->count++] = Vertex(b, z, cb);
    m->vertices[m->count++] = Vertex(c, z, cc);
}

static void Shade(Mesh *m, Point a, Point b, Point c, uint32_t ca, uint32_t cb, uint32_t cc)
{
    Triangle(m, a, b, c, LinearColour(ca), LinearColour(cb), LinearColour(cc));
}

static void Face(Mesh *m, Point a, Point b, Point c, uint32_t colour)
{
    const uint32_t linear = LinearColour(colour);
    Triangle(m, a, b, c, linear, linear, linear);
}

static Point Shift(Point a, float dx, float dy)
{
    return (Point){a.x + dx, a.y + dy};
}

static float Distance(Point a, Point b)
{
    const float x = b.x - a.x, y = b.y - a.y;
    return ScalarSqrt(x * x + y * y);
}

static Point Between(Point a, Point b, float t)
{
    return Shift(a, (b.x - a.x) * t, (b.y - a.y) * t);
}

static void Line(Mesh *m, Point a, Point b, float width, uint32_t colour)
{
    const float length = Distance(a, b);
    if (length < 0.001f)
        return;
    const float scale = width * 0.5f / length;
    const float x = (b.y - a.y) * scale, y = (a.x - b.x) * scale;
    Face(m, Shift(a, x, y), Shift(b, x, y), Shift(a, -x, -y), colour);
    Face(m, Shift(a, -x, -y), Shift(b, x, y), Shift(b, -x, -y), colour);
}

static void Disc(Mesh *m, Point p, float radius, uint32_t colour)
{
    Point a = Shift(p, radius, 0);
    for (unsigned i = 0u; i < 20u; ++i)
    {
        const Point b = Shift(p, radius * m->circle[i].x, radius * m->circle[i].y);
        Face(m, p, a, b, colour);
        a = b;
    }
}

static void Star(Mesh *m, Point p, float r, uint32_t colour)
{
    for (int s = -1; s <= 1; s += 2)
    {
        const float d = (float)s * r;
        Face(m, Shift(p, -0.23f * r, 0), Shift(p, 0.23f * r, 0), Shift(p, 0, d), colour);
        Face(m, Shift(p, 0, -0.23f * r), Shift(p, 0, 0.23f * r), Shift(p, d, 0), colour);
    }
}

static void Sky(Mesh *m)
{
    const Point focus = {590, 130};
    const Point corners[] = {{-620, -520}, {1498, -520}, {1498, 918}, {-620, 918}};
    for (unsigned i = 0; i < 4; i++)
        Shade(m, focus, corners[i], corners[(i + 1) % 4], 0x194061, 0x080e25, 0x080e25);
    for (unsigned i = 0; i < 168u; i++)
    {
        const Point p = {(float)((i * 641u + i * i * 3u) % 1193u) - 152.0f,
                         (float)((i * 701u + i * i * 7u) % 751u) - 176.0f};
        if (i % 9u == 0u)
            Star(m, p, 2.5f + (float)(i % 4u), 0x92d6ef);
        else
            Line(m, p, Shift(p, 1.3f, 0), 1.3f, i % 2u ? 0x5c95b4 : 0x76b7cc);
    }
}

static void Island(Mesh *m)
{
    const Point a = Grid(0, 0), b = Grid(RouteWidth, 0), c = Grid(RouteWidth, RouteHeight),
                d = Grid(0, RouteHeight);
    const Point e = Shift(b, 0, 26), f = Shift(c, 0, 26), g = Shift(d, 0, 26);
    Shade(m, b, e, c, 0x315677, 0x142440, 0x234160);
    Shade(m, e, f, c, 0x142440, 0x12203d, 0x234160);
    Shade(m, d, c, g, 0x234765, 0x234765, 0x0d1d39);
    Shade(m, c, f, g, 0x234765, 0x0d1d39, 0x0d1d39);
    Line(m, d, c, 7.0f, 0x357485);
    Line(m, c, b, 7.0f, 0x43899a);
    Shade(m, a, b, c, 0x286879, 0x255e73, 0x1b3c58);
    Shade(m, a, c, d, 0x286879, 0x1b3c58, 0x21536a);
    for (int x = 0; x <= RouteWidth; ++x)
        Line(m, Grid((float)x, 0), Grid((float)x, RouteHeight), 0.85f, 0x43788b);
    for (int y = 0; y <= RouteHeight; ++y)
        Line(m, Grid(0, (float)y), Grid(RouteWidth, (float)y), 0.85f, 0x43788b);
}

static void Obstacle(Mesh *m, Point p, float s, bool tree)
{
    const Point left = Shift(p, -11 * s, -8 * s), right = Shift(p, 11 * s, -8 * s),
                base = Shift(p, 0, -4 * s);
    Face(m, Shift(p, -11 * s, 1 * s), Shift(p, 0, -4 * s), Shift(p, 15 * s, 0), 0x123348);
    Face(m, Shift(p, -11 * s, 1 * s), Shift(p, 4 * s, 4 * s), Shift(p, 15 * s, 0), 0x123348);
    if (tree)
    {
        Line(m, p, Shift(p, 0, -10 * s), 4 * s, 0x102e42);
        const Point tip = Shift(p, 0, -34 * s), top = Shift(p, 0, -38 * s),
                    mid = Shift(p, 0, -12 * s);
        Face(m, left, tip, base, 0x52cbb5);
        Face(m, base, tip, right, 0x128491);
        Face(m, Shift(p, -8 * s, -16 * s), top, mid, 0x93ebc4);
        Face(m, mid, top, Shift(p, 8 * s, -16 * s), 0x26aa9c);
    }
    else
    {
        const Point a = Shift(p, -11 * s, -4 * s), b = Shift(p, -6 * s, -15 * s),
                    c = Shift(p, 3 * s, -19 * s), d = Shift(p, 11 * s, -5 * s),
                    e = Shift(p, 3 * s, 1 * s), f = Shift(p, -2 * s, -7 * s);
        Face(m, a, b, c, 0x89adbd);
        Face(m, a, c, f, 0x89adbd);
        Face(m, a, f, e, 0x54879d);
        Face(m, f, c, e, 0x54879d);
        Face(m, c, d, e, 0x376485);
    }
}

static void Path(Mesh *m, const Route *route)
{
    for (uint32_t i = 1; i < route->pathCount; i++)
    {
        const Point a = Center(route->path[i - 1]), b = Center(route->path[i]);
        const float length = Distance(a, b);
        for (uint32_t t = 0u; (float)t < length; t += 8u)
            Line(m, Between(a, b, (float)t / length),
                 Between(a, b, ScalarClamp((float)(t + 4u) / length, 0, 1)), 2.5f, 0x8feaff);
    }
    for (unsigned pass = 0; pass < 2; pass++)
        for (uint32_t i = 1; i < route->smoothCount; i++)
            Line(m, Waypoint(route, i - 1), Waypoint(route, i), pass ? 4.0f : 9.0f,
                 pass ? 0xffda77 : 0x12354b);
    for (uint32_t i = 1; i + 1 < route->smoothCount; i++)
    {
        const Point p = Waypoint(route, i);
        Disc(m, p, 6, 0xffefb4);
        Disc(m, p, 3, 0x173955);
    }
    for (int i = 0; i < 2; ++i)
    {
        const Point p = Center(i ? route->goal : route->start);
        Disc(m, p, 12, 0x243b4c);
        Disc(m, p, 10.5f, 0xffb747);
        Disc(m, p, 7.5f, 0xfff3ba);
        Disc(m, p, 4, 0xb96627);
    }
    const Point p = Center(route->goal);
    Line(m, Shift(p, 0, -6), Shift(p, 0, -48), 3.0f, 0xfff2b0);
    Shade(m, Shift(p, 1, -48), Shift(p, 29, -40), Shift(p, 1, -31), 0xffed94, 0xffbb48, 0xff9928);
}

static void Scenery(Mesh *m)
{
    for (unsigned i = 0u; i < 20u; ++i)
    {
        const float angle = (float)(i + 1u) * 0.31415927f;
        m->circle[i] = (Point){ScalarCos(angle), ScalarSin(angle)};
    }
    Sky(m);
    Island(m);
    for (int y = 0; y < RouteHeight; y++)
        for (int x = 0; x < RouteWidth; x++)
            if (RouteBlocked(x, y))
            {
                const unsigned h = (unsigned)(x + RouteWidth * y) * 2654435761u;
                const float s = 0.6f + 0.1f * (float)((h >> 24) % 5u);
                Obstacle(m, Shift(Grid((float)x + 0.5f, (float)y + 0.5f), 0, 1), s,
                         (h >> 16) % 3u != 0u);
            }
    m->scenery = m->count;
}

static bool Compose(Mesh *m, const Route *route)
{
    m->count = m->scenery;
    m->full = false;
    if (!m->scenery)
        Scenery(m);
    Path(m, route);
    m->marker = m->count;
    /* Draw the traveller separately, translating the same mesh each frame. */
    const Point origin = {0};
    Disc(m, origin, 9, 0x103850);
    Disc(m, origin, 7, 0x56ecf5);
    Disc(m, origin, 4.5f, 0xf2ffff);
    return !m->full;
}

static Point Traveller(const Route *route, float distance, bool *moving)
{
    Point a = Waypoint(route, 0u);
    for (uint32_t i = 1; i < route->smoothCount; i++)
    {
        const Point b = Waypoint(route, i);
        const float length = Distance(a, b);
        if (distance < length)
        {
            *moving = true;
            return Between(a, b, distance / length);
        }
        distance -= length;
        a = b;
    }
    *moving = false;
    return Center(route->goal);
}
