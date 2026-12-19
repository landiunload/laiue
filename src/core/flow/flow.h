#pragma once

/* Immutable branch table. Node i owns edges [offsets[i],offsets[i+1]).
 * Empty ranges are terminal nodes. The caller owns nodeCount+1 offsets
 * and edgeCount targets. Targets may form cycles. No automatic transitions. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct LaiueFlowV1
{
    uint32_t structSize;
    uint32_t nodeCount;
    const uint32_t *offsets;
    uint32_t edgeCount;
    const uint32_t *targets;
} LaiueFlowV1;

static inline bool LaiueFlowHasStorage(const LaiueFlowV1 *flow)
{
    return flow != NULL && flow->structSize >= sizeof(*flow) && flow->nodeCount != 0u &&
           flow->offsets != NULL && (flow->edgeCount == 0u || flow->targets != NULL);
}

static inline bool LaiueFlowValidate(const LaiueFlowV1 *flow)
{
    if (!LaiueFlowHasStorage(flow) || flow->offsets[0] != 0u ||
        flow->offsets[flow->nodeCount] != flow->edgeCount)
        return false;
    for (uint32_t i = 0u; i < flow->nodeCount; ++i)
        if (flow->offsets[i] > flow->offsets[i + 1u])
            return false;
    for (uint32_t i = 0u; i < flow->edgeCount; ++i)
        if (flow->targets[i] >= flow->nodeCount)
            return false;
    return true;
}

/* Validate once at load time. Local checks also protect each transition.
 * Invalid choices, including steps from a terminal, preserve the cursor. */
static inline bool LaiueFlowStep(const LaiueFlowV1 *flow, uint32_t *cursor, uint32_t choice)
{
    if (!LaiueFlowHasStorage(flow) || cursor == NULL || *cursor >= flow->nodeCount)
        return false;
    const uint32_t first = flow->offsets[*cursor];
    const uint32_t end = flow->offsets[*cursor + 1u];
    if (first >= end || end > flow->edgeCount || choice >= end - first)
        return false;
    const uint32_t target = flow->targets[first + choice];
    if (target >= flow->nodeCount)
        return false;
    *cursor = target;
    return true;
}
