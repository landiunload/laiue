#include "deadline/deadline_service.h"
#include "test_runtime.h"

#include <stdbool.h>
#include <string.h>

static LaiueDeadlineSlotV1 slots[LAIUE_DEADLINE_MAXIMUM_SLOTS];

static void Expect(bool condition, const char *message)
{
    if (!condition)
    {
        LaiueTestRuntimeWrite(message);
        LaiueTestRuntimeWrite("\n");
        LaiueTestRuntimeExit(1);
    }
}

static bool Matches(const LaiueDeadlineEventV1 *event, uint32_t id, uint64_t due)
{
    return event->id == id && event->dueNanoseconds == due && event->reserved == 0u;
}

static void TestService(void)
{
    const LaiueDeadlineServiceV1 *api = LaiueDeadlineGetStaticServiceV1();
    Expect(api && api->structSize >= sizeof(*api) &&
               api->abiVersion == LAIUE_DEADLINE_SERVICE_ABI_VERSION_1 && api->init && api->arm &&
               api->cancel && api->peek && api->popDue,
           "complete deadline service");
    LaiueDeadlineQueueV1 queue = {.structSize = sizeof(queue)};
    LaiueDeadlineEventV1 event = {.reserved = UINT32_MAX};
    Expect(api->init(&queue, slots, 1u) && api->arm(&queue, 0u, 42u) && api->arm(&queue, 0u, 0u) &&
               queue.count == 1u && api->peek(&queue, &event) && Matches(&event, 0u, 0u) &&
               api->popDue(&queue, 0u, &event) && Matches(&event, 0u, 0u) && !queue.count &&
               !api->cancel(&queue, 0u),
           "single slot can be rescheduled and expires exactly at zero");
    Expect(api->arm(&queue, 0u, 1u) && api->cancel(&queue, 0u) && !api->cancel(&queue, 0u) &&
               api->arm(&queue, 0u, 2u) && api->init(&queue, slots, 1u) && !queue.count &&
               !api->peek(&queue, &event) && !api->popDue(&queue, UINT64_MAX, &event) &&
               !api->cancel(&queue, 0u) && Matches(&event, 0u, 0u),
           "cancellation and reset leave no stale deadline");
}

static void TestMaximumQueue(void)
{
    const uint32_t n = LAIUE_DEADLINE_MAXIMUM_SLOTS;
    LaiueDeadlineQueueV1 queue = {.structSize = sizeof(queue)};
    LaiueDeadlineEventV1 event = {0};
    Expect(LaiueDeadlineInit(&queue, slots, n) == 1u, "maximum capacity");
    for (uint32_t i = n; i > 0u; --i)
        Expect(LaiueDeadlineArm(&queue, i - 1u, UINT64_MAX) == 1u, "descending tied ids");
    Expect(LaiueDeadlineArm(&queue, n - 1u, 1u) && queue.count == n &&
               LaiueDeadlinePeek(&queue, &event) && Matches(&event, n - 1u, 1u) &&
               LaiueDeadlineArm(&queue, n - 1u, UINT64_MAX) &&
               !LaiueDeadlinePopDue(&queue, UINT64_MAX - 1u, &event) &&
               Matches(&event, n - 1u, 1u) && queue.count == n,
           "reschedule in both directions at full capacity");
    for (uint32_t i = 0u; i < n; ++i)
        Expect(LaiueDeadlinePopDue(&queue, UINT64_MAX, &event) == 1u &&
                   Matches(&event, i, UINT64_MAX),
               "ties ordered by id even at maximum timestamp");
    Expect(!queue.count && !LaiueDeadlinePeek(&queue, &event), "all deadlines consumed");
}

static void TestAgainstScan(uint32_t capacity)
{
    LaiueDeadlineQueueV1 queue = {.structSize = sizeof(queue)};
    uint64_t due[63] = {0};
    bool armed[63] = {false};
    uint32_t randomState = 0x538af19bu;
    Expect(LaiueDeadlineInit(&queue, slots, capacity) == 1u, "reference queue");
    for (uint32_t step = 0u; step < 10000u + capacity; ++step)
    {
        randomState ^= randomState << 13u;
        randomState ^= randomState >> 17u;
        randomState ^= randomState << 5u;
        const uint32_t id = randomState % capacity;
        const uint32_t op = step < 10000u ? randomState >> 29u : 7u;
        const uint64_t now = step < 10000u ? step / 4u : UINT64_MAX;
        if (op < 5u)
        {
            due[id] = now + ((randomState >> 8u) % 31u);
            armed[id] = true;
            Expect(LaiueDeadlineArm(&queue, id, due[id]) == 1u, "arm or update");
        }
        else if (op == 5u)
        {
            Expect(LaiueDeadlineCancel(&queue, id) == (uint32_t)armed[id], "cancel by id");
            armed[id] = false;
        }

        /* Ascending scan breaks ties without relying on the queue's representation. */
        uint32_t first = capacity;
        uint32_t count = 0u;
        for (uint32_t i = 0u; i < capacity; ++i)
            if (armed[i])
            {
                ++count;
                if (first == capacity || due[i] < due[first])
                    first = i;
            }
        LaiueDeadlineEventV1 event = {.reserved = UINT32_MAX};
        Expect(LaiueDeadlinePeek(&queue, &event) == (uint32_t)(count != 0u) &&
                   (!count || Matches(&event, first, due[first])) && queue.count == count,
               "peek and size match independent scan");
        if (op >= 6u)
        {
            event.reserved = UINT32_MAX;
            const bool ready = count && due[first] <= now;
            Expect(LaiueDeadlinePopDue(&queue, now, &event) == (uint32_t)ready &&
                       (ready ? Matches(&event, first, due[first]) : event.reserved == UINT32_MAX),
                   "expiry matches independent scan");
            if (ready)
                armed[first] = false;
        }
    }
    Expect(queue.count == 0u, "drain reference queue");
}

static void TestFailures(void)
{
    union
    {
        LaiueDeadlineQueueV1 queue;
        LaiueDeadlineSlotV1 overlapping[2];
        LaiueDeadlineEventV1 event;
    } state = {.queue = {.structSize = sizeof(LaiueDeadlineQueueV1)}};
    union
    {
        LaiueDeadlineSlotV1 storage[2];
        LaiueDeadlineEventV1 event;
    } data = {0};
    LaiueDeadlineQueueV1 *queue = &state.queue;
    LaiueDeadlineEventV1 event = {.id = 7u, .dueNanoseconds = 3u};
    Expect(LaiueDeadlineInit(queue, data.storage, 2u) && LaiueDeadlineArm(queue, 1u, 10u),
           "establish pending deadline");
    unsigned char before[sizeof(*queue)], original[sizeof(data)];
    memcpy(before, queue, sizeof(before));
    memcpy(original, &data, sizeof(original));
    Expect(!LaiueDeadlineInit(NULL, slots, 1u) && !LaiueDeadlineInit(queue, NULL, 1u) &&
               !LaiueDeadlineInit(queue, slots, 0u) &&
               !LaiueDeadlineInit(queue, slots, LAIUE_DEADLINE_MAXIMUM_SLOTS + 1u) &&
               !LaiueDeadlineInit(queue, state.overlapping, 2u),
           "reject invalid or overlapping storage");
    Expect(!LaiueDeadlineArm(NULL, 0u, 0u) && !LaiueDeadlineCancel(NULL, 0u) &&
               !LaiueDeadlineArm(queue, 2u, 0u) && !LaiueDeadlineCancel(queue, UINT32_MAX) &&
               !LaiueDeadlineCancel(queue, 0u) && !LaiueDeadlinePeek(NULL, &event) &&
               !LaiueDeadlinePopDue(NULL, 10u, &event) && !LaiueDeadlinePeek(queue, NULL) &&
               !LaiueDeadlinePopDue(queue, 10u, NULL) && !LaiueDeadlinePopDue(queue, 9u, &event),
           "reject invalid calls and early expiry");
    Expect(!LaiueDeadlinePeek(queue, &state.event) && !LaiueDeadlinePeek(queue, &data.event) &&
               !LaiueDeadlinePopDue(queue, 10u, &state.event) &&
               !LaiueDeadlinePopDue(queue, 10u, &data.event),
           "reject overlapping outputs");
    --queue->structSize;
    Expect(!LaiueDeadlineInit(queue, slots, 1u) && !LaiueDeadlineArm(queue, 1u, 0u) &&
               !LaiueDeadlineCancel(queue, 1u) && !LaiueDeadlinePeek(queue, &event) &&
               !LaiueDeadlinePopDue(queue, 10u, &event),
           "reject short queue");
    ++queue->structSize;
    Expect(!memcmp(before, queue, sizeof(before)) && !memcmp(original, &data, sizeof(original)) &&
               Matches(&event, 7u, 3u) && LaiueDeadlinePopDue(queue, 10u, &event) &&
               Matches(&event, 1u, 10u),
           "failed operations preserve queue, storage and output");
}

LAIUE_TEST_ENTRY(DeadlineTestEntryPoint)
{
    TestService();
    TestMaximumQueue();
    TestAgainstScan(2u);
    TestAgainstScan(31u);
    TestAgainstScan(63u);
    TestFailures();
    LAIUE_TEST_SUCCESS();
}
