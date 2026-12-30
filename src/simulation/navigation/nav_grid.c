#include "navigation/nav_internal.h"

#include <string.h>

#define CHUNK_SHIFT 6u
#define CHUNK_SIDE (1u << CHUNK_SHIFT)
#define CHUNK_MASK (CHUNK_SIDE - 1u)
#define CHUNK_CELLS UINT32_C(4096) /* CHUNK_SIDE²: 64 × 64 */

/* Чанк, целиком заполненный одной стоимостью, не хранит массив клеток:
 * бескрайний луг или море стоят одну запись. */
typedef struct GridChunk
{
    int64_t chunkX;
    int64_t chunkY;
    uint8_t *cells;
    uint8_t uniform;
    uint8_t used;
} GridChunk;

struct LaiueNavGrid
{
    GridChunk *slots;
    uint32_t capacity; /* степень двойки */
    uint32_t count;
    uint8_t defaultCost;
    uint64_t revision;
};

struct LaiueNavFlowField
{
    LaiueNavQuery query;
    uint8_t *directions;
    uint32_t directionCapacity;
    LaiueNavRect bounds;
    bool built;
};

/* Направления по порядку из navigation.h. */
static const int32_t directionX[8] = {1, 1, 0, -1, -1, -1, 0, 1};
static const int32_t directionY[8] = {0, 1, 1, 1, 0, -1, -1, -1};

static int64_t FloorChunk(int64_t value)
{
    return value >= 0 ? value >> CHUNK_SHIFT : ~((~value) >> CHUNK_SHIFT);
}

static uint32_t LocalIndex(int64_t x, int64_t y)
{
    return (uint32_t)(((uint64_t)y & CHUNK_MASK) << CHUNK_SHIFT) |
           (uint32_t)((uint64_t)x & CHUNK_MASK);
}

static uint64_t Mix(int64_t chunkX, int64_t chunkY)
{
    uint64_t value = (uint64_t)chunkX * UINT64_C(0x9E3779B97F4A7C15) ^ (uint64_t)chunkY;
    value ^= value >> 30u;
    value *= UINT64_C(0xBF58476D1CE4E5B9);
    value ^= value >> 27u;
    value *= UINT64_C(0x94D049BB133111EB);
    return value ^ (value >> 31u);
}

static const GridChunk *FindChunk(const LaiueNavGrid *grid, int64_t chunkX, int64_t chunkY)
{
    if (grid->capacity == 0u)
        return NULL;
    uint32_t index = (uint32_t)Mix(chunkX, chunkY) & (grid->capacity - 1u);
    for (;;)
    {
        const GridChunk *chunk = &grid->slots[index];
        if (chunk->used == 0u)
            return NULL;
        if (chunk->chunkX == chunkX && chunk->chunkY == chunkY)
            return chunk;
        index = (index + 1u) & (grid->capacity - 1u);
    }
}

static bool Rehash(LaiueNavGrid *grid, uint32_t capacity)
{
    GridChunk *slots = PlatformAllocate((size_t)capacity * sizeof(*slots), true);
    if (slots == NULL)
        return false;
    for (uint32_t index = 0u; index < grid->capacity; ++index)
    {
        const GridChunk *chunk = &grid->slots[index];
        if (chunk->used == 0u)
            continue;
        uint32_t target = (uint32_t)Mix(chunk->chunkX, chunk->chunkY) & (capacity - 1u);
        while (slots[target].used != 0u)
            target = (target + 1u) & (capacity - 1u);
        slots[target] = *chunk;
    }
    PlatformFree(grid->slots);
    grid->slots = slots;
    grid->capacity = capacity;
    return true;
}

static GridChunk *ObtainChunk(LaiueNavGrid *grid, int64_t chunkX, int64_t chunkY)
{
    GridChunk *existing = (GridChunk *)FindChunk(grid, chunkX, chunkY);
    if (existing != NULL)
        return existing;
    /* Заполнение не выше половины держит пробы короткими. */
    if ((grid->count + 1u) * 2u > grid->capacity)
    {
        if (grid->capacity > UINT32_MAX / 4u ||
            !Rehash(grid, grid->capacity == 0u ? 64u : grid->capacity * 2u))
            return NULL;
    }
    uint32_t index = (uint32_t)Mix(chunkX, chunkY) & (grid->capacity - 1u);
    while (grid->slots[index].used != 0u)
        index = (index + 1u) & (grid->capacity - 1u);
    GridChunk *chunk = &grid->slots[index];
    chunk->chunkX = chunkX;
    chunk->chunkY = chunkY;
    chunk->cells = NULL;
    chunk->uniform = grid->defaultCost;
    chunk->used = 1u;
    ++grid->count;
    return chunk;
}

static bool Materialize(GridChunk *chunk)
{
    if (chunk->cells != NULL)
        return true;
    chunk->cells = PlatformAllocate(CHUNK_CELLS, false);
    if (chunk->cells == NULL)
        return false;
    memset(chunk->cells, chunk->uniform, CHUNK_CELLS);
    return true;
}

LaiueNavStatus LaiueNavGridCreate(const LaiueNavGridDesc *desc, LaiueNavGrid **outGrid)
{
    if (outGrid != NULL)
        *outGrid = NULL;
    if (desc == NULL || outGrid == NULL || desc->structSize < sizeof(*desc))
        return LAIUE_NAV_INVALID_ARGUMENT;
    LaiueNavGrid *grid = PlatformAllocate(sizeof(*grid), true);
    if (grid == NULL)
        return LAIUE_NAV_OUT_OF_MEMORY;
    grid->defaultCost = desc->defaultCost;
    *outGrid = grid;
    return LAIUE_NAV_OK;
}

void LaiueNavGridDestroy(LaiueNavGrid *grid)
{
    if (grid == NULL)
        return;
    for (uint32_t index = 0u; index < grid->capacity; ++index)
        PlatformFree(grid->slots[index].cells);
    PlatformFree(grid->slots);
    PlatformFree(grid);
}

uint8_t LaiueNavGridGetCell(const LaiueNavGrid *grid, int64_t x, int64_t y)
{
    if (grid == NULL)
        return LAIUE_NAV_CELL_BLOCKED;
    const GridChunk *chunk = FindChunk(grid, FloorChunk(x), FloorChunk(y));
    if (chunk == NULL)
        return grid->defaultCost;
    return chunk->cells == NULL ? chunk->uniform : chunk->cells[LocalIndex(x, y)];
}

LaiueNavStatus LaiueNavGridSetCell(LaiueNavGrid *grid, int64_t x, int64_t y, uint8_t cost)
{
    if (grid == NULL)
        return LAIUE_NAV_INVALID_ARGUMENT;
    const int64_t chunkX = FloorChunk(x);
    const int64_t chunkY = FloorChunk(y);
    const GridChunk *found = FindChunk(grid, chunkX, chunkY);
    const uint8_t current =
        found == NULL ? grid->defaultCost
                      : (found->cells == NULL ? found->uniform : found->cells[LocalIndex(x, y)]);
    if (current == cost)
        return LAIUE_NAV_OK;
    GridChunk *chunk = ObtainChunk(grid, chunkX, chunkY);
    if (chunk == NULL || !Materialize(chunk))
        return LAIUE_NAV_OUT_OF_MEMORY;
    chunk->cells[LocalIndex(x, y)] = cost;
    ++grid->revision;
    return LAIUE_NAV_OK;
}

LaiueNavStatus LaiueNavGridFillRect(LaiueNavGrid *grid, const LaiueNavRect *rect, uint8_t cost)
{
    if (grid == NULL || rect == NULL)
        return LAIUE_NAV_INVALID_ARGUMENT;
    if (rect->width == 0u || rect->height == 0u)
        return LAIUE_NAV_OK;
    if (rect->x > INT64_MAX - (int64_t)rect->width || rect->y > INT64_MAX - (int64_t)rect->height)
        return LAIUE_NAV_INVALID_ARGUMENT;
    const int64_t endX = rect->x + (int64_t)rect->width;
    const int64_t endY = rect->y + (int64_t)rect->height;
    /* Первый проход только выделяет чанки и клетки, второй пишет: при
     * нехватке памяти сетка остаётся прежней, а не залитой наполовину. */
    for (uint32_t pass = 0u; pass < 2u; ++pass)
        for (int64_t chunkY = FloorChunk(rect->y); chunkY <= FloorChunk(endY - 1); ++chunkY)
            for (int64_t chunkX = FloorChunk(rect->x); chunkX <= FloorChunk(endX - 1); ++chunkX)
            {
                const int64_t originX = chunkX * (int64_t)CHUNK_SIDE;
                const int64_t originY = chunkY * (int64_t)CHUNK_SIDE;
                const int64_t fromX = rect->x > originX ? rect->x : originX;
                const int64_t fromY = rect->y > originY ? rect->y : originY;
                /* Последний чанк может продолжаться за INT64_MAX. Сначала
                 * ограничиваем его локальный размер концом прямоугольника. */
                const int64_t remainingX = endX - originX;
                const int64_t remainingY = endY - originY;
                const int64_t width = remainingX < CHUNK_SIDE ? remainingX : CHUNK_SIDE;
                const int64_t height = remainingY < CHUNK_SIDE ? remainingY : CHUNK_SIDE;
                const int64_t toX = originX + width;
                const int64_t toY = originY + height;
                const bool whole = fromX == originX && fromY == originY && width == CHUNK_SIDE &&
                                   height == CHUNK_SIDE;
                if (whole && cost == grid->defaultCost && FindChunk(grid, chunkX, chunkY) == NULL)
                    continue;
                /* Во втором проходе чанк уже есть, а клетки уже выделены. */
                GridChunk *chunk = ObtainChunk(grid, chunkX, chunkY);
                if (chunk == NULL || (!whole && !Materialize(chunk)))
                    return LAIUE_NAV_OUT_OF_MEMORY;
                if (pass == 0u)
                    continue;
                if (whole)
                {
                    PlatformFree(chunk->cells);
                    chunk->cells = NULL;
                    chunk->uniform = cost;
                    continue;
                }
                for (int64_t y = fromY; y < toY; ++y)
                    memset(chunk->cells + LocalIndex(fromX, y), cost, (size_t)(toX - fromX));
            }
    ++grid->revision;
    return LAIUE_NAV_OK;
}

uint64_t LaiueNavGridRevision(const LaiueNavGrid *grid)
{
    return grid == NULL ? 0u : grid->revision;
}

/* ---- Чтение клеток в окне поиска ---------------------------------------------
 * Последний найденный чанк запоминается: соседние клетки почти всегда лежат
 * в нём же. */

typedef struct CellReader
{
    const LaiueNavGrid *grid;
    const GridChunk *chunk;
    int64_t chunkX;
    int64_t chunkY;
    bool cached;
} CellReader;

static uint8_t ReadCell(CellReader *reader, int64_t x, int64_t y)
{
    const int64_t chunkX = FloorChunk(x);
    const int64_t chunkY = FloorChunk(y);
    if (!reader->cached || chunkX != reader->chunkX || chunkY != reader->chunkY)
    {
        reader->chunk = FindChunk(reader->grid, chunkX, chunkY);
        reader->chunkX = chunkX;
        reader->chunkY = chunkY;
        reader->cached = true;
    }
    const GridChunk *chunk = reader->chunk;
    if (chunk == NULL)
        return reader->grid->defaultCost;
    return chunk->cells == NULL ? chunk->uniform : chunk->cells[LocalIndex(x, y)];
}

static bool Inside(const LaiueNavRect *rect, int64_t x, int64_t y)
{
    return x >= rect->x && y >= rect->y && (uint64_t)x - (uint64_t)rect->x < rect->width &&
           (uint64_t)y - (uint64_t)rect->y < rect->height;
}

static uint32_t AreaIndex(const LaiueNavRect *rect, int64_t x, int64_t y)
{
    return (uint32_t)(y - rect->y) * rect->width + (uint32_t)(x - rect->x);
}

/* Обе клетки в bounds, поэтому прямые соседи диагонали тоже внутри.
 * Возвращает стоимость шага или 0, если вход или угол закрыт. */
static uint64_t StepCost(CellReader *reader, int64_t x, int64_t y, int64_t nextX, int64_t nextY,
                         uint32_t direction, uint8_t enteringCost)
{
    if (enteringCost == LAIUE_NAV_CELL_BLOCKED)
        return 0u;
    if ((direction & 1u) != 0u)
    {
        if (ReadCell(reader, nextX, y) == LAIUE_NAV_CELL_BLOCKED ||
            ReadCell(reader, x, nextY) == LAIUE_NAV_CELL_BLOCKED)
            return 0u;
        return (uint64_t)LAIUE_NAV_GRID_DIAGONAL_STEP * enteringCost;
    }
    return (uint64_t)LAIUE_NAV_GRID_STRAIGHT_STEP * enteringCost;
}

static uint64_t Distance(int64_t from, int64_t to)
{
    return from >= to ? (uint64_t)from - (uint64_t)to : (uint64_t)to - (uint64_t)from;
}

static uint64_t Octile(int64_t fromX, int64_t fromY, int64_t toX, int64_t toY)
{
    const uint64_t dx = Distance(fromX, toX);
    const uint64_t dy = Distance(fromY, toY);
    const uint64_t larger = dx > dy ? dx : dy;
    const uint64_t smaller = dx > dy ? dy : dx;
    return LAIUE_NAV_GRID_STRAIGHT_STEP * larger +
           (LAIUE_NAV_GRID_DIAGONAL_STEP - LAIUE_NAV_GRID_STRAIGHT_STEP) * smaller;
}

static void SetGridResult(LaiueNavPathResult *result, LaiueNavPathStatus pathStatus,
                          LaiueNavStatus status, uint32_t count, uint32_t expansions, uint64_t cost)
{
    if (result == NULL || result->structSize < sizeof(*result))
        return;
    result->pathStatus = pathStatus;
    result->status = status;
    result->count = count;
    result->expansions = expansions;
    result->cost = cost;
}

static bool ResolveBounds(const LaiueNavGridPathRequest *request, LaiueNavRect *bounds)
{
    if (request->bounds.width != 0u && request->bounds.height != 0u)
    {
        *bounds = request->bounds;
    }
    else
    {
        const int64_t margin = (int64_t)request->margin;
        const int64_t minimumX =
            request->start.x < request->goal.x ? request->start.x : request->goal.x;
        const int64_t minimumY =
            request->start.y < request->goal.y ? request->start.y : request->goal.y;
        const int64_t maximumX =
            request->start.x > request->goal.x ? request->start.x : request->goal.x;
        const int64_t maximumY =
            request->start.y > request->goal.y ? request->start.y : request->goal.y;
        if (minimumX < INT64_MIN + margin || minimumY < INT64_MIN + margin ||
            maximumX > INT64_MAX - margin - 1 || maximumY > INT64_MAX - margin - 1)
            return false;
        const uint64_t spanX = (uint64_t)maximumX - (uint64_t)minimumX;
        const uint64_t spanY = (uint64_t)maximumY - (uint64_t)minimumY;
        const uint64_t padding = 1u + 2u * (uint64_t)margin;
        if (padding > UINT32_MAX || spanX > UINT32_MAX - padding || spanY > UINT32_MAX - padding)
            return false;
        bounds->x = minimumX - margin;
        bounds->y = minimumY - margin;
        bounds->width = (uint32_t)(spanX + padding);
        bounds->height = (uint32_t)(spanY + padding);
    }
    return (uint64_t)bounds->width * bounds->height <= LAIUE_NAV_GRID_MAXIMUM_AREA &&
           bounds->x <= INT64_MAX - (int64_t)bounds->width &&
           bounds->y <= INT64_MAX - (int64_t)bounds->height;
}

void LaiueNavGridFindPath(const LaiueNavGrid *grid, LaiueNavQuery *query,
                          const LaiueNavGridPathRequest *request, LaiueNavCell *cells,
                          uint32_t capacity, LaiueNavPathResult *outResult)
{
    LaiueNavRect bounds;
    if (grid == NULL || query == NULL || request == NULL ||
        request->structSize < sizeof(*request) || (cells == NULL && capacity != 0u) ||
        !ResolveBounds(request, &bounds))
    {
        SetGridResult(outResult, LAIUE_NAV_PATH_ERROR, LAIUE_NAV_INVALID_ARGUMENT, 0u, 0u, 0u);
        return;
    }
    query->kind = NAV_SEARCH_GRID;
    query->graph = NULL;
    query->state = LAIUE_NAV_PATH_NO_PATH;
    CellReader reader = {grid, NULL, 0, 0, false};
    if (!Inside(&bounds, request->start.x, request->start.y) ||
        !Inside(&bounds, request->goal.x, request->goal.y) ||
        ReadCell(&reader, request->start.x, request->start.y) == LAIUE_NAV_CELL_BLOCKED ||
        ReadCell(&reader, request->goal.x, request->goal.y) == LAIUE_NAV_CELL_BLOCKED)
    {
        SetGridResult(outResult, LAIUE_NAV_PATH_NO_PATH, LAIUE_NAV_OK, 0u, 0u, 0u);
        return;
    }
    const uint32_t start = AreaIndex(&bounds, request->start.x, request->start.y);
    const uint32_t goal = AreaIndex(&bounds, request->goal.x, request->goal.y);
    if (!NavQueryReset(query, start == goal ? 0u : bounds.width * bounds.height))
    {
        SetGridResult(outResult, LAIUE_NAV_PATH_ERROR, LAIUE_NAV_OUT_OF_MEMORY, 0u, 0u, 0u);
        return;
    }
    if (start == goal)
    {
        query->state = LAIUE_NAV_PATH_FOUND;
        query->expansions = 1u;
        if (capacity != 0u)
            cells[0] = request->start;
        SetGridResult(outResult, capacity ? LAIUE_NAV_PATH_FOUND : LAIUE_NAV_PATH_BUFFER_TOO_SMALL,
                      LAIUE_NAV_OK, 1u, query->expansions, 0u);
        return;
    }
    NavQuerySet(query, start, 0u, NAV_NONE);
    LaiueNavPathStatus state = LAIUE_NAV_PATH_NO_PATH;
    if (!NavHeapPush(query,
                     Octile(request->start.x, request->start.y, request->goal.x, request->goal.y),
                     0u, start))
    {
        SetGridResult(outResult, LAIUE_NAV_PATH_ERROR, LAIUE_NAV_OUT_OF_MEMORY, 0u, 0u, 0u);
        return;
    }
    while (query->heapCount != 0u)
    {
        if (request->maxExpansions != 0u && query->expansions >= request->maxExpansions)
        {
            state = LAIUE_NAV_PATH_IN_PROGRESS;
            break;
        }
        const NavHeapEntry top = NavHeapPop(query);
        if (NavQueryClosed(query, top.node) || top.g != query->nodes[top.node].g)
            continue;
        if (request->maxCost != 0u && top.f > request->maxCost)
            break;
        NavQueryClose(query, top.node);
        ++query->expansions;
        if (top.node == goal)
        {
            state = LAIUE_NAV_PATH_FOUND;
            query->foundCost = top.g;
            break;
        }
        const uint32_t localX = top.node % bounds.width;
        const uint32_t localY = top.node / bounds.width;
        const int64_t x = bounds.x + (int64_t)localX;
        const int64_t y = bounds.y + (int64_t)localY;
        for (uint32_t direction = 0u; direction < 8u; ++direction)
        {
            /* Сначала проверяем соседа в локальных координатах. Шаг влево
             * от нуля даёт UINT32_MAX и потому оказывается вне окна. */
            const uint32_t nextLocalX = localX + (uint32_t)directionX[direction];
            const uint32_t nextLocalY = localY + (uint32_t)directionY[direction];
            if (nextLocalX >= bounds.width || nextLocalY >= bounds.height)
                continue;
            const uint32_t next = nextLocalY * bounds.width + nextLocalX;
            if (NavQueryClosed(query, next))
                continue;
            const int64_t nextX = bounds.x + (int64_t)nextLocalX;
            const int64_t nextY = bounds.y + (int64_t)nextLocalY;
            const uint64_t step =
                StepCost(&reader, x, y, nextX, nextY, direction, ReadCell(&reader, nextX, nextY));
            if (step == 0u)
                continue;
            const uint64_t g = top.g + step;
            if (NavQueryVisited(query, next) && query->nodes[next].g <= g)
                continue;
            NavQuerySet(query, next, g, top.node);
            if (!NavHeapPush(query, g + Octile(nextX, nextY, request->goal.x, request->goal.y), g,
                             next))
            {
                SetGridResult(outResult, LAIUE_NAV_PATH_ERROR, LAIUE_NAV_OUT_OF_MEMORY, 0u,
                              query->expansions, 0u);
                return;
            }
        }
    }
    query->state = state;
    if (state != LAIUE_NAV_PATH_FOUND)
    {
        SetGridResult(outResult, state, LAIUE_NAV_OK, 0u, query->expansions, 0u);
        return;
    }
    uint32_t count = 1u;
    for (uint32_t node = goal; node != start; node = query->nodes[node].parent)
        ++count;
    if (count > capacity)
    {
        SetGridResult(outResult, LAIUE_NAV_PATH_BUFFER_TOO_SMALL, LAIUE_NAV_OK, count,
                      query->expansions, query->foundCost);
        return;
    }
    uint32_t position = count;
    for (uint32_t node = goal;; node = query->nodes[node].parent)
    {
        cells[--position].x = bounds.x + (int64_t)(node % bounds.width);
        cells[position].y = bounds.y + (int64_t)(node / bounds.width);
        if (node == start)
            break;
    }
    SetGridResult(outResult, LAIUE_NAV_PATH_FOUND, LAIUE_NAV_OK, count, query->expansions,
                  query->foundCost);
}

/* Прямая из from в to проходит только по клеткам со стоимостью от 1 до
 * limit. Проход точно через угол проверяет обе клетки у угла. */
static bool LineOfSight(CellReader *reader, LaiueNavCell from, LaiueNavCell visible,
                        LaiueNavCell to, uint8_t limit)
{
    const int64_t stepX = to.x >= from.x ? 1 : -1;
    const int64_t stepY = to.y >= from.y ? 1 : -1;
    const uint64_t spanX = Distance(from.x, to.x);
    const uint64_t spanY = Distance(from.y, to.y);
    if (spanX > (UINT64_C(1) << 30) || spanY > (UINT64_C(1) << 30))
        return false;
    int64_t x = from.x;
    int64_t y = from.y;
    /* До visible путь проверен с тем же или меньшим лимитом. На том же
     * луче можно продолжить обход от её центра. Обе длины не больше 2^30. */
    const uint64_t prefixX = (uint64_t)((visible.x - from.x) * stepX);
    const uint64_t prefixY = (uint64_t)((visible.y - from.y) * stepY);
    if (prefixX <= spanX && prefixY <= spanY && prefixX * spanY == prefixY * spanX)
    {
        x = visible.x;
        y = visible.y;
    }
    /* В центре клетки на луче разность до следующих границ такая же,
     * как в начале. Каждый шаг сдвигает только пересечённые границы. */
    int64_t decision = (int64_t)spanY - (int64_t)spanX;
    while (x != to.x || y != to.y)
    {
        if (decision == 0)
        {
            const uint8_t sideA = ReadCell(reader, x + stepX, y);
            const uint8_t sideB = ReadCell(reader, x, y + stepY);
            if (sideA == LAIUE_NAV_CELL_BLOCKED || sideA > limit ||
                sideB == LAIUE_NAV_CELL_BLOCKED || sideB > limit)
                return false;
            x += stepX;
            y += stepY;
            decision += 2 * ((int64_t)spanY - (int64_t)spanX);
        }
        else if (decision < 0)
        {
            x += stepX;
            decision += 2 * (int64_t)spanY;
        }
        else
        {
            y += stepY;
            decision -= 2 * (int64_t)spanX;
        }
        const uint8_t cost = ReadCell(reader, x, y);
        if (cost == LAIUE_NAV_CELL_BLOCKED || cost > limit)
            return false;
    }
    return true;
}

uint32_t LaiueNavGridSmoothPath(const LaiueNavGrid *grid, LaiueNavCell *cells, uint32_t count)
{
    if (grid == NULL || cells == NULL || count <= 2u)
        return cells == NULL ? 0u : count;
    CellReader reader = {grid, NULL, 0, 0, false};
    uint32_t output = 1u;
    uint32_t anchor = 0u;
    while (anchor < count - 1u)
    {
        uint32_t reach = anchor + 1u;
        LaiueNavCell visible = cells[anchor];
        uint8_t limit = ReadCell(&reader, cells[reach].x, cells[reach].y);
        for (uint32_t candidate = anchor + 2u; candidate < count; ++candidate)
        {
            const uint8_t end = ReadCell(&reader, cells[candidate].x, cells[candidate].y);
            const uint8_t combined = end > limit ? end : limit;
            if (!LineOfSight(&reader, cells[anchor], visible, cells[candidate], combined))
                break;
            visible = cells[candidate];
            reach = candidate;
            limit = combined;
        }
        cells[output++] = cells[reach];
        anchor = reach;
    }
    return output;
}

/* Округление вверх сохраняет неравенство треугольника. Любая достижимая
 * клетка доступна и соседними шагами, поэтому даже 4095 диагоналей плюс
 * один отрезок через всю карту укладываются в uint32_t. */
static uint64_t SightSquared(uint64_t dx, uint64_t dy)
{
    return (dx * dx + dy * dy) * LAIUE_NAV_SIGHT_SCALE * LAIUE_NAV_SIGHT_SCALE;
}

static uint32_t SightDistance(uint64_t squared)
{
    return (uint32_t)NavIntegerSqrt(squared - 1u) + 1u;
}

static void SightDirect(LaiueNavSightNode *nodes, uint32_t width, uint32_t root, uint32_t index)
{
    const uint64_t dx = Distance(root % width, index % width);
    const uint64_t dy = Distance(root / width, index / width);
    nodes[index] = (LaiueNavSightNode){SightDistance(SightSquared(dx, dy)), root};
}

/* Оба конца и все пересечения внутри снимка. Та же проверка углов, что
 * в LineOfSight, но по локальным смещениям без повторного поиска чанков. */
static bool SightClear(const uint16_t *steps, uint32_t from, uint32_t to, int32_t sx, int32_t sy,
                       int32_t dx, int32_t dy)
{
    /* Между соседними границами по длинной оси пересекается не более
     * одной границы по короткой. Последний шаг всегда по длинной оси. */
    if (dy > dx)
    {
        const int32_t span = dx, step = sx;
        dx = dy;
        dy = span;
        sx = sy;
        sy = step;
    }
    int32_t decision = dy - dx;
    int32_t index = (int32_t)from;
    /* Reflection through the midpoint maps each visited cell to
     * sum - index. For an odd span the two walks overlap at the
     * central crossing, including both side cells at a corner. */
    const int32_t sum = (int32_t)(from + to);
    for (int32_t i = 0; i < (dx + 1) / 2; ++i)
    {
        if (decision >= 0)
        {
            if (!decision && (!steps[index + sx] || !steps[sum - index - sx]))
                return false;
            index += sy;
            if (!steps[index] || !steps[sum - index])
                return false;
            decision -= 2 * dx;
        }
        index += sx;
        decision += 2 * dy;
        if (!steps[index] || !steps[sum - index])
            return false;
    }
    return true;
}

/* A search window can straddle chunk boundaries, including at negative
 * coordinates. Split by local extents to avoid rounding world bounds up. */
static uint32_t ChunkSpan(int64_t start, uint32_t left)
{
    const uint32_t span = CHUNK_SIDE - ((uint32_t)start & CHUNK_MASK);
    return left < span ? left : span;
}

/* Fill either the packed mask for corner search or the flood's step
 * buffer. With no chunks and a known open cell the whole grid is open. */
static bool CollectWalls(const LaiueNavGrid *grid, const LaiueNavRect *bounds, NavWalls *walls,
                         uint16_t *steps)
{
    if (!grid->count)
        return false;
    if (steps)
        memset(steps, 0xff, (size_t)bounds->width * bounds->height * sizeof(*steps));
    bool any = false;
    for (uint32_t y = 0u; y < bounds->height;)
    {
        const int64_t top = bounds->y + y;
        const uint32_t rows = ChunkSpan(top, bounds->height - y);
        for (uint32_t x = 0u; x < bounds->width;)
        {
            const int64_t left = bounds->x + x;
            const uint32_t columns = ChunkSpan(left, bounds->width - x);
            const GridChunk *chunk = FindChunk(grid, FloorChunk(left), FloorChunk(top));
            const uint8_t *cells = chunk ? chunk->cells : NULL;
            const uint8_t uniform = chunk ? chunk->uniform : grid->defaultCost;
            if (cells || !uniform)
            {
                const uint32_t offset = LocalIndex(left, top);
                for (uint32_t row = 0u; row < rows; ++row)
                {
                    const uint32_t first = (y + row) * bounds->width + x;
                    for (uint32_t col = 0u; col < columns; ++col)
                        if (!cells || !cells[offset + row * CHUNK_SIDE + col])
                        {
                            const uint32_t i = first + col;
                            if (steps)
                                steps[i] = 0u;
                            else
                                walls->bits[i / 64u] |= UINT64_C(1) << (i % 64u);
                            any = true;
                        }
                }
            }
            x += columns;
        }
        y += rows;
    }
    return any;
}

static inline void SightVisit(uint16_t *steps, uint16_t *pending, uint32_t *count, uint32_t index,
                              uint16_t level)
{
    if (steps[index] == UINT16_MAX)
    {
        steps[index] = level;
        pending[(*count)++] = (uint16_t)index;
    }
}

static inline void SightSelect(uint32_t cost, uint32_t index, uint32_t *best, uint32_t *slot)
{
    if (cost < *best)
    {
        *best = cost;
        *slot = index;
    }
}

static void BuildSightTree(const LaiueNavGrid *grid, const LaiueNavRect *bounds,
                           LaiueNavCell origin, LaiueNavSightNode *nodes, uint32_t area,
                           uint16_t *steps)
{
    /* Шаги по четырём сторонам дают нижнюю оценку для проверки
     * видимости. Любой видимый отрезок допускает ровно |dx| + |dy|
     * таких шагов, в том числе у углов. Отдельные острова пропускаем. */
    const uint32_t root = AreaIndex(bounds, origin.x, origin.y);
    uint16_t *pending = steps + area;
    if (!CollectWalls(grid, bounds, NULL, steps))
    {
        nodes[root] = (LaiueNavSightNode){0u, root};
        for (uint32_t i = 0; i < area; ++i)
            if (i != root)
                SightDirect(nodes, bounds->width, root, i);
        return;
    }

    memset(nodes, 0xff, (size_t)area * sizeof(*nodes));
    nodes[root] = (LaiueNavSightNode){0u, root};
    steps[root] = 1u; /* Ноль остаётся только у стен. */
    pending[0] = (uint16_t)root;
    uint32_t left = bounds->width, right = 0u, top = bounds->height, bottom = 0u;
    uint32_t count = 1u;
    for (uint32_t i = 0; i < count; ++i)
    {
        const uint32_t index = pending[i];
        const uint32_t x = index % bounds->width, y = index / bounds->width;
        if (x < left)
            left = x;
        if (x > right)
            right = x;
        if (y < top)
            top = y;
        if (y > bottom)
            bottom = y;
        /* Preserve the east, south, west, north order of equal paths. */
        const uint16_t level = (uint16_t)(steps[index] + 1u);
        if (x + 1u < bounds->width)
            SightVisit(steps, pending, &count, index + 1u, level);
        if (index + bounds->width < area)
            SightVisit(steps, pending, &count, index + bounds->width, level);
        if (x)
            SightVisit(steps, pending, &count, index - 1u, level);
        if (index >= bounds->width)
            SightVisit(steps, pending, &count, index - bounds->width, level);
    }

    /* Если достижимая область заполняет свой прямоугольник, видны
     * сразу все её клетки. Это охватывает и улицы шириной в клетку. */
    if ((right - left + 1u) * (bottom - top + 1u) == count)
    {
        for (uint32_t i = 1u; i < count; ++i)
        {
            const uint32_t index = pending[i];
            SightDirect(nodes, bounds->width, root, index);
        }
        return;
    }

    /* Four-neighbour paths give an upper bound as well. Allow the
     * equality case by one Q16 unit. An unrelaxed bound can never win
     * selection. The first pending cell on its flood path has already
     * been reached with cost at most the length of that path. */
    for (uint32_t i = 1u; i < count; ++i)
    {
        const uint32_t index = pending[i];
        nodes[index].cost = (steps[index] - 1u) * LAIUE_NAV_SIGHT_SCALE + 1u;
    }

    /* Дейкстра по видимым центрам без хранения графа. */
    /* index < 4096. Ошибка округления вверх меньше 4096 / 2^24,
     * а шаг между соседними дробями не меньше 1 / 4096. Частное
     * получается точным без деления для каждой пары клеток. */
    _Static_assert(LAIUE_NAV_SIGHT_MAXIMUM_AREA <= 4096u,
                   "sight index exceeds reciprocal precision");
    const uint32_t reciprocal = ((1u << 24) + bounds->width - 1u) / bounds->width;
    uint32_t current = root, active = 1u;
    pending[0] = pending[--count];
    /* После обработки корня прямые пути уже окончательны. Остаётся
     * учитывать только клетки, для которых нужны промежуточные точки. */
    uint32_t indirect = count;
    while (count)
    {
        const LaiueNavSightNode base = nodes[current];
        /* Самая дальняя клетка по числу прямых шагов лежит в углу.
         * За этой границей можно пропустить и перевод индекса в координаты. */
        const uint32_t x = current % bounds->width, y = current / bounds->width;
        const uint32_t range = (x - left > right - x ? x - left : right - x) +
                               (y - top > bottom - y ? y - top : bottom - y);
        const uint32_t level = steps[current];
        uint32_t best = UINT32_MAX, slot = 0u;
        /* В хвосте сохраняется порядок обхода в ширину. Перестановки при
         * удалении затрагивают только активную часть. Для клеток в хвосте
         * пока известна лишь верхняя граница, предка у них ещё нет. */
        if (active > count)
            active = count;
        while (active < count && steps[pending[active]] <= level + range)
            ++active;
        for (uint32_t i = 0; i < active; ++i)
        {
            LaiueNavSightNode *next = &nodes[pending[i]];
            /* Напрямую от корня или общего предка уже не длиннее
             * пути через current. Оставляем выбор минимума на коротком
             * пути без чтения steps для уже видимых клеток. */
            if (next->parent == root || next->parent == base.parent)
            {
                SightSelect(next->cost, i, &best, &slot);
                continue;
            }
            if (next->cost > base.cost && Distance(level, steps[pending[i]]) <= range)
            {
                const uint32_t row = (uint32_t)(((uint64_t)pending[i] * reciprocal) >> 24);
                const int32_t dx = (int32_t)(pending[i] - row * bounds->width) - (int32_t)x;
                const int32_t dy = (int32_t)row - (int32_t)y;
                const int32_t ax = dx >= 0 ? dx : -dx;
                const int32_t ay = dy >= 0 ? dy : -dy;
                if (Distance(level, steps[pending[i]]) <= (uint32_t)(ax + ay))
                {
                    /* Округление вверх. Только строго более короткий путь
                     * меняет родителя, равные варианты сохраняют порядок. */
                    const uint64_t limit = next->cost - base.cost - 1u;
                    const uint64_t squared = SightSquared((uint32_t)ax, (uint32_t)ay);
                    const int32_t width = (int32_t)bounds->width;
                    if (squared <= limit * limit &&
                        SightClear(steps, current, pending[i], dx >= 0 ? 1 : -1,
                                   dy >= 0 ? width : -width, ax, ay))
                    {
                        *next = (LaiueNavSightNode){base.cost + SightDistance(squared), current};
                        if (current == root)
                            --indirect;
                    }
                }
            }
            SightSelect(next->cost, i, &best, &slot);
        }
        if (!indirect || best == UINT32_MAX)
            break;
        current = pending[slot];
        if (nodes[current].parent != root)
            --indirect;
        pending[slot] = pending[--count];
    }
}

/* Keep the 2 KiB scratch space out of callers' stack frames. With LTCG
 * multiple inlined builds can exceed the no-CRT Windows stack probe limit. */
#if defined(_MSC_VER)
__declspec(noinline)
#endif
LaiueNavStatus LaiueNavGridBuildSightTree(const LaiueNavGrid *grid, const LaiueNavRect *bounds,
                                          LaiueNavCell origin, LaiueNavSightNode *nodes,
                                          uint32_t capacity)
{
    if (!grid || !bounds || !nodes || !Inside(bounds, origin.x, origin.y) ||
        bounds->x > INT64_MAX - (int64_t)bounds->width ||
        bounds->y > INT64_MAX - (int64_t)bounds->height)
        return LAIUE_NAV_INVALID_ARGUMENT;
    if ((uint64_t)bounds->width * bounds->height > LAIUE_NAV_SIGHT_MAXIMUM_AREA)
        return LAIUE_NAV_LIMIT_REACHED;
    const uint32_t area = bounds->width * bounds->height;
    CellReader reader = {grid, NULL, 0, 0, false};
    if (capacity < area || !ReadCell(&reader, origin.x, origin.y))
        return LAIUE_NAV_INVALID_ARGUMENT;

    uint16_t local[1024];
    uint16_t *steps = area <= 512u ? local : PlatformAllocate(sizeof(*steps) * 2u * area, false);
    if (!steps)
        return LAIUE_NAV_OUT_OF_MEMORY;
    BuildSightTree(grid, bounds, origin, nodes, area, steps);
    if (steps != local)
        PlatformFree(steps);
    return LAIUE_NAV_OK;
}

/* ---- Поле потока ------------------------------------------------------------- */

LaiueNavStatus LaiueNavFlowFieldCreate(LaiueNavFlowField **outField)
{
    if (outField == NULL)
        return LAIUE_NAV_INVALID_ARGUMENT;
    *outField = PlatformAllocate(sizeof(LaiueNavFlowField), true);
    return *outField == NULL ? LAIUE_NAV_OUT_OF_MEMORY : LAIUE_NAV_OK;
}

void LaiueNavFlowFieldDestroy(LaiueNavFlowField *field)
{
    if (field == NULL)
        return;
    PlatformFree(field->query.nodes);
    PlatformFree(field->query.heap);
    PlatformFree(field->directions);
    PlatformFree(field);
}

static bool PrepareFlowField(LaiueNavFlowField *field, const LaiueNavRect *bounds)
{
    const uint32_t area = bounds->width * bounds->height;
    if (!NavQueryReset(&field->query, area))
        return false;
    if (area > field->directionCapacity)
    {
        uint8_t *directions = PlatformAllocate(area, false);
        if (directions == NULL)
            return false;
        PlatformFree(field->directions);
        field->directions = directions;
        field->directionCapacity = area;
    }
    memset(field->directions, LAIUE_NAV_FLOW_NONE, area);
    field->bounds = *bounds;
    return true;
}

LaiueNavStatus LaiueNavFlowFieldBuild(LaiueNavFlowField *field, const LaiueNavGrid *grid,
                                      const LaiueNavRect *bounds, const LaiueNavCell *goals,
                                      uint32_t goalCount)
{
    if (field == NULL || grid == NULL || bounds == NULL || (goals == NULL && goalCount != 0u) ||
        bounds->width == 0u || bounds->height == 0u ||
        (uint64_t)bounds->width * bounds->height > LAIUE_NAV_GRID_MAXIMUM_AREA ||
        bounds->x > INT64_MAX - (int64_t)bounds->width ||
        bounds->y > INT64_MAX - (int64_t)bounds->height)
        return LAIUE_NAV_INVALID_ARGUMENT;
    field->built = false;
    LaiueNavQuery *query = NULL;
    CellReader reader = {grid, NULL, 0, 0, false};
    for (uint32_t index = 0u; index < goalCount; ++index)
    {
        const LaiueNavCell goal = goals[index];
        if (!Inside(bounds, goal.x, goal.y) ||
            ReadCell(&reader, goal.x, goal.y) == LAIUE_NAV_CELL_BLOCKED)
            continue;
        /* Пустое поле не требует памяти под окно и не выдаёт старых направлений. */
        if (query == NULL)
        {
            if (!PrepareFlowField(field, bounds))
                return LAIUE_NAV_OUT_OF_MEMORY;
            query = &field->query;
        }
        const uint32_t node = AreaIndex(bounds, goal.x, goal.y);
        if (NavQueryVisited(query, node))
            continue;
        NavQuerySet(query, node, 0u, NAV_NONE);
        if (!NavHeapPush(query, 0u, 0u, node))
            return LAIUE_NAV_OUT_OF_MEMORY;
    }
    if (query == NULL)
        return LAIUE_NAV_OK;
    /* Дейкстра от целей назад: шаг v → u стоит как вход агента в u,
     * поэтому стоимость клетки совпадает с прямым поиском из неё. */
    while (query->heapCount != 0u)
    {
        const NavHeapEntry top = NavHeapPop(query);
        if (NavQueryClosed(query, top.node) || top.g != query->nodes[top.node].g)
            continue;
        NavQueryClose(query, top.node);
        const uint32_t localX = top.node % bounds->width;
        const uint32_t localY = top.node / bounds->width;
        const int64_t x = bounds->x + (int64_t)localX;
        const int64_t y = bounds->y + (int64_t)localY;
        const uint8_t enteringCost = ReadCell(&reader, x, y);
        for (uint32_t direction = 0u; direction < 8u; ++direction)
        {
            const uint32_t fromLocalX = localX + (uint32_t)directionX[direction];
            const uint32_t fromLocalY = localY + (uint32_t)directionY[direction];
            if (fromLocalX >= bounds->width || fromLocalY >= bounds->height)
                continue;
            const uint32_t from = fromLocalY * bounds->width + fromLocalX;
            if (NavQueryClosed(query, from))
                continue;
            const int64_t fromX = bounds->x + (int64_t)fromLocalX;
            const int64_t fromY = bounds->y + (int64_t)fromLocalY;
            if (ReadCell(&reader, fromX, fromY) == LAIUE_NAV_CELL_BLOCKED)
                continue;
            /* Шаг из соседа обратно в текущую клетку — противоположное направление. */
            const uint64_t step = StepCost(&reader, fromX, fromY, x, y, direction, enteringCost);
            if (step == 0u)
                continue;
            const uint64_t g = top.g + step;
            if (NavQueryVisited(query, from) && query->nodes[from].g <= g)
                continue;
            NavQuerySet(query, from, g, top.node);
            field->directions[from] = (uint8_t)((direction + 4u) & 7u);
            if (!NavHeapPush(query, g, g, from))
                return LAIUE_NAV_OUT_OF_MEMORY;
        }
    }
    field->built = true;
    return LAIUE_NAV_OK;
}

uint8_t LaiueNavFlowFieldDirection(const LaiueNavFlowField *field, int64_t x, int64_t y)
{
    if (field == NULL || !field->built || !Inside(&field->bounds, x, y))
        return LAIUE_NAV_FLOW_NONE;
    return field->directions[AreaIndex(&field->bounds, x, y)];
}

uint32_t LaiueNavFlowFieldCost(const LaiueNavFlowField *field, int64_t x, int64_t y)
{
    if (field == NULL || !field->built || !Inside(&field->bounds, x, y))
        return LAIUE_NAV_FLOW_UNREACHABLE;
    const uint32_t index = AreaIndex(&field->bounds, x, y);
    if (!NavQueryVisited(&field->query, index))
        return LAIUE_NAV_FLOW_UNREACHABLE;
    const uint64_t cost = field->query.nodes[index].g;
    return cost >= LAIUE_NAV_FLOW_UNREACHABLE ? LAIUE_NAV_FLOW_UNREACHABLE - 1u : (uint32_t)cost;
}

static LaiueNavPoint256 LocalCenter(const LaiueNavRect *bounds, LaiueNavCell cell)
{
    return (LaiueNavPoint256){(uint32_t)(cell.x - bounds->x) * 256u + 128u,
                              (uint32_t)(cell.y - bounds->y) * 256u + 128u};
}

void LaiueNavGridClearancePath(const LaiueNavGrid *grid, const LaiueNavRect *bounds,
                               LaiueNavCell start, LaiueNavCell goal, uint32_t clearance,
                               LaiueNavPoint256 *points, uint32_t capacity,
                               LaiueNavPathResult *result)
{
    if (!result || result->structSize < sizeof(*result))
        return;
    if (!grid || !bounds || (!points && capacity) || !clearance || clearance >= 128u ||
        !bounds->width || !bounds->height || bounds->x > INT64_MAX - (int64_t)bounds->width ||
        bounds->y > INT64_MAX - (int64_t)bounds->height)
    {
        SetGridResult(result, LAIUE_NAV_PATH_ERROR, LAIUE_NAV_INVALID_ARGUMENT, 0u, 0u, 0u);
        return;
    }
    if ((uint64_t)bounds->width * bounds->height > LAIUE_NAV_SIGHT_MAXIMUM_AREA)
    {
        SetGridResult(result, LAIUE_NAV_PATH_ERROR, LAIUE_NAV_LIMIT_REACHED, 0u, 0u, 0u);
        return;
    }
    SetGridResult(result, LAIUE_NAV_PATH_NO_PATH, LAIUE_NAV_OK, 0u, 0u, 0u);
    CellReader reader = {grid, NULL, 0, 0, false};
    if (!Inside(bounds, start.x, start.y) || !Inside(bounds, goal.x, goal.y) ||
        !ReadCell(&reader, start.x, start.y) || !ReadCell(&reader, goal.x, goal.y))
        return;
    NavWalls walls = {.width = bounds->width, .height = bounds->height};
    const bool any = CollectWalls(grid, bounds, &walls, NULL);
    NavSearchCorners(any ? &walls : NULL, LocalCenter(bounds, start), LocalCenter(bounds, goal),
                     clearance, points, capacity, result);
}
