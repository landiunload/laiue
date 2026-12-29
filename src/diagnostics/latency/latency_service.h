#pragma once

#include "latency/latency.h"
#include "mod/module_api.h"

#define LAIUE_LATENCY_SERVICE_NAME "laiue.latency"
#define LAIUE_LATENCY_SERVICE_ABI_VERSION_1 1u

typedef struct LaiueLatencyServiceV1
{
    uint32_t structSize;
    uint32_t abiVersion;
    uint32_t (*init)(LaiueLatencyWindowV1 *, uint64_t *, uint32_t);
    uint32_t (*submit)(LaiueLatencyWindowV1 *, uint64_t);
    uint32_t (*summarize)(const LaiueLatencyWindowV1 *, uint64_t, uint64_t *, uint32_t,
                          LaiueLatencySummaryV1 *);
} LaiueLatencyServiceV1;

LAIUE_LATENCY_API const LaiueModuleApiV1 *LaiueLatencyGetStaticModuleApiV1(void);
LAIUE_LATENCY_API const LaiueLatencyServiceV1 *LaiueLatencyGetStaticServiceV1(void);
