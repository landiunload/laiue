/* Manual CPU benchmark. Each scenario fills and wraps the same window,
 * then repeatedly queries it. Timestamps and output stay outside the loops. */
#include "benchmark_csv.h"
#include "latency/latency.h"
#include "platform/system.h"

static uint64_t input[LAIUE_LATENCY_MAXIMUM_SAMPLES];
static uint64_t storage[LAIUE_LATENCY_MAXIMUM_SAMPLES];
static uint64_t scratch[LAIUE_LATENCY_MAXIMUM_SAMPLES];

static void Measure(const char *scenario, uint32_t count, uint32_t step)
{
    /* Every odd multiplier permutes [0, count) for a power-of-two count.
     * Zero gives a constant workload. */
    for (uint32_t i = 0u; i < count; ++i)
        input[i] = (i * step) & (count - 1u);
    LaiueLatencyWindowV1 window = {.structSize = sizeof(window)};
    LaiueLatencySummaryV1 result = {.structSize = sizeof(result)};
    uint32_t valid = LaiueLatencyInit(&window, storage, count);
    for (uint32_t i = 0u; i < count; ++i)
        valid &= LaiueLatencySubmit(&window, input[i]);
    const uint32_t writes = 1048576u / count;
    const uint32_t reads = 524288u / count;
    const uint64_t start = PlatformMonotonicNanoseconds();
    for (uint32_t pass = 0u; pass < writes; ++pass)
        for (uint32_t i = 0u; i < count; ++i)
            valid &= LaiueLatencySubmit(&window, input[i]);
    const uint64_t mid = PlatformMonotonicNanoseconds();
    for (uint32_t pass = 0u; pass < reads; ++pass)
        valid &= LaiueLatencySummarize(&window, count / 2u, scratch, count, &result);
    const uint64_t end = PlatformMonotonicNanoseconds();

    const uint32_t maximum = step ? count - 1u : 0u;
    if (!valid || result.count != count || result.maximumNanoseconds != maximum ||
        result.overBudget != (step ? count / 2u - 1u : 0u) ||
        result.meanNanoseconds != maximum / 2u || result.p50Nanoseconds != maximum / 2u ||
        result.p90Nanoseconds != (step ? maximum - count / 10u : 0u) ||
        result.p95Nanoseconds != (step ? maximum - count / 20u : 0u) ||
        result.p99Nanoseconds != (step ? maximum - count / 100u : 0u) ||
        result.p999Nanoseconds != (step ? maximum - count / 1000u : 0u))
        LaiueTestRuntimeExit(1);
    LaiueTestRuntimeWrite(scenario);
    BenchmarkColumn(count);
    BenchmarkColumn((uint64_t)writes * count);
    BenchmarkColumn(mid - start);
    BenchmarkColumn(reads);
    BenchmarkColumn(end - mid);
    BenchmarkColumn(result.p50Nanoseconds + result.p95Nanoseconds + result.p99Nanoseconds);
    LaiueTestRuntimeWrite("\n");
}

LAIUE_TEST_ENTRY(LatencyBenchmarkEntryPoint)
{
    LaiueTestRuntimeWrite("scenario,samples,submits,submit_ns,queries,summary_ns,checksum\n");
    for (uint32_t n = 16u; n <= LAIUE_LATENCY_MAXIMUM_SAMPLES; n *= 16u)
    {
        Measure("uniform", n, 0u);
        Measure("rising", n, 1u);
        Measure("permuted", n, 2654435761u);
    }
    LAIUE_TEST_SUCCESS();
}
