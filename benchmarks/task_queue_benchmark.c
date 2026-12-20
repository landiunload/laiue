/* Sum the time to submit each batch and the time until every result has
 * been collected. Pool lifetime, warmup, input generation and comparison
 * are outside both timers. The direct loop has no submission phase. */
#include "platform/system.h"
#include "task/task_queue.h"
#include "test_runtime.h"

#include <stdbool.h>
#include <stdint.h>

#define BATCH 128u
#define MAX_BATCHES 256u

typedef struct Job
{
    uint32_t seed;
    uint32_t work;
} Job;

static Job jobs[BATCH];
static uint64_t tickets[BATCH];
static uint32_t results[BATCH];
static uint32_t reference[MAX_BATCHES][BATCH];

static void Require(bool ok, const char *reason)
{
    if (!ok)
    {
        LaiueTestRuntimeWrite("Task queue benchmark failed: ");
        LaiueTestRuntimeWrite(reason);
        LaiueTestRuntimeWrite("\n");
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

/* Independent integer recurrences, with no locks or shared output cells. */
static uint32_t Run(void *context)
{
    const Job *job = context;
    uint32_t value = job->seed;
    for (uint32_t i = 0u; i < job->work; ++i)
    {
        value ^= value << 13u;
        value ^= value >> 17u;
        value ^= value << 5u;
    }
    return value;
}

static void Prepare(uint32_t batch, uint32_t work)
{
    for (uint32_t i = 0u; i < BATCH; ++i)
        jobs[i] = (Job){(batch * BATCH + i + 1u) * 2654435761u, work};
}

static void Measure(uint32_t workers, uint32_t work, uint32_t batches, bool track)
{
    LaiueTaskQueue *queue = NULL;
    if (workers)
        queue = track ? LaiueTaskQueueCreateWithCompletions(workers, BATCH)
                      : LaiueTaskQueueCreate(workers, BATCH);
    Require(!workers || queue != NULL, "create");
    uint64_t total = 0u, submission = 0u, checksum = 0u;
    for (uint32_t batch = 0u; batch <= batches; ++batch)
    {
        Prepare(batch, work);
        const uint64_t start = PlatformMonotonicNanoseconds();
        uint64_t submitted = 0u;
        if (queue)
        {
            for (uint32_t i = 0u; i < BATCH; ++i)
                Require(LaiueTaskQueueSubmit(queue, Run, &jobs[i], &tickets[i]) ==
                            LAIUE_TASK_QUEUE_OK,
                        "submit");
            submitted = PlatformMonotonicNanoseconds() - start;
            /* Active polling measures collection without introducing a
             * scheduler sleep per batch. Consume in submission order. */
            for (uint32_t i = 0u; i < BATCH; ++i)
            {
                uint32_t status;
                uint32_t spins = 0u;
                while ((status = LaiueTaskQueueTake(queue, tickets[i], &results[i])) ==
                       LAIUE_TASK_QUEUE_PENDING)
                {
                    if ((++spins & 1023u) == 0u)
                        Require(PlatformMonotonicNanoseconds() - start < UINT64_C(10000000000),
                                "batch timeout");
                    PlatformCpuRelax();
                }
                Require(status == LAIUE_TASK_QUEUE_OK, "take");
            }
        }
        else
        {
            for (uint32_t i = 0u; i < BATCH; ++i)
                results[i] = Run(&jobs[i]);
        }
        const uint64_t elapsed = PlatformMonotonicNanoseconds() - start;
        if (batch == 0u)
            continue; /* Warm the worker threads and code paths. */
        submission += submitted;
        total += elapsed;
        for (uint32_t i = 0u; i < BATCH; ++i)
        {
            Require(results[i] == reference[batch - 1u][i], "wrong task result");
            checksum = checksum * 31u + results[i];
        }
    }
    if (queue)
        LaiueTaskQueueDestroy(queue);

    if (track)
        LaiueTestRuntimeWrite("task_queue,tracked");
    else
        LaiueTestRuntimeWrite(workers ? "task_queue,async" : "task_queue,direct");
    Number(workers);
    Number(work);
    Number(BATCH);
    Number(batches);
    Number(BATCH * batches);
    Number(submission);
    Number(total);
    Number(checksum);
    LaiueTestRuntimeWrite("\n");
}

static void Scenario(uint32_t work, uint32_t batches)
{
    Require(batches <= MAX_BATCHES, "reference capacity");
    for (uint32_t batch = 0u; batch < batches; ++batch)
    {
        Prepare(batch + 1u, work);
        for (uint32_t i = 0u; i < BATCH; ++i)
            reference[batch][i] = Run(&jobs[i]);
    }
    Measure(0u, work, batches, false);
    Measure(1u, work, batches, false);
    Measure(4u, work, batches, false);
    /* Keep targeted Take to isolate the cost of publishing completions. */
    Measure(1u, work, batches, true);
    Measure(4u, work, batches, true);
}

LAIUE_TEST_ENTRY(TaskQueueBenchmarkEntry)
{
    LaiueTestRuntimeWrite("benchmark,mode,workers,iterations,batch,batches,tasks,submit_ns,"
                          "total_ns,checksum\n");
    Scenario(16u, MAX_BATCHES);
    Scenario(1024u, 64u);
    Scenario(65536u, 6u);
    LAIUE_TEST_SUCCESS();
}
