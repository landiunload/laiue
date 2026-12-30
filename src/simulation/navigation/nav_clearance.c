/* Exact visibility graph for a translating axis-aligned square. The
 * caller supplies a local immutable window, independent of world offsets. */
#include "navigation/nav_internal.h"

typedef struct Corner
{
    LaiueNavPoint256 point;
    uint64_t cost;
    uint32_t parent;
    uint32_t remaining;
} Corner;

static bool Blocked(const NavWalls *walls, uint32_t index)
{
    return ((walls->bits[index / 64u] >> (index % 64u)) & 1u) != 0u;
}

static uint32_t Length(LaiueNavPoint256 from, LaiueNavPoint256 to)
{
    const int64_t dx = (int64_t)to.x - from.x, dy = (int64_t)to.y - from.y;
    const uint64_t squared = (uint64_t)(dx * dx + dy * dy) << 16;
    return squared ? (uint32_t)NavIntegerSqrt(squared - 1u) + 1u : 0u;
}

/* Open interiors only. At a grid corner advance both coordinates together.
 * A ray exactly on a grid line cannot enter any cell interior. */
static bool ClearRay(const NavWalls *walls, int32_t x, int32_t y, int32_t dx, int32_t dy)
{
    if ((!dx && x % 256 == 0) || (!dy && y % 256 == 0))
        return true;
    const int32_t width = (int32_t)walls->width;
    const int32_t sx = dx < 0 ? -1 : 1, sy = dy < 0 ? -width : width;
    /* At endpoints on a grid line, use the cell on the inside of the ray. */
    const int32_t col = (x - (dx < 0)) / 256, row = (y - (dy < 0)) / 256;
    int32_t at = col + row * width;
    const int32_t last = (x + dx - (dx > 0)) / 256 + ((y + dy - (dy > 0)) / 256) * width;
    const int32_t nextX = dx < 0 ? x - col * 256 : (col + 1) * 256 - x;
    const int32_t nextY = dy < 0 ? y - row * 256 : (row + 1) * 256 - y;
    const int32_t ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    /* Each term is bounded by 256 * (4096 * 256). */
    int32_t error = nextX * ay - nextY * ax;
    for (;;)
    {
        if (Blocked(walls, (uint32_t)at))
            return false;
        if (at == last)
            return true;
        const int32_t previous = error;
        if (previous <= 0)
        {
            at += sx;
            error += 256 * ay;
        }
        if (previous >= 0)
        {
            at += sy;
            error -= 256 * ax;
        }
    }
}

/* Both endpoint squares are clear by construction. The two tangents
 * complete the boundary of the swept hull. A unit wall is wider than
 * that hull across the motion, so it cannot hide wholly inside it. */
static bool Visible(const NavWalls *walls, LaiueNavPoint256 a, LaiueNavPoint256 b, int32_t radius)
{
    const int32_t dx = (int32_t)b.x - (int32_t)a.x, dy = (int32_t)b.y - (int32_t)a.y;
    const int32_t ox = dy > 0 ? radius : dy < 0 ? -radius : 0;
    const int32_t oy = dx > 0 ? -radius : dx < 0 ? radius : 0;
    return ClearRay(walls, (int32_t)a.x + ox, (int32_t)a.y + oy, dx, dy) &&
           ClearRay(walls, (int32_t)a.x - ox, (int32_t)a.y - oy, dx, dy);
}

/* Taut paths turn only at convex corners of the enlarged walls.
 * Exactly one of the four adjacent cells must be blocked there. */
static uint32_t Collect(const NavWalls *walls, uint32_t radius, Corner *nodes, uint32_t capacity)
{
    uint32_t count = 2u;
    for (uint32_t y = 1u; y < walls->height; ++y)
        for (uint32_t x = 1u; x < walls->width; ++x)
        {
            const uint32_t i = y * walls->width + x;
            const bool tl = Blocked(walls, i - walls->width - 1u);
            const bool tr = Blocked(walls, i - walls->width);
            const bool bl = Blocked(walls, i - 1u);
            const bool br = Blocked(walls, i);
            if (tl + tr + bl + br != 1)
                continue;
            if (count < capacity)
                nodes[count].point =
                    (LaiueNavPoint256){tl || bl ? x * 256u + radius : x * 256u - radius,
                                       tl || tr ? y * 256u + radius : y * 256u - radius};
            ++count;
        }
    return count;
}

/* Straight-line distance rounded up satisfies the triangle inequality.
 * A* therefore settles each corner once. No edge list or heap of pairs. */
static void Search(const NavWalls *walls, Corner *nodes, uint32_t count, int32_t radius,
                   LaiueNavPathResult *result)
{
    for (uint32_t i = 0u; i < count; ++i)
    {
        nodes[i].cost = i ? UINT64_MAX : 0u;
        nodes[i].remaining = Length(nodes[i].point, nodes[1].point);
    }
    for (;;)
    {
        uint64_t best = nodes[1].cost;
        uint32_t current = NAV_NONE;
        for (uint32_t i = 0u; i < count; ++i)
        {
            const Corner *node = &nodes[i];
            if (node->remaining != NAV_NONE && node->cost < best &&
                node->cost + node->remaining < best)
            {
                best = node->cost + node->remaining;
                current = i;
            }
        }
        if (current == NAV_NONE)
            return;
        ++result->expansions;
        Corner *base = &nodes[current];
        base->remaining = NAV_NONE;
        for (uint32_t i = 1u; i < count; ++i)
        {
            Corner *next = &nodes[i];
            if (next->remaining == NAV_NONE || next->cost <= base->cost)
                continue;
            const uint64_t cost = base->cost + Length(base->point, next->point);
            if (cost < next->cost && cost + next->remaining < nodes[1].cost &&
                Visible(walls, base->point, next->point, radius))
            {
                next->cost = cost;
                next->parent = current;
            }
        }
    }
}

void NavSearchCorners(const NavWalls *walls, LaiueNavPoint256 start, LaiueNavPoint256 goal,
                      uint32_t clearance, LaiueNavPoint256 *points, uint32_t capacity,
                      LaiueNavPathResult *result)
{
    enum
    {
        Local = 64
    };
    Corner local[Local];
    Corner *nodes = local;
    const int32_t radius = (int32_t)clearance;
    if (Visible(walls, start, goal, radius))
    {
        nodes[0].point = start;
        nodes[1] = (Corner){goal, Length(start, goal), 0u, 0u};
    }
    else
    {
        const uint32_t count = Collect(walls, clearance, nodes, Local);
        if (count > Local)
        {
            nodes = PlatformAllocate(sizeof(*nodes) * count, false);
            if (!nodes)
            {
                result->status = LAIUE_NAV_OUT_OF_MEMORY;
                result->pathStatus = LAIUE_NAV_PATH_ERROR;
                return;
            }
            Collect(walls, clearance, nodes, count);
        }
        nodes[0].point = start;
        nodes[1].point = goal;
        Search(walls, nodes, count, radius, result);
    }
    if (nodes[1].cost != UINT64_MAX)
    {
        result->cost = nodes[1].cost;
        uint32_t end = result->cost ? 1u : 0u;
        result->count = 1u;
        for (uint32_t i = end; i; i = nodes[i].parent)
            ++result->count;
        if (result->count > capacity)
            result->pathStatus = LAIUE_NAV_PATH_BUFFER_TOO_SMALL;
        else
        {
            result->pathStatus = LAIUE_NAV_PATH_FOUND;
            for (uint32_t i = result->count; i > 0u; --i)
            {
                points[i - 1u] = nodes[end].point;
                if (end)
                    end = nodes[end].parent;
            }
        }
    }
    if (nodes != local)
        PlatformFree(nodes);
}
