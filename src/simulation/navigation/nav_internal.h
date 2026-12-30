#pragma once

#include "navigation/navigation.h"

#include "platform/system.h"

#define NAV_NONE UINT32_MAX

typedef struct NavNodeRecord
{
    LaiueNavPosition position;
    uint32_t generation;
    uint32_t userData;
    uint32_t firstOut;
    uint32_t firstIn;
    uint32_t alive;
} NavNodeRecord;

typedef struct NavEdgeRecord
{
    uint32_t from;
    uint32_t to;
    uint32_t cost;
    uint32_t modes;
    uint32_t userData;
    uint32_t generation;
    uint32_t nextOut;
    uint32_t nextIn;
    uint32_t alive;
} NavEdgeRecord;

/* Компактное ребро для поиска: исходящие рёбра узла лежат подряд. */
typedef struct NavCsrEdge
{
    uint32_t to;
    uint32_t cost;
    uint32_t modes;
    uint32_t edge;
} NavCsrEdge;

struct LaiueNavGraph
{
    NavNodeRecord *nodes;
    uint32_t nodeSlots;
    uint32_t nodeCapacity;
    uint32_t aliveNodes;
    uint32_t firstFreeNode; /* Удалённые узлы связаны через firstOut. */

    NavEdgeRecord *edges;
    uint32_t edgeSlots;
    uint32_t edgeCapacity;
    uint32_t aliveEdges;
    uint32_t firstFreeEdge; /* Удалённые рёбра связаны через nextOut. */

    NavCsrEdge *csr;
    uint32_t *csrStart; /* nodeSlots + 1 */
    uint32_t *edgeSlot; /* edgeSlots: позиция ребра в csr */
    uint32_t csrNodeSlots;
    bool prepared;

    uint64_t revision;
    uint64_t structureRevision;
};

/* Элемент открытого списка: f по возрастанию, при равенстве — дальше
 * продвинувшийся (больший g), затем меньший индекс узла. */
typedef struct NavHeapEntry
{
    uint64_t f;
    uint64_t g;
    uint32_t node;
    uint32_t next;
} NavHeapEntry;

typedef struct NavBuckets NavBuckets;

typedef enum NavSearchKind
{
    NAV_SEARCH_NONE,
    NAV_SEARCH_GRAPH,
    NAV_SEARCH_GRID,
} NavSearchKind;

/* Всё состояние узла в одной записи: раскрытие соседа трогает одну линию
 * кеша, а не четыре массива. */
typedef struct NavNodeState
{
    uint64_t g;
    uint32_t parent;
    uint32_t stamp; /* currentStamp — открыт, currentStamp + 1 — раскрыт */
} NavNodeState;

struct LaiueNavQuery
{
    NavNodeState *nodes;
    uint32_t capacity;
    uint32_t currentStamp;

    NavHeapEntry *heap;
    uint32_t heapCount;
    uint32_t heapCapacity;
    NavBuckets *buckets;
    bool tryBuckets;
    bool useBuckets;

    NavSearchKind kind;
    LaiueNavPathStatus state;
    LaiueNavStatus failure;
    uint32_t expansions;
    uint64_t foundCost;

    const LaiueNavGraph *graph;
    uint64_t structureRevision;
    uint64_t revision;
    LaiueNavPathRequest request;
    uint32_t startIndex;
    uint32_t goalIndex;
    uint32_t foundCount;
};

/* Готовит память под nodeCount узлов и начинает новый поиск. */
bool NavQueryReset(LaiueNavQuery *query, uint32_t nodeCount);
bool NavHeapPush(LaiueNavQuery *query, uint64_t f, uint64_t g, uint32_t node);
NavHeapEntry NavHeapPop(LaiueNavQuery *query);
bool NavFrontierPush(LaiueNavQuery *query, uint64_t f, uint64_t g, uint32_t node);
NavHeapEntry NavFrontierPop(LaiueNavQuery *query);

static inline bool NavQueryVisited(const LaiueNavQuery *query, uint32_t node)
{
    return query->nodes[node].stamp >= query->currentStamp;
}

static inline bool NavQueryClosed(const LaiueNavQuery *query, uint32_t node)
{
    return query->nodes[node].stamp > query->currentStamp;
}

static inline void NavQueryClose(LaiueNavQuery *query, uint32_t node)
{
    query->nodes[node].stamp = query->currentStamp + 1u;
}

static inline void NavQuerySet(LaiueNavQuery *query, uint32_t node, uint64_t g, uint32_t parent)
{
    NavNodeState *state = &query->nodes[node];
    state->g = g;
    state->parent = parent;
    state->stamp = query->currentStamp;
}

/* Целый квадратный корень с округлением вниз. */
uint64_t NavIntegerSqrt(uint64_t value);

/* One bit per cell in the immutable search window. */
typedef struct NavWalls
{
    uint64_t bits[(LAIUE_NAV_SIGHT_MAXIMUM_AREA + 63u) / 64u];
    uint32_t width, height;
} NavWalls;

/* NULL walls denotes a window with no obstacles. */
void NavSearchCorners(const NavWalls *walls, LaiueNavPoint256 start, LaiueNavPoint256 goal,
                      uint32_t clearance, LaiueNavPoint256 *points, uint32_t capacity,
                      LaiueNavPathResult *result);
