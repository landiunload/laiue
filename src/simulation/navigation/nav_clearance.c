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

static uint64_t Squared(LaiueNavPoint256 from, LaiueNavPoint256 to)
{
    const int64_t dx = (int64_t)to.x - from.x, dy = (int64_t)to.y - from.y;
    return (uint64_t)(dx * dx + dy * dy) << 16;
}

static uint32_t Length(uint64_t squared)
{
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

/* Read up to 64 cells. The caller masks unused high bits. */
static uint64_t Row(const NavWalls *walls, uint32_t index, uint32_t size)
{
    const uint32_t word = index / 64u, shift = index % 64u;
    uint64_t bits = walls->bits[word] >> shift;
    if (size > 64u - shift)
        bits |= walls->bits[word + 1u] << (64u - shift);
    return bits;
}

/* Taut paths turn only at convex corners of the enlarged walls.
 * Each pair of adjacent columns needs one empty column and one with
 * exactly one blocked cell. Overlap the last column of each word so
 * corners on its boundary appear once, in the original row order. */
static uint32_t Collect(const NavWalls *walls, uint32_t radius, Corner *nodes, uint32_t capacity)
{
    uint32_t count = 2u;
    for (uint32_t y = 1u; y < walls->height; ++y)
        for (uint32_t x = 1u; x < walls->width; x += 63u)
        {
            const uint32_t span = walls->width - x < 63u ? walls->width - x : 63u;
            const uint32_t index = y * walls->width + x - 1u;
            const uint64_t top = Row(walls, index - walls->width, span + 1u);
            const uint64_t bottom = Row(walls, index, span + 1u);
            const uint64_t single = top ^ bottom, empty = ~(top | bottom);
            uint64_t turns = ((single & (empty >> 1u)) | (empty & (single >> 1u))) &
                             ((UINT64_C(1) << span) - 1u);
            for (uint32_t bit = 0u; turns; ++bit, turns >>= 1u)
            {
                if (!(turns & 1u))
                    continue;
                if (count < capacity)
                {
                    const uint32_t cx = (x + bit) * 256u, cy = y * 256u;
                    nodes[count].point =
                        (LaiueNavPoint256){(single >> bit) & 1u ? cx + radius : cx - radius,
                                           (top >> bit) & 3u ? cy + radius : cy - radius};
                }
                ++count;
            }
        }
    return count;
}

/* At a wall corner, a segment entering the blocked quadrant is
 * impossible. The low byte is r or 256-r, with 0 < r < 128. */
static bool EntersWall(LaiueNavPoint256 a, LaiueNavPoint256 b)
{
    const int32_t dx = (int32_t)b.x - (int32_t)a.x;
    const int32_t dy = (int32_t)b.y - (int32_t)a.y;
    return ((a.x & 128u) ? dx > 0 : dx < 0) && ((a.y & 128u) ? dy > 0 : dy < 0);
}

static bool Relax(const NavWalls *walls, const Corner *base, Corner *next, uint32_t current,
                  int32_t radius)
{
    if (next->cost != UINT64_MAX)
    {
        /* Siblings already have an equal or shorter route through
         * their shared parent by the triangle inequality. */
        if (next->cost <= base->cost || next->parent == base->parent)
            return false;
        /* A strictly better edge must save at least one Q16 unit.
         * All edge lengths fit in uint32_t, unlike the path cost. */
        const uint64_t limit = next->cost - base->cost - 1u;
        if (limit <= UINT32_MAX && Squared(base->point, next->point) > limit * limit)
            return false;
    }
    if ((current && EntersWall(base->point, next->point)) || EntersWall(next->point, base->point) ||
        !Visible(walls, base->point, next->point, radius))
        return false;
    next->cost = base->cost + Length(Squared(base->point, next->point));
    next->parent = current;
    return true;
}

/* Straight-line distance rounded up satisfies the triangle inequality.
 * If the cheapest open estimate has a clear segment to the goal, its
 * estimate is attainable. No later relaxation can improve it. */
static void Search(const NavWalls *walls, Corner *nodes, uint32_t count, int32_t radius,
                   LaiueNavPathResult *result)
{
    nodes[0].cost = 0u;
    nodes[0].parent = NAV_NONE;
    nodes[1].cost = UINT64_MAX;
    for (uint32_t i = 2u; i < count; ++i)
    {
        nodes[i].cost = UINT64_MAX;
        nodes[i].remaining = 0u;
    }
    uint32_t current = 0u;
    while (current != NAV_NONE)
    {
        ++result->expansions;
        Corner *base = &nodes[current];
        if (current && Visible(walls, base->point, nodes[1].point, radius))
        {
            nodes[1].cost = base->cost + base->remaining;
            nodes[1].parent = current;
            return;
        }
        base->remaining = NAV_NONE;
        /* Update and select in one pass. Strict comparisons preserve
         * the first corner in row order when estimates tie. */
        uint64_t best = UINT64_MAX;
        uint32_t choice = NAV_NONE;
        for (uint32_t i = 2u; i < count; ++i)
        {
            Corner *next = &nodes[i];
            if (next->remaining == NAV_NONE)
                continue;
            if (Relax(walls, base, next, current, radius) && !next->remaining)
                next->remaining = Length(Squared(next->point, nodes[1].point));
            if (next->cost < best && next->cost + next->remaining < best)
            {
                best = next->cost + next->remaining;
                choice = i;
            }
        }
        current = choice;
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
    if (!walls || Visible(walls, start, goal, radius))
    {
        nodes[0].point = start;
        nodes[1] = (Corner){goal, Length(Squared(start, goal)), 0u, 0u};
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
