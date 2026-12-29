/* Include thread startup and shutdown, unlike the warmed queue benchmark. */
#include "benchmark_csv.h"
#include "platform/system.h"
#include "task/task_queue.h"

#define PASSES 32u

static uint32_t Echo(void *context)
{
    return *(const uint32_t *)context;
}

static void Measure(uint32_t capacity, uint32_t workers, uint32_t count)
{
    static uint32_t values[LAIUE_TASK_QUEUE_MAX_CAPACITY];
    static uint64_t tickets[LAIUE_TASK_QUEUE_MAX_CAPACITY];
    uint64_t create = 0u;
    uint64_t total = 0u;
    for (uint32_t pass = 0u; pass <= PASSES; ++pass)
    {
        for (uint32_t i = 0u; i < count; ++i)
            values[i] = i + pass;
        const uint64_t start = PlatformMonotonicNanoseconds();
        LaiueTaskQueue *queue = LaiueTaskQueueCreate(workers, capacity);
        const uint64_t ready = PlatformMonotonicNanoseconds();
        if (!queue)
            LaiueTestRuntimeExit(1);
        for (uint32_t i = 0u; i < count; ++i)
            if (LaiueTaskQueueSubmit(queue, Echo, &values[i], &tickets[i]) != LAIUE_TASK_QUEUE_OK)
                LaiueTestRuntimeExit(1);
        LaiueTaskQueueJoin(queue);
        for (uint32_t i = 0u; i < count; ++i)
        {
            uint32_t result;
            if (LaiueTaskQueueTake(queue, tickets[i], &result) != LAIUE_TASK_QUEUE_OK ||
                result != values[i])
                LaiueTestRuntimeExit(1);
        }
        LaiueTaskQueueDestroy(queue);
        const uint64_t end = PlatformMonotonicNanoseconds();
        if (pass)
        {
            create += ready - start;
            total += end - start;
        }
    }
    LaiueTestRuntimeWrite("task_queue_start");
    BenchmarkColumn(capacity);
    BenchmarkColumn(workers);
    BenchmarkColumn(count);
    BenchmarkColumn(PASSES);
    BenchmarkColumn(create);
    BenchmarkColumn(total);
    LaiueTestRuntimeWrite("\n");
}

LAIUE_TEST_ENTRY(TaskQueueStartBenchmarkEntry)
{
    LaiueTestRuntimeWrite("scenario,capacity,workers,jobs,passes,create_ns,total_ns\n");
    Measure(16u, 1u, 0u);
    Measure(16u, 1u, 16u);
    Measure(4096u, 1u, 0u);
    Measure(4096u, 1u, 1u);
    Measure(4096u, 1u, 128u);
    Measure(4096u, 1u, 4096u);
    Measure(4096u, 4u, 1u);
    LAIUE_TEST_SUCCESS();
}
