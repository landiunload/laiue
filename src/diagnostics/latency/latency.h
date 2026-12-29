#pragma once

#include "api.h"
#include <stdint.h>

#define LAIUE_LATENCY_MAXIMUM_SAMPLES 65536u

/* Single owner. Set structSize before init and leave the fields untouched
 * afterwards. Storage is borrowed until reinitialization or last use. */
typedef struct LaiueLatencyWindowV1
{
    uint32_t structSize;
    uint32_t capacity;
    uint32_t count;
    uint32_t next;
    uint64_t *samples;
} LaiueLatencyWindowV1;

typedef struct LaiueLatencySummaryV1
{
    uint32_t structSize;
    uint32_t count;
    uint32_t overBudget;
    uint64_t meanNanoseconds;
    uint64_t p50Nanoseconds;
    uint64_t p90Nanoseconds;
    uint64_t p95Nanoseconds;
    uint64_t p99Nanoseconds;
    uint64_t p999Nanoseconds;
    uint64_t maximumNanoseconds;
} LaiueLatencySummaryV1;

/* Return 1 on success, 0 on invalid arguments without writing any output.
 * Init also resets an existing window. Submit replaces the oldest sample
 * when full. Capacity is 1..LAIUE_LATENCY_MAXIMUM_SAMPLES. */
LAIUE_LATENCY_API uint32_t LaiueLatencyInit(LaiueLatencyWindowV1 *window, uint64_t *samples,
                                            uint32_t capacity);
LAIUE_LATENCY_API uint32_t LaiueLatencySubmit(LaiueLatencyWindowV1 *window, uint64_t nanoseconds);

/* Set out->structSize. Supply count scratch elements (NULL allowed when
 * empty). Window, full sample storage, used scratch and output must be
 * disjoint. The mean rounds down. Percentiles use nearest rank. A positive
 * budget counts samples strictly above it. Empty windows return zeros. */
LAIUE_LATENCY_API uint32_t LaiueLatencySummarize(const LaiueLatencyWindowV1 *window,
                                                 uint64_t budgetNanoseconds, uint64_t *scratch,
                                                 uint32_t scratchCapacity,
                                                 LaiueLatencySummaryV1 *out);
