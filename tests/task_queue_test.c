#include "task/task_queue.h"
#include "platform/system.h"
#include "test_runtime.h"

#define CHECK(condition)                                                                           \
    do                                                                                             \
    {                                                                                              \
        if (!(condition))                                                                          \
        {                                                                                          \
            LaiueTestRuntimeWrite(                                                                 \
                "Queue check failed at line " LAIUE_TEST_STRINGIFY(__LINE__) " " #condition "\n"); \
            LaiueTestRuntimeExit(1);                                                               \
        }                                                                                          \
    } while (0)

typedef struct Gate
{
    volatile uint32_t entered;
    volatile uint32_t release;
} Gate;

static void Await(const volatile uint32_t *signal, uint32_t target)
{
    const uint64_t deadline = PlatformMonotonicMilliseconds() + 10000u;
    while (PlatformAtomicLoadU32Acquire(signal) != target)
    {
        CHECK(PlatformMonotonicMilliseconds() < deadline);
        PlatformCpuRelax();
    }
}

static uint32_t Park(void *context)
{
    Gate *gate = context;
    PlatformAtomicStoreU32Release(&gate->entered, 1u);
    Await(&gate->release, 1u);
    return 0u;
}

static uint32_t Constant(void *context)
{
    CHECK(context == NULL);
    return UINT32_MAX;
}

static uint32_t Count(void *context)
{
    return PlatformAtomicIncrementU32(context);
}

static uint64_t Submit(LaiueTaskQueue *queue, LaiueTaskFunction callback, void *context)
{
    uint64_t ticket = 0u;
    CHECK(LaiueTaskQueueSubmit(queue, callback, context, &ticket) == LAIUE_TASK_QUEUE_OK);
    return ticket;
}

static void Take(LaiueTaskQueue *queue, uint64_t ticket, uint32_t expected)
{
    const uint64_t deadline = PlatformMonotonicMilliseconds() + 10000u;
    uint32_t result = ~expected;
    uint32_t status;
    while ((status = LaiueTaskQueueTake(queue, ticket, &result)) == LAIUE_TASK_QUEUE_PENDING)
    {
        CHECK(PlatformMonotonicMilliseconds() < deadline);
        PlatformCpuRelax();
    }
    CHECK(status == LAIUE_TASK_QUEUE_OK && result == expected);
    CHECK(LaiueTaskQueueTake(queue, ticket, &result) == LAIUE_TASK_QUEUE_INVALID);
}

static void RejectTicket(LaiueTaskQueue *queue, uint64_t ticket)
{
    uint32_t result = 123u;
    CHECK(LaiueTaskQueueTake(queue, ticket, &result) == LAIUE_TASK_QUEUE_INVALID);
    CHECK(result == 123u);
    CHECK(LaiueTaskQueueCancel(queue, ticket) == LAIUE_TASK_QUEUE_INVALID);
}

static void Arguments(void)
{
    CHECK(!LaiueTaskQueueCreate(0u, 1u));
    CHECK(!LaiueTaskQueueCreate(1u, 0u));
    CHECK(!LaiueTaskQueueCreate(2u, 1u));
    CHECK(!LaiueTaskQueueCreate(LAIUE_TASK_QUEUE_MAX_WORKERS + 1u, LAIUE_TASK_QUEUE_MAX_CAPACITY));
    CHECK(!LaiueTaskQueueCreate(1u, LAIUE_TASK_QUEUE_MAX_CAPACITY + 1u));
    uint64_t ticket = 0u;
    uint32_t result = 0u;
    CHECK(LaiueTaskQueueSubmit(NULL, Constant, NULL, &ticket) == LAIUE_TASK_QUEUE_INVALID);
    CHECK(LaiueTaskQueueTake(NULL, 1u, &result) == LAIUE_TASK_QUEUE_INVALID);
    CHECK(LaiueTaskQueueCancel(NULL, 1u) == LAIUE_TASK_QUEUE_INVALID);
    LaiueTaskQueueJoin(NULL);
    LaiueTaskQueueDestroy(NULL);

    LaiueTaskQueue *queue = LaiueTaskQueueCreate(1u, 1u);
    CHECK(queue);
    CHECK(LaiueTaskQueueSubmit(queue, NULL, NULL, &ticket) == LAIUE_TASK_QUEUE_INVALID);
    CHECK(LaiueTaskQueueSubmit(queue, Constant, NULL, NULL) == LAIUE_TASK_QUEUE_INVALID);
    RejectTicket(queue, 0u);
    ticket = Submit(queue, Constant, NULL);
    CHECK(LaiueTaskQueueTake(queue, ticket, NULL) == LAIUE_TASK_QUEUE_INVALID);
    Take(queue, ticket, UINT32_MAX);
    uint64_t next = Submit(queue, Constant, NULL);
    CHECK(next != ticket);
    RejectTicket(queue, ticket);
    Take(queue, next, UINT32_MAX);
    LaiueTaskQueueDestroy(queue);
}

static void Fifo(void)
{
    LaiueTaskQueue *queue = LaiueTaskQueueCreate(1u, 4u);
    CHECK(queue);
    Gate gate = {0};
    uint32_t order = 0u;
    const uint64_t running = Submit(queue, Park, &gate);
    Await(&gate.entered, 1u);
    for (uint64_t candidate = 1u; candidate <= 4u; ++candidate)
        if (candidate != running)
            RejectTicket(queue, candidate);

    /* Recycle a cancelled task while there is still spare capacity. */
    const uint64_t retired = Submit(queue, Count, &order);
    CHECK(LaiueTaskQueueCancel(queue, retired) == LAIUE_TASK_QUEUE_OK);
    uint32_t result = 123u;
    CHECK(LaiueTaskQueueTake(queue, retired, &result) == LAIUE_TASK_QUEUE_CANCELLED);
    RejectTicket(queue, retired);
    const uint64_t first = Submit(queue, Count, &order);
    CHECK(first != retired);
    RejectTicket(queue, retired);
    const uint64_t cancelled = Submit(queue, Count, &order);
    const uint64_t second = Submit(queue, Count, &order);
    uint64_t extra = 0u;
    CHECK(LaiueTaskQueueCancel(queue, running) == LAIUE_TASK_QUEUE_BUSY);
    CHECK(LaiueTaskQueueTake(queue, second, &result) == LAIUE_TASK_QUEUE_PENDING);
    CHECK(LaiueTaskQueueSubmit(queue, Constant, NULL, &extra) == LAIUE_TASK_QUEUE_FULL);
    CHECK(LaiueTaskQueueCancel(queue, cancelled) == LAIUE_TASK_QUEUE_OK);
    CHECK(LaiueTaskQueueSubmit(queue, Constant, NULL, &extra) == LAIUE_TASK_QUEUE_FULL);
    result = 123u;
    CHECK(LaiueTaskQueueTake(queue, cancelled, &result) == LAIUE_TASK_QUEUE_CANCELLED &&
          result == 123u);

    /* Reusing the middle slot must put the new task at the tail. */
    const uint64_t third = Submit(queue, Count, &order);
    CHECK(third != cancelled);
    RejectTicket(queue, cancelled);
    LaiueTaskQueueStop(queue);
    LaiueTaskQueueStop(queue);
    PlatformAtomicStoreU32Release(&gate.release, 1u);
    Take(queue, third, 3u);
    CHECK(LaiueTaskQueueCancel(queue, second) == LAIUE_TASK_QUEUE_BUSY);
    CHECK(LaiueTaskQueueSubmit(queue, Constant, NULL, &extra) == LAIUE_TASK_QUEUE_STOPPED);
    Take(queue, second, 2u);
    Take(queue, first, 1u);
    Take(queue, running, 0u);
    LaiueTaskQueueDestroy(queue);
    CHECK(order == 3u);
}

typedef struct Reader
{
    LaiueTaskQueue *queue;
    uint64_t ticket;
    volatile uint32_t *arrivals;
    uint32_t status, result;
} Reader;

static uint32_t Race(void *context)
{
    Reader *reader = context;
    PlatformAtomicIncrementU32(reader->arrivals);
    Await(reader->arrivals, 2u);
    if (reader->ticket)
        reader->status = LaiueTaskQueueTake(reader->queue, reader->ticket, &reader->result);
    else
        reader->status = LaiueTaskQueueTakeNext(reader->queue, &reader->ticket, &reader->result);
    return 0u;
}

static void SingleConsumer(bool mixed)
{
    LaiueTaskQueue *queue =
        mixed ? LaiueTaskQueueCreateWithCompletions(1u, 2u) : LaiueTaskQueueCreate(1u, 2u);
    CHECK(queue);
    const uint64_t ready = Submit(queue, Constant, NULL);
    Gate gate = {0};
    const uint64_t running = Submit(queue, Park, &gate);
    Await(&gate.entered, 1u); /* The sole worker has published the first result. */
    uint64_t extra = 0u;
    CHECK(LaiueTaskQueueSubmit(queue, Constant, NULL, &extra) == LAIUE_TASK_QUEUE_FULL);
    volatile uint32_t arrivals = 0u;
    Reader readers[2] = {{queue, ready, &arrivals, 0u, 0u}, {queue, ready, &arrivals, 0u, 0u}};
    if (mixed)
        readers[1].ticket = 0u; /* Race TakeNext against a targeted Take. */
    PlatformThread threads[2];
    for (unsigned i = 0u; i < 2u; ++i)
        CHECK(PlatformThreadStart(threads + i, Race, readers + i));
    for (unsigned i = 0u; i < 2u; ++i)
        PlatformThreadJoin(threads + i);
    const unsigned winner = readers[0].status == LAIUE_TASK_QUEUE_OK ? 0u : 1u;
    CHECK(readers[winner].status == LAIUE_TASK_QUEUE_OK && readers[winner].result == UINT32_MAX);
    CHECK(readers[winner].ticket == ready);
    const uint32_t expected =
        mixed && winner == 0u ? LAIUE_TASK_QUEUE_PENDING : LAIUE_TASK_QUEUE_INVALID;
    CHECK(readers[1u - winner].status == expected);
    PlatformAtomicStoreU32Release(&gate.release, 1u);
    Take(queue, running, 0u);
    LaiueTaskQueueDestroy(queue);
}

static void IndependentWorkers(void)
{
    LaiueTaskQueue *queue = LaiueTaskQueueCreate(2u, 2u);
    CHECK(queue);
    Gate gate = {0};
    const uint64_t running = Submit(queue, Park, &gate);
    Await(&gate.entered, 1u);
    Take(queue, Submit(queue, Constant, NULL), UINT32_MAX);
    uint32_t count = 0u;
    CHECK(LaiueTaskQueueTake(queue, running, &count) == LAIUE_TASK_QUEUE_PENDING);
    PlatformAtomicStoreU32Release(&gate.release, 1u);
    Take(queue, running, 0u);
    /* Destroy also drains accepted work without requiring an explicit Stop. */
    uint32_t done = 0u;
    (void)Submit(queue, Count, &done);
    (void)Submit(queue, Count, &done);
    LaiueTaskQueueDestroy(queue);
    CHECK(done == 2u);
}

static void Join(void)
{
    LaiueTaskQueue *queue = LaiueTaskQueueCreateWithCompletions(1u, 3u);
    CHECK(queue);
    Gate gate = {0};
    const uint64_t running = Submit(queue, Park, &gate);
    Await(&gate.entered, 1u);
    const uint64_t ready = Submit(queue, Constant, NULL);
    const uint64_t cancelled = Submit(queue, Constant, NULL);
    CHECK(LaiueTaskQueueCancel(queue, cancelled) == LAIUE_TASK_QUEUE_OK);
    PlatformAtomicStoreU32Release(&gate.release, 1u);
    LaiueTaskQueueJoin(queue);
    LaiueTaskQueueJoin(queue);
    uint64_t ticket = 0u;
    uint32_t result = 123u;
    CHECK(LaiueTaskQueueSubmit(queue, Constant, NULL, &ticket) == LAIUE_TASK_QUEUE_STOPPED);
    CHECK(LaiueTaskQueueTakeNext(queue, &ticket, &result) == LAIUE_TASK_QUEUE_CANCELLED &&
          ticket == cancelled && result == 123u);
    CHECK(LaiueTaskQueueTake(queue, ready, &result) == LAIUE_TASK_QUEUE_OK && result == UINT32_MAX);
    CHECK(LaiueTaskQueueTakeNext(queue, &ticket, &result) == LAIUE_TASK_QUEUE_OK &&
          ticket == running && result == 0u);
    CHECK(LaiueTaskQueueTakeNext(queue, &ticket, &result) == LAIUE_TASK_QUEUE_STOPPED);
    LaiueTaskQueueDestroy(queue);
}

static void CompletionOrder(void)
{
    CHECK(!LaiueTaskQueueCreateWithCompletions(0u, 1u));
    CHECK(!LaiueTaskQueueCreateWithCompletions(2u, 1u));
    LaiueTaskQueue *queue = LaiueTaskQueueCreate(1u, 1u);
    CHECK(queue);
    uint64_t ticket = UINT64_MAX;
    uint32_t result = 123u;
    CHECK(LaiueTaskQueueTakeNext(queue, &ticket, &result) == LAIUE_TASK_QUEUE_INVALID);
    LaiueTaskQueueDestroy(queue);
    queue = LaiueTaskQueueCreateWithCompletions(2u, 7u);
    CHECK(queue);
    CHECK(LaiueTaskQueueTakeNext(NULL, &ticket, &result) == LAIUE_TASK_QUEUE_INVALID);
    CHECK(ticket == UINT64_MAX && result == 123u);
    CHECK(LaiueTaskQueueTakeNext(queue, &ticket, &result) == LAIUE_TASK_QUEUE_PENDING);
    CHECK(ticket == UINT64_MAX && result == 123u);

    Gate slow = {0}, fence = {0};
    uint32_t order = 0u;
    const uint64_t blocked = Submit(queue, Park, &slow);
    Await(&slow.entered, 1u);
    const uint64_t first = Submit(queue, Constant, NULL);
    const uint64_t middle = Submit(queue, Count, &order);
    const uint64_t last = Submit(queue, Count, &order);
    const uint64_t barrier = Submit(queue, Park, &fence);
    Await(&fence.entered, 1u); /* The other worker has published all three results. */

    const uint64_t older = Submit(queue, Count, &order);
    const uint64_t newer = Submit(queue, Count, &order);
    CHECK(LaiueTaskQueueCancel(queue, newer) == LAIUE_TASK_QUEUE_OK);
    CHECK(LaiueTaskQueueCancel(queue, older) == LAIUE_TASK_QUEUE_OK);
    Take(queue, middle, 1u);
    const uint64_t reused = Submit(queue, Count, &order);
    CHECK(reused != middle);
    LaiueTaskQueueStop(queue);

    CHECK(LaiueTaskQueueTakeNext(queue, NULL, &result) == LAIUE_TASK_QUEUE_INVALID);
    CHECK(LaiueTaskQueueTakeNext(queue, &ticket, NULL) == LAIUE_TASK_QUEUE_INVALID);
    CHECK(ticket == UINT64_MAX && result == 123u);
    CHECK(LaiueTaskQueueTakeNext(queue, &ticket, &result) == LAIUE_TASK_QUEUE_OK);
    CHECK(ticket == first && result == UINT32_MAX);
    CHECK(LaiueTaskQueueTakeNext(queue, &ticket, &result) == LAIUE_TASK_QUEUE_OK);
    CHECK(ticket == last && result == 2u);
    CHECK(LaiueTaskQueueTakeNext(queue, &ticket, &result) == LAIUE_TASK_QUEUE_CANCELLED);
    CHECK(ticket == newer && result == 2u);
    CHECK(LaiueTaskQueueTakeNext(queue, &ticket, &result) == LAIUE_TASK_QUEUE_CANCELLED);
    CHECK(ticket == older && result == 2u);
    CHECK(LaiueTaskQueueTakeNext(queue, &ticket, &result) == LAIUE_TASK_QUEUE_PENDING);
    CHECK(ticket == older && result == 2u);

    PlatformAtomicStoreU32Release(&fence.release, 1u);
    Take(queue, reused, 3u);
    CHECK(LaiueTaskQueueTakeNext(queue, &ticket, &result) == LAIUE_TASK_QUEUE_OK);
    CHECK(ticket == barrier && result == 0u);
    CHECK(LaiueTaskQueueTake(queue, barrier, &result) == LAIUE_TASK_QUEUE_INVALID);
    CHECK(LaiueTaskQueueTakeNext(queue, &ticket, &result) == LAIUE_TASK_QUEUE_PENDING);
    PlatformAtomicStoreU32Release(&slow.release, 1u);
    Take(queue, blocked, 0u);
    result = 123u;
    CHECK(LaiueTaskQueueTakeNext(queue, &ticket, &result) == LAIUE_TASK_QUEUE_STOPPED);
    CHECK(ticket == barrier && result == 123u);
    LaiueTaskQueueDestroy(queue);
}

LAIUE_TEST_ENTRY(TaskQueueTestEntry)
{
    Arguments();
    Fifo();
    SingleConsumer(false);
    SingleConsumer(true);
    IndependentWorkers();
    Join();
    CompletionOrder();
    LAIUE_TEST_SUCCESS();
}
