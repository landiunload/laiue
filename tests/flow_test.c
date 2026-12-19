#include "flow/flow.h"
#include "test_runtime.h"

LAIUE_TEST_ENTRY(FlowTestEntry)
{
    uint32_t offsets[] = {0u, 2u, 3u, 3u};
    uint32_t targets[] = {1u, 2u, 0u};
    LaiueFlowV1 g = {sizeof(g), 3u, offsets, 3u, targets};
    uint32_t n = 0u;
    if (!LaiueFlowValidate(&g) || LaiueFlowValidate(NULL) || LaiueFlowStep(&g, NULL, 0u) ||
        LaiueFlowStep(&g, &n, UINT32_MAX) || n != 0u || !LaiueFlowStep(&g, &n, 0u) || n != 1u ||
        !LaiueFlowStep(&g, &n, 0u) || n != 0u || !LaiueFlowStep(&g, &n, 1u) || n != 2u ||
        LaiueFlowStep(&g, &n, 0u) || n != 2u)
        LaiueTestRuntimeExit(1);
    n = 0u;
    offsets[1] = UINT32_MAX;
    if (LaiueFlowValidate(&g) || LaiueFlowStep(&g, &n, 1u) || n != 0u)
        LaiueTestRuntimeExit(2);
    offsets[1] = 2u;
    targets[1] = 3u;
    if (LaiueFlowValidate(&g) || LaiueFlowStep(&g, &n, 1u) || n != 0u)
        LaiueTestRuntimeExit(3);
    g.targets = NULL;
    if (LaiueFlowValidate(&g) || LaiueFlowStep(&g, &n, 0u))
        LaiueTestRuntimeExit(4);
    const uint32_t empty[] = {0u, 0u};
    const LaiueFlowV1 terminal = {sizeof(terminal), 1u, empty, 0u, NULL};
    if (!LaiueFlowValidate(&terminal) || LaiueFlowStep(&terminal, &n, 0u) || n != 0u)
        LaiueTestRuntimeExit(5);
    g.targets = targets;
    targets[1] = 2u;
    offsets[2] = 1u;
    n = 1u;
    if (LaiueFlowValidate(&g) || LaiueFlowStep(&g, &n, 0u) || n != 1u)
        LaiueTestRuntimeExit(6);
    offsets[2] = 3u;
    n = g.nodeCount;
    if (LaiueFlowStep(&g, &n, 0u) || n != g.nodeCount)
        LaiueTestRuntimeExit(7);
    g.structSize = sizeof(g) - 1u;
    if (LaiueFlowValidate(&g))
        LaiueTestRuntimeExit(8);
    g.structSize = sizeof(g);
    g.nodeCount = 0u;
    if (LaiueFlowValidate(&g))
        LaiueTestRuntimeExit(9);
    LAIUE_TEST_SUCCESS();
}
