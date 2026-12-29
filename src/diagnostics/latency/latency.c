#include "latency/latency.h"
#include "math/byte_ranges.h"
#include "math/sample_statistics.h"

#include <stdbool.h>
#include <stddef.h>

_Static_assert(LAIUE_LATENCY_MAXIMUM_SAMPLES <= SAMPLE_STATISTICS_LIMIT, "sample window too large");

uint32_t LaiueLatencyInit(LaiueLatencyWindowV1 *window, uint64_t *samples, uint32_t capacity)
{
    if (!window || window->structSize < sizeof(*window) || !samples || capacity == 0u ||
        capacity > LAIUE_LATENCY_MAXIMUM_SAMPLES ||
        ByteRangesOverlap(window, window->structSize, samples, capacity * sizeof(*samples)))
        return 0u;
    *window = (LaiueLatencyWindowV1){
        .structSize = window->structSize,
        .capacity = capacity,
        .samples = samples,
    };
    return 1u;
}

static bool ValidWindow(const LaiueLatencyWindowV1 *window)
{
    return window && window->structSize >= sizeof(*window) && window->samples &&
           window->capacity <= LAIUE_LATENCY_MAXIMUM_SAMPLES && window->next < window->capacity &&
           (window->count == window->capacity || window->count == window->next);
}

uint32_t LaiueLatencySubmit(LaiueLatencyWindowV1 *window, uint64_t nanoseconds)
{
    if (!ValidWindow(window))
        return 0u;
    window->samples[window->next] = nanoseconds;
    if (++window->next == window->capacity)
        window->next = 0u;
    if (window->count < window->capacity)
        ++window->count;
    return 1u;
}

static bool OverlapsWindow(const LaiueLatencyWindowV1 *window, const void *data, size_t bytes)
{
    return ByteRangesOverlap(data, bytes, window, window->structSize) ||
           ByteRangesOverlap(data, bytes, window->samples, window->capacity * sizeof(uint64_t));
}

uint32_t LaiueLatencySummarize(const LaiueLatencyWindowV1 *window, uint64_t budgetNanoseconds,
                               uint64_t *scratch, uint32_t scratchCapacity,
                               LaiueLatencySummaryV1 *out)
{
    if (!ValidWindow(window) || !out || out->structSize < sizeof(*out) ||
        OverlapsWindow(window, out, out->structSize))
        return 0u;
    const uint32_t count = window->count;
    const size_t bytes = count * sizeof(*scratch);
    if (count && (!scratch || scratchCapacity < count || OverlapsWindow(window, scratch, bytes) ||
                  ByteRangesOverlap(scratch, bytes, out, out->structSize)))
        return 0u;

    LaiueLatencySummaryV1 result = {.structSize = out->structSize, .count = count};
    if (count != 0u)
    {
        const uint64_t limit = budgetNanoseconds ? budgetNanoseconds : UINT64_MAX;
        uint64_t sum = 0u;
        uint64_t maximum = 0u;
        for (uint32_t i = 0u; i < count; ++i)
        {
            const uint64_t sample = window->samples[i];
            scratch[i] = sample;
            sum += sample;
            if (sample > limit)
                ++result.overBudget;
            if (sample > maximum)
                maximum = sample;
        }
        result.meanNanoseconds = SampleMean(scratch, count, sum, maximum);
        result.maximumNanoseconds = maximum;
        uint32_t first = 0u;
        result.p50Nanoseconds = SamplePercentile(scratch, count, 500u, &first, maximum);
        result.p90Nanoseconds = SamplePercentile(scratch, count, 900u, &first, maximum);
        result.p95Nanoseconds = SamplePercentile(scratch, count, 950u, &first, maximum);
        result.p99Nanoseconds = SamplePercentile(scratch, count, 990u, &first, maximum);
        result.p999Nanoseconds = SamplePercentile(scratch, count, 999u, &first, maximum);
    }
    *out = result;
    return 1u;
}
