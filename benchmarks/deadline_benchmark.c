/* Compare an indexed queue with a direct scan of dense, active timers.
 * Warm both variants, then run them in both orders.
 * Initialization and checking every result are outside the timed regions. */
#include "benchmark_csv.h"
#include "deadline/deadline.h"
#include "platform/system.h"

#define MAX_STEPS 65536u

static LaiueDeadlineSlotV1 slots[LAIUE_DEADLINE_MAXIMUM_SLOTS];
static uint64_t due[LAIUE_DEADLINE_MAXIMUM_SLOTS];
static LaiueDeadlineEventV1 expected[MAX_STEPS];
static LaiueDeadlineEventV1 actual[MAX_STEPS];

static uint32_t NextId(uint32_t step, uint32_t count)
{
    return (step * 2654435761u) & (count - 1u);
}

static uint64_t Scan(uint32_t count, uint32_t steps, bool pop)
{
    for (uint32_t i = 0u; i < count; ++i)
        due[i] = NextId(i, count);
    const uint64_t start = PlatformMonotonicNanoseconds();
    for (uint32_t step = 0u; step < steps; ++step)
    {
        if (!pop)
            due[NextId(step, count)] = count + step;
        uint32_t first = 0u;
        uint64_t earliest = due[0];
        for (uint32_t i = 1u; i < count; ++i)
            if (due[i] < earliest)
            {
                first = i;
                earliest = due[i];
            }
        expected[step].id = first;
        expected[step].dueNanoseconds = earliest;
        if (pop)
            due[first] = count + step;
    }
    return PlatformMonotonicNanoseconds() - start;
}

static uint64_t Indexed(uint32_t count, uint32_t steps, bool pop)
{
    LaiueDeadlineQueueV1 queue = {.structSize = sizeof(queue)};
    if (!LaiueDeadlineInit(&queue, slots, count))
        LaiueTestRuntimeExit(1);
    for (uint32_t i = 0u; i < count; ++i)
        if (!LaiueDeadlineArm(&queue, i, NextId(i, count)))
            LaiueTestRuntimeExit(1);
    uint32_t valid = 1u;
    const uint64_t start = PlatformMonotonicNanoseconds();
    for (uint32_t step = 0u; step < steps; ++step)
    {
        if (pop)
        {
            valid &= LaiueDeadlinePopDue(&queue, UINT64_MAX, &actual[step]);
            valid &= LaiueDeadlineArm(&queue, actual[step].id, count + step);
        }
        else
        {
            valid &= LaiueDeadlineArm(&queue, NextId(step, count), count + step);
            valid &= LaiueDeadlinePeek(&queue, &actual[step]);
        }
    }
    const uint64_t elapsed = PlatformMonotonicNanoseconds() - start;
    if (!valid || queue.count != count)
        LaiueTestRuntimeExit(1);
    return elapsed;
}

static void Measure(uint32_t count, bool pop)
{
    /* Keep short scans practical and exercise more than the first few
     * heap paths even when scanning a large table is expensive. */
    const uint32_t steps = count <= 64u ? MAX_STEPS : (count <= 1024u ? 4194304u / count : 4096u);
    uint64_t scan = 0u;
    uint64_t indexed = 0u;
    for (uint32_t pass = 0u; pass < 3u; ++pass)
    {
        const uint64_t first = pass == 2u ? Indexed(count, steps, pop) : Scan(count, steps, pop);
        const uint64_t second = pass == 2u ? Scan(count, steps, pop) : Indexed(count, steps, pop);
        if (pass)
        {
            scan += pass == 2u ? second : first;
            indexed += pass == 2u ? first : second;
        }
        for (uint32_t i = 0u; i < steps; ++i)
            if (actual[i].id != expected[i].id ||
                actual[i].dueNanoseconds != expected[i].dueNanoseconds)
                LaiueTestRuntimeExit(1);
    }
    LaiueTestRuntimeWrite(pop ? "expire_and_rearm" : "replace_and_peek");
    BenchmarkColumn(count);
    BenchmarkColumn(2u * steps);
    BenchmarkColumn(scan);
    BenchmarkColumn(indexed);
    BenchmarkColumn(sizeof(LaiueDeadlineQueueV1) + (uint64_t)count * sizeof(*slots));
    LaiueTestRuntimeWrite("\n");
}

LAIUE_TEST_ENTRY(DeadlineBenchmarkEntryPoint)
{
    LaiueTestRuntimeWrite("scenario,timers,operations,scan_ns,indexed_ns,queue_bytes\n");
    for (uint32_t n = 1u; n <= LAIUE_DEADLINE_MAXIMUM_SLOTS; n *= 4u)
    {
        Measure(n, false);
        Measure(n, true);
    }
    LAIUE_TEST_SUCCESS();
}
