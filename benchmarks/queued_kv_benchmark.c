/* Four independent stores, each with a single owner and sixteen commits.
 * Compare the same transactions directly and through queues with 1/2/4
 * workers. The total includes create, commit, close and collection; recovery
 * and byte/version validation are deliberately outside the timer. */
#include "kv/kv.h"
#include "platform/system.h"
#include "task/task_queue.h"
#include "test_runtime.h"

#include <string.h>

#define STORES 4u
#define COMMITS 16u
#define LARGE_BYTES (64u * 1024u)

typedef struct Job
{
    char path[sizeof("queued_kv_bench_00000000000000000000000000000000")];
    uint32_t index;
    uint32_t bytes;
    uint64_t commitNs;
    uint64_t elapsedNs;
} Job;

static uint8_t input[STORES][COMMITS][LARGE_BYTES];
static const LaiueJournalServiceV1 *provider;

static void Require(bool ok, const char *reason)
{
    if (!ok)
    {
        LaiueTestRuntimeWrite("Queued KV benchmark failed: ");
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

static void Prepare(Job *job, uint32_t index, uint32_t bytes)
{
    static const char digits[] = "0123456789abcdef";
    uint8_t random[16];
    Require(PlatformRandomBytes(random, sizeof(random)), "unique path");
    *job = (Job){
        .path = "queued_kv_bench_00000000000000000000000000000000", .index = index, .bytes = bytes};
    const size_t start = sizeof(job->path) - 1u - sizeof(random) * 2u;
    for (size_t i = 0u; i < sizeof(random); ++i)
    {
        job->path[start + 2u * i] = digits[random[i] >> 4u];
        job->path[start + 2u * i + 1u] = digits[random[i] & 15u];
    }
}

/* The worker opens, mutates and closes its own store. No live store is
 * passed between workers. A single worker still owns each entire callback. */
static uint32_t Run(void *context)
{
    Job *job = context;
    const uint64_t started = PlatformMonotonicNanoseconds();
    LaiueKv *store = NULL;
    uint32_t status = LaiueKvCreate(provider, job->path, &store);
    if (status != LAIUE_JOURNAL_OK)
        return status;
    for (uint32_t i = 0u; i < COMMITS; ++i)
    {
        const LaiueKvMutation insert = {
            LAIUE_KV_INSERT, {&i, sizeof(i)}, {input[job->index][i], job->bytes}, 0u};
        const uint64_t begin = PlatformMonotonicNanoseconds();
        status = LaiueKvCommit(store, i, &insert, 1u);
        job->commitNs += PlatformMonotonicNanoseconds() - begin;
        if (status != LAIUE_JOURNAL_OK)
            break;
    }
    LaiueKvClose(store);
    job->elapsedNs = PlatformMonotonicNanoseconds() - started;
    return status;
}

static uint64_t Verify(const Job *job, uint64_t checksum)
{
    LaiueKv *store = NULL;
    Require(LaiueKvOpen(provider, job->path, COMMITS, &store) == LAIUE_JOURNAL_OK, "reopen");
    Require(LaiueKvSequence(store) == COMMITS, "commit sequence");
    for (uint32_t i = 0u; i < COMMITS; ++i)
    {
        LaiueKvSlice value;
        uint64_t version;
        const LaiueKvSlice key = {&i, sizeof(i)};
        Require(LaiueKvGet(store, key, &value, &version) == LAIUE_JOURNAL_OK && version == i + 1u &&
                    value.data && value.size == job->bytes &&
                    memcmp(value.data, input[job->index][i], value.size) == 0,
                "recovered value or version");
        const uint8_t *data = value.data;
        checksum = checksum * 31u + data[0] + data[value.size - 1u] + version;
    }
    LaiueKvClose(store);
    Require(PlatformFileDeleteUtf8(job->path), "cleanup");
    return checksum;
}

static uint64_t Measure(uint32_t workers, uint32_t bytes)
{
    Job jobs[STORES];
    uint64_t tickets[STORES];
    bool seen[STORES] = {false};
    for (uint32_t i = 0u; i < STORES; ++i)
        Prepare(&jobs[i], i, bytes);
    LaiueTaskQueue *queue = workers ? LaiueTaskQueueCreateWithCompletions(workers, STORES) : NULL;
    Require(!workers || queue, "create queue");
    const uint64_t start = PlatformMonotonicNanoseconds();
    if (queue)
    {
        for (uint32_t i = 0u; i < STORES; ++i)
            Require(LaiueTaskQueueSubmit(queue, Run, &jobs[i], &tickets[i]) == LAIUE_TASK_QUEUE_OK,
                    "submit");
        LaiueTaskQueueJoin(queue);
        for (uint32_t i = 0u; i < STORES; ++i)
        {
            uint64_t ticket;
            uint32_t result;
            Require(LaiueTaskQueueTakeNext(queue, &ticket, &result) == LAIUE_TASK_QUEUE_OK &&
                        result == LAIUE_JOURNAL_OK,
                    "completion");
            uint32_t index = 0u;
            while (index < STORES && tickets[index] != ticket)
                ++index;
            Require(index < STORES && !seen[index], "duplicate or unknown result");
            seen[index] = true;
        }
        uint64_t unusedTicket;
        uint32_t unusedValue;
        Require(LaiueTaskQueueTakeNext(queue, &unusedTicket, &unusedValue) ==
                    LAIUE_TASK_QUEUE_STOPPED,
                "drain");
    }
    else
        for (uint32_t i = 0u; i < STORES; ++i)
            Require(Run(&jobs[i]) == LAIUE_JOURNAL_OK, "direct store");
    const uint64_t total = PlatformMonotonicNanoseconds() - start;
    LaiueTaskQueueDestroy(queue);

    uint64_t checksum = 0u, sum = 0u, longest = 0u;
    for (uint32_t i = 0u; i < STORES; ++i)
    {
        Require(jobs[i].commitNs <= jobs[i].elapsedNs && jobs[i].elapsedNs <= total, "timing");
        sum += jobs[i].commitNs;
        if (jobs[i].elapsedNs > longest)
            longest = jobs[i].elapsedNs;
        checksum = Verify(&jobs[i], checksum);
    }
    LaiueTestRuntimeWrite("queued_kv");
    Number(workers);
    Number(STORES);
    Number(COMMITS);
    Number(bytes);
    Number(total);
    Number(sum);
    Number(longest);
    Number(checksum);
    LaiueTestRuntimeWrite("\n");
    return checksum;
}

LAIUE_TEST_ENTRY(QueuedKvBenchmarkEntry)
{
    provider = LaiueJournalGetStaticServiceV1();
    Require(provider != NULL, "journal provider");
    uint32_t seed = 12345u;
    for (uint32_t store = 0u; store < STORES; ++store)
        for (uint32_t record = 0u; record < COMMITS; ++record)
            for (uint32_t i = 0u; i < LARGE_BYTES; ++i)
            {
                seed = 1664525u * seed + 1013904223u;
                input[store][record][i] = (uint8_t)(seed >> 24u);
            }
    LaiueTestRuntimeWrite("benchmark,workers,stores,commits_per_store,value_bytes,total_ns,"
                          "sum_commit_ns,max_job_ns,checksum\n");
    const uint32_t sizes[] = {64u, LARGE_BYTES};
    for (size_t i = 0u; i < sizeof(sizes) / sizeof(*sizes); ++i)
    {
        const uint64_t direct = Measure(0u, sizes[i]);
        for (uint32_t workers = 1u; workers <= STORES; workers *= 2u)
            Require(Measure(workers, sizes[i]) == direct, "checksum differs");
    }
    LAIUE_TEST_SUCCESS();
}
