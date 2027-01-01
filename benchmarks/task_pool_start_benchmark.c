/* Pool lifetime includes worker startup and joins. Dispatch reuses one
 * caller-only pool, with one counter update per range and no worker wakes. */
#include "benchmark_csv.h"
#include "platform/system.h"
#include "task/task_pool.h"

#include <string.h>

static void Report(const char *scenario, uint32_t threads, uint32_t iterations, uint64_t elapsed,
                   uint64_t checksum)
{
    LaiueTestRuntimeWrite(scenario);
    BenchmarkColumn(threads);
    BenchmarkColumn(iterations);
    BenchmarkColumn(elapsed);
    BenchmarkColumn(checksum);
    LaiueTestRuntimeWrite("\n");
}

static LaiueTaskPool *OpenPool(uint32_t threads, LaiueTaskExecutor *executor)
{
    LaiueTaskPool *pool = LaiueTaskPoolCreate(threads);
    *executor = (LaiueTaskExecutor){.structSize = sizeof(*executor)};
    if (!pool || !LaiueTaskPoolGetExecutor(pool, executor) || !executor->context ||
        !executor->run || executor->structSize != sizeof(*executor))
    {
        LaiueTaskPoolDestroy(pool);
        LaiueTestRuntimeExit(1);
    }
    return pool;
}

static void Lifetime(uint32_t threads, uint32_t iterations)
{
    LaiueTaskExecutor executor;
    LaiueTaskPoolDestroy(OpenPool(threads, &executor));
    uint64_t checksum = 0u;
    const uint64_t start = PlatformMonotonicNanoseconds();
    for (uint32_t i = 0u; i < iterations; ++i)
    {
        LaiueTaskPool *pool = OpenPool(threads, &executor);
        checksum += executor.structSize;
        LaiueTaskPoolDestroy(pool);
    }
    const uint64_t elapsed = PlatformMonotonicNanoseconds() - start;
    Report("lifecycle", threads, iterations, elapsed, checksum);
}

static void RecordRange(void *context, uint32_t begin, uint32_t end)
{
    uint64_t *lengths = context;
    lengths[begin] += end - begin;
}

static void Dispatch(const LaiueTaskExecutor *executor, const char *name, uint32_t count,
                     uint32_t grain, uint32_t iterations)
{
    static uint64_t lengths[1024];
    executor->run(executor->context, count, grain, RecordRange, lengths);
    memset(lengths, 0, sizeof(lengths));
    const uint64_t start = PlatformMonotonicNanoseconds();
    for (uint32_t i = 0u; i < iterations; ++i)
        executor->run(executor->context, count, grain, RecordRange, lengths);
    const uint64_t elapsed = PlatformMonotonicNanoseconds() - start;

    // Verify every range start and the partial tail outside the timed loop.
    const uint32_t step = grain ? grain : 1u;
    uint64_t checksum = 0u;
    for (uint32_t i = 0u; i < sizeof(lengths) / sizeof(lengths[0]); ++i)
    {
        uint32_t length = 0u;
        if (i < count && i % step == 0u)
            length = count - i < step ? count - i : step;
        if (lengths[i] != (uint64_t)length * iterations)
            LaiueTestRuntimeExit(2);
        checksum += (i + 1u) * lengths[i];
    }
    Report(name, 1u, iterations, elapsed, checksum);
}

LAIUE_TEST_ENTRY(TaskPoolStartBenchmarkEntry)
{
    LaiueTestRuntimeWrite("scenario,threads,iterations,total_ns,checksum\n");
    Lifetime(1u, 4096u);
    Lifetime(2u, 256u);
    Lifetime(4u, 128u);
    Lifetime(8u, 64u);

    LaiueTaskExecutor executor;
    LaiueTaskPool *pool = OpenPool(1u, &executor);
    Dispatch(&executor, "dispatch_1_g1", 1u, 1u, 2097152u);
    Dispatch(&executor, "dispatch_32_g0", 32u, 0u, 131072u);
    Dispatch(&executor, "dispatch_32_g1", 32u, 1u, 131072u);
    Dispatch(&executor, "dispatch_32_g32", 32u, 32u, 2097152u);
    Dispatch(&executor, "dispatch_1024_g1", 1024u, 1u, 4096u);
    Dispatch(&executor, "dispatch_1024_g31", 1024u, 31u, 131072u);
    Dispatch(&executor, "dispatch_1024_g32", 1024u, 32u, 131072u);
    Dispatch(&executor, "dispatch_1024_g1024", 1024u, 1024u, 2097152u);
    LaiueTaskPoolDestroy(pool);
    LAIUE_TEST_SUCCESS();
}
