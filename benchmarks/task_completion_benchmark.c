/* One UI pass checks each outstanding ticket once or drains TakeNext through
 * PENDING. Divide each time by its pass count. Queue setup, waiting for the
 * worker and validating completed values are outside the measured times. */
#include "platform/system.h"
#include "task/task_queue.h"
#include "test_runtime.h"

#define CAPACITY LAIUE_TASK_QUEUE_MAX_CAPACITY
static uint64_t tickets[CAPACITY], returned[CAPACITY];
static uint32_t values[CAPACITY], results[CAPACITY];
static volatile uint32_t gate;

static void Require(bool ok)
{
    if (!ok)
    {
        LaiueTestRuntimeWrite("Task completion benchmark failed\n");
        LaiueTestRuntimeExit(1);
    }
}

static void Number(uint64_t value)
{
    char text[22];
    uint32_t i = sizeof(text) - 1u;
    text[i] = '\0';
    do
    {
        text[--i] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value);
    text[--i] = ',';
    LaiueTestRuntimeWrite(text + i);
}

static void Report(const char *scenario, uint32_t count, uint32_t scans, uint64_t scanNs,
                   uint32_t drains, uint64_t drainNs)
{
    LaiueTestRuntimeWrite(scenario);
    Number(count);
    Number(scans);
    Number(scanNs);
    Number(drains);
    Number(drainNs);
    LaiueTestRuntimeWrite("\n");
}

static uint32_t Run(void *context)
{
    if (context == NULL)
    {
        PlatformAtomicStoreU32Release(&gate, 1u);
        while (PlatformAtomicLoadU32Acquire(&gate) == 1u)
            PlatformSleepMilliseconds(1u);
        return 0u;
    }
    return *(const uint32_t *)context;
}

static void Pending(uint32_t count)
{
    LaiueTaskQueue *queue = LaiueTaskQueueCreateWithCompletions(1u, count);
    Require(queue != NULL);
    PlatformAtomicStoreU32Release(&gate, 0u);
    for (uint32_t i = 0u; i < count; ++i)
        Require(LaiueTaskQueueSubmit(queue, Run, i ? &values[i] : NULL, &tickets[i]) ==
                LAIUE_TASK_QUEUE_OK);
    const uint64_t deadline = PlatformMonotonicMilliseconds() + 10000u;
    while (!PlatformAtomicLoadU32Acquire(&gate))
    {
        Require(PlatformMonotonicMilliseconds() < deadline);
        PlatformSleepMilliseconds(1u);
    }

    /* Equal call counts keep even the constant-time case measurable. */
    const uint32_t drains = 262144u, scans = drains / count;
    uint32_t errors = 0u, result;
    uint64_t ticket;
    const uint64_t start = PlatformMonotonicNanoseconds();
    for (uint32_t pass = 0u; pass < scans; ++pass)
        for (uint32_t i = 0u; i < count; ++i)
            errors |= LaiueTaskQueueTake(queue, tickets[i], &result) ^ LAIUE_TASK_QUEUE_PENDING;
    const uint64_t middle = PlatformMonotonicNanoseconds();
    for (uint32_t pass = 0u; pass < drains; ++pass)
        errors |= LaiueTaskQueueTakeNext(queue, &ticket, &result) ^ LAIUE_TASK_QUEUE_PENDING;
    const uint64_t end = PlatformMonotonicNanoseconds();
    PlatformAtomicStoreU32Release(&gate, 2u);
    LaiueTaskQueueDestroy(queue);
    Require(!errors);
    Report("pending", count, scans, middle - start, drains, end - middle);
}

static void Ready(uint32_t count, uint32_t passes)
{
    LaiueTaskQueue *queue = LaiueTaskQueueCreateWithCompletions(1u, count + 1u);
    Require(queue != NULL);
    uint64_t times[2] = {0};
    for (uint32_t round = 0u; round < 2u * (passes + 1u); ++round)
    {
        /* Taking the last FIFO ticket proves every earlier job is ready. */
        for (uint32_t i = 0u; i <= count; ++i)
        {
            values[i] = (i + 1u) * 2654435761u + round;
            Require(LaiueTaskQueueSubmit(queue, Run, &values[i], &tickets[i]) ==
                    LAIUE_TASK_QUEUE_OK);
        }
        const uint64_t deadline = PlatformMonotonicMilliseconds() + 10000u;
        uint32_t status, result;
        while ((status = LaiueTaskQueueTake(queue, tickets[count], &result)) ==
               LAIUE_TASK_QUEUE_PENDING)
        {
            Require(PlatformMonotonicMilliseconds() < deadline);
            PlatformCpuRelax();
        }
        Require(status == LAIUE_TASK_QUEUE_OK && result == values[count]);
        const uint32_t next = round & 1u;
        uint32_t errors = 0u;
        uint64_t ticket;
        const uint64_t start = PlatformMonotonicNanoseconds();
        if (next)
        {
            for (uint32_t i = 0u; i < count; ++i)
                errors |= LaiueTaskQueueTakeNext(queue, &returned[i], &results[i]);
            errors |= LaiueTaskQueueTakeNext(queue, &ticket, &result) ^ LAIUE_TASK_QUEUE_PENDING;
        }
        else
            for (uint32_t i = 0u; i < count; ++i)
                errors |= LaiueTaskQueueTake(queue, tickets[i], &results[i]);
        const uint64_t elapsed = PlatformMonotonicNanoseconds() - start;
        if (round >= 2u)
            times[next] += elapsed;
        Require(!errors);
        for (uint32_t i = 0u; i < count; ++i)
            Require(results[i] == values[i] && (!next || returned[i] == tickets[i]));
    }
    LaiueTaskQueueDestroy(queue);
    Report("ready", count, passes, times[0], passes, times[1]);
}

LAIUE_TEST_ENTRY(TaskCompletionBenchmarkEntry)
{
    LaiueTestRuntimeWrite("scenario,tasks,scan_passes,scan_ns,next_passes,next_ns\n");
    for (uint32_t count = 1u; count <= CAPACITY; count *= 64u)
        Pending(count);
    Ready(1u, 256u);
    Ready(64u, 128u);
    Ready(CAPACITY - 1u, 4u);
    LAIUE_TEST_SUCCESS();
}
