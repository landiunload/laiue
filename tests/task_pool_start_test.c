#include "platform/system.h"
#include "task/task_pool.h"
#include "test_runtime.h"

static void Check(bool passed, const char *message)
{
    if (!passed)
    {
        LaiueTestRuntimeWrite(message);
        LaiueTestRuntimeExit(1);
    }
}

#define CHECK(test)                                                                                \
    Check((test), "Pool startup line " LAIUE_TEST_STRINGIFY(__LINE__) ": " #test "\n")

/* A four-participant pool initializes two mutexes, two conditions and
 * three workers. Only the owner touches the bookkeeping below. */
enum
{
    Resources = 2 + 2 + 3
};
static void *live[Resources], *block;
static uint32_t liveCount, attempts, failAt;
static size_t requested;

void *PoolAllocate(size_t size, bool zero)
{
    CHECK(!block && !requested);
    requested = size;
    if (!failAt)
        return NULL;
    block = PlatformAllocate(size, zero);
    return block;
}

void PoolRelease(void *storage)
{
    CHECK(block && block == storage && !liveCount);
    PlatformFree(block);
    block = NULL;
}

static bool Track(void *resource, bool created)
{
    CHECK(created && liveCount < Resources);
    live[liveCount++] = resource;
    return true;
}

static void Retire(void *resource)
{
    uint32_t i = 0u;
    while (i < liveCount && live[i] != resource)
        ++i;
    CHECK(i < liveCount);
    live[i] = live[--liveCount];
}

/* All successful acquisitions, worker callbacks and joins are real. */
bool PoolMutexInit(PlatformMutex *mutex)
{
    return ++attempts != failAt && Track(mutex, PlatformMutexInitialize(mutex));
}

void PoolMutexDestroy(PlatformMutex *mutex)
{
    Retire(mutex);
    PlatformMutexDestroy(mutex);
}

bool PoolConditionInit(PlatformConditionVariable *condition)
{
    return ++attempts != failAt && Track(condition, PlatformConditionVariableInitialize(condition));
}

void PoolConditionDestroy(PlatformConditionVariable *condition)
{
    Retire(condition);
    PlatformConditionVariableDestroy(condition);
}

bool PoolThreadStart(PlatformThread *thread, PlatformThreadEntry entry, void *context)
{
    return ++attempts != failAt && Track(thread, PlatformThreadStart(thread, entry, context));
}

void PoolThreadJoin(PlatformThread *thread)
{
    Retire(thread);
    PlatformThreadJoin(thread);
}

static void Visit(void *context, uint32_t begin, uint32_t end)
{
    uint32_t *next = context;
    CHECK(*next == begin && begin < end && end - begin <= 3u);
    *next = end;
}

LAIUE_TEST_ENTRY(TaskPoolStartEntry)
{
    LaiueTaskPoolDestroy(NULL);
    /* Record actual requests without starting 63 threads on a CI runner. */
    const uint32_t threads[] = {1u, 2u, 4u, 64u};
    size_t previous = 0u;
    LaiueTestRuntimeWrite("Pool bytes (1/2/4/64 threads)");
    for (size_t i = 0u; i < sizeof(threads) / sizeof(threads[0]); ++i)
    {
        requested = 0u;
        CHECK(!LaiueTaskPoolCreate(threads[i]) && requested && !attempts);
        CHECK(requested > previous);
        previous = requested;
        char digits[22] = {0};
        size_t pos = sizeof(digits) - 1u;
        for (size_t n = requested; n; n /= 10u)
            digits[--pos] = (char)('0' + n % 10u);
        digits[--pos] = ' ';
        LaiueTestRuntimeWrite(digits + pos);
    }
    LaiueTestRuntimeWrite("\n");

    for (failAt = 1u; failAt <= Resources; ++failAt)
    {
        requested = attempts = 0u;
        CHECK(!LaiueTaskPoolCreate(4u) && attempts == failAt && !liveCount && !block);
    }

    /* With no background workers even the first mutex can be unavailable. */
    requested = attempts = 0u;
    failAt = 1u;
    LaiueTaskPool *pool = LaiueTaskPoolCreate(1u);
    LaiueTaskExecutor executor = {.structSize = sizeof(executor)};
    CHECK(pool && !attempts && LaiueTaskPoolGetExecutor(pool, &executor));
    uint32_t next = 0u;
    executor.run(executor.context, 10u, 3u, Visit, &next);
    LaiueTaskPoolDestroy(pool);
    CHECK(next == 10u && !attempts && !liveCount && !block);
    LAIUE_TEST_SUCCESS();
}
