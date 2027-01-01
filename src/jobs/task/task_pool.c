#include "task/task_pool.h"

#include "platform/system.h"

#include <stddef.h>

#define TASK_MAX_THREADS 64u
// One atomic claim per range costs more than a short range itself once there
// are thousands of them: the cursor line travels between every participant on
// every claim. A claim therefore takes a batch of ranges, sized as a share of
// the work still unclaimed, so early claims are large and the last ones are
// short. The tail is what the barrier waits for, and it shrinks with the
// remainder. Halving the per-participant share keeps the first claim from
// swallowing a slow participant's whole turn.
#define TASK_CLAIM_DIVISOR 2u

// Bounded spin before parking. A participant that just executed `work` range
// indices may busy-wait that many times `TASK_SPIN_PER_INDEX` relax
// iterations for the next publication before it sleeps. A participant that
// claimed nothing gets one index worth of grace for back-to-back short
// dispatches. Otherwise a single missed range forces a kernel wake. The cap
// bounds the waste when the next publication never comes (for example after
// the last physics tick of a rendered frame).
#define TASK_SPIN_PER_INDEX 128u
#define TASK_SPIN_MAX 65536u

// Spin loops poll fields that other threads write atomically. A plain read
// of such a field is a data race under the C11 memory model (ThreadSanitizer
// reports it), so GCC and Clang read it as a relaxed atomic. On x86-64 and
// ARM64 this is the same single load the volatile read compiled to. MSVC,
// built with /volatile:iso, keeps the aligned volatile word read.
#if defined(__GNUC__) || defined(__clang__)
#define TASK_LOAD_RELAXED(pointer) __atomic_load_n((pointer), __ATOMIC_RELAXED)
#else
#define TASK_LOAD_RELAXED(pointer) (*(pointer))
#endif

static uint64_t SpinBudget(uint32_t work)
{
    // With fewer ranges than participants the caller can lose every
    // claim too. Park it only after the same brief grace as a worker.
    uint64_t budget = (uint64_t)(work ? work : 1u) * TASK_SPIN_PER_INDEX;
    return budget > TASK_SPIN_MAX ? TASK_SPIN_MAX : budget;
}

// A caller-only pool owns just this handle. A parallel pool embeds the
// handle first, so the opaque pointer also identifies its single allocation.
struct LaiueTaskPool
{
    uint32_t workerCount;
};

typedef struct ParallelPool
{
    // Keep the published description and the two contended counters on
    // separate 64-byte cache lines even with 16-byte allocator alignment.
    LaiueTaskPool handle;
    uint32_t count;
    uint32_t grain;
    LaiueTaskRangeFunction function;
    void *jobContext;
    char cursorPadding[64];
    // One atomic per claim, from every participant.
    volatile int64_t nextIndex;
    char barrierPadding[64];
    // Counted down atomically: only the worker that brings it to zero has any
    // reason to take the barrier mutex.
    volatile int64_t remainingWorkers;
    bool stopping;
    bool mutexReady;
    bool doneMutexReady;
    bool startConditionReady;
    bool doneConditionReady;
    // Keep the worker countdown off the mutex line as well.
    char mutexPadding[64 - sizeof(int64_t)];
    PlatformMutex mutex;
    PlatformConditionVariable startCondition;
    // The barrier has a mutex of its own. Workers finish at almost the same
    // instant, and one shared mutex made every one of them queue behind the
    // others just to report completion, with the dispatcher queued last.
    PlatformMutex doneMutex;
    PlatformConditionVariable doneCondition;
    // Publish the job with release/acquire. Each worker participates in
    // every generation, so even across a wrap only equality matters.
    // Spin on a separate line while the owner writes the next job.
    volatile uint32_t generation;
    PlatformThread workers[];
} ParallelPool;

// Indices one claim takes at the given remainder: a whole number of ranges,
// and never fewer than one.
static uint32_t ClaimSpan(uint32_t remaining, uint32_t grain, uint64_t divisor)
{
    // One grain is the minimum. The divisor fits a word whenever two
    // grains or more fit in the share, even for a UINT32_MAX-sized job.
    if (divisor > remaining / 2u)
        return grain;
    return remaining / (uint32_t)divisor * grain;
}

// A batch always contains at least one range. Subtract before adding
// so even the final partial range may end at UINT32_MAX.
static void RunBatch(LaiueTaskRangeFunction function, void *jobContext, uint32_t begin,
                     uint32_t end, uint32_t grain)
{
    while (end - begin > grain)
    {
        function(jobContext, begin, begin + grain);
        begin += grain;
    }
    function(jobContext, begin, end);
}

// Return the number of indices processed for the bounded wait.
static uint32_t ExecuteRanges(ParallelPool *pool)
{
    // The job is immutable until the barrier. Cache its fields across callbacks.
    const uint32_t count = pool->count;
    const uint32_t grain = pool->grain;
    const LaiueTaskRangeFunction function = pool->function;
    void *const jobContext = pool->jobContext;
    // Combine the two divisors once. Even 64 participants at maximum
    // grain fit in 64 bits, and ClaimSpan can still divide at 32 bits.
    const uint64_t divisor = (uint64_t)grain * (pool->handle.workerCount + 1u) * TASK_CLAIM_DIVISOR;
    uint32_t span = ClaimSpan(count, grain, divisor);
    uint32_t work = 0u;
    for (;;)
    {
        int64_t after = PlatformAtomicAddI64(&pool->nextIndex, (int64_t)span);
        int64_t claimed = after - (int64_t)span;
        if (claimed >= (int64_t)count)
        {
            return work;
        }
        uint32_t begin = (uint32_t)claimed;
        // The last batch of the job is short, so the limit is clamped rather
        // than assumed. The sum is formed only once it is known not to pass
        // count, so it cannot wrap.
        uint32_t limit = count - begin < span ? count : begin + span;
        RunBatch(function, jobContext, begin, limit, grain);
        work += limit - begin;
        // The cursor value this claim returned already counts every claim made
        // before it, so the remainder is known rather than guessed. The next
        // claim is a share of what is actually left.
        if (after >= (int64_t)count)
            return work;
        span = ClaimSpan((uint32_t)((int64_t)count - after), grain, divisor);
    }
}

// Reporting completion without holding the barrier mutex would lose a wake:
// the dispatcher can have read the counter and not yet started waiting. The
// empty critical section closes that window. Either this thread takes the
// mutex first, and the release publishes the decrement to the dispatcher's
// read, or the dispatcher took it first, and reaching the mutex at all proves
// it is already inside the wait that released it.
static void ReportCompletion(ParallelPool *pool)
{
    if (PlatformAtomicAddI64(&pool->remainingWorkers, -1) != 0)
    {
        return;
    }
    PlatformMutexLock(&pool->doneMutex);
    PlatformMutexUnlock(&pool->doneMutex);
    PlatformConditionVariableWakeOne(&pool->doneCondition);
}

static uint32_t WorkerEntry(void *context)
{
    ParallelPool *pool = context;
    uint32_t observedGeneration = 0u;
    uint32_t work = 0u;
    for (;;)
    {
        uint64_t spin = 0u;
        uint64_t budget = SpinBudget(work);
        while (spin < budget && TASK_LOAD_RELAXED(&pool->generation) == observedGeneration)
        {
            PlatformCpuRelax();
            ++spin;
        }
        // The spin is a relaxed read: on its own it only decides that a
        // publication is worth taking. When a new generation is visible, the
        // acquire read pairs with the release store in Run and lets this
        // participant start without the mutex. A participant that saw nothing
        // takes the mutex exactly as before, so the parked path pays no extra
        // synchronisation on platforms where the acquire read is a locked
        // operation.
        if (TASK_LOAD_RELAXED(&pool->generation) != observedGeneration)
        {
            uint32_t generation = PlatformAtomicLoadU32Acquire(&pool->generation);
            if (generation != observedGeneration)
            {
                observedGeneration = generation;
                work = ExecuteRanges(pool);
                ReportCompletion(pool);
                continue;
            }
        }
        PlatformMutexLock(&pool->mutex);
        while (!pool->stopping && observedGeneration == pool->generation)
        {
            PlatformConditionVariableWait(&pool->startCondition, &pool->mutex);
        }
        if (pool->stopping)
        {
            PlatformMutexUnlock(&pool->mutex);
            return 0u;
        }
        observedGeneration = pool->generation;
        PlatformMutexUnlock(&pool->mutex);
        work = ExecuteRanges(pool);
        ReportCompletion(pool);
    }
}

static void RunSerial(void *context, uint32_t count, uint32_t grain,
                      LaiueTaskRangeFunction function, void *jobContext)
{
    if (!context || !function || !count)
        return;
    if (!grain)
        grain = 1u;
    RunBatch(function, jobContext, 0u, count, grain);
}

static void Run(void *context, uint32_t count, uint32_t grain, LaiueTaskRangeFunction function,
                void *jobContext)
{
    ParallelPool *pool = context;
    if (!pool || !function || !count)
        return;
    if (!grain)
        grain = 1u;
    if (count <= grain)
    {
        function(jobContext, 0u, count);
        return;
    }

    PlatformMutexLock(&pool->mutex);
    pool->count = count;
    pool->grain = grain;
    pool->function = function;
    pool->jobContext = jobContext;
    // All earlier claimants have joined the previous dispatch barrier, so an
    // ordinary reset is safe. A claim span never exceeds count, and each of
    // the at most 64 participants overshoots by one claim, so the cursor stays
    // far below INT64_MAX.
    pool->nextIndex = 0;
    pool->remainingWorkers = (int64_t)pool->handle.workerCount;
    // Release so a participant that sees the new generation also sees the job
    // description, the cursor and the barrier counter written just above.
    PlatformAtomicStoreU32Release(&pool->generation, pool->generation + 1u);
    PlatformMutexUnlock(&pool->mutex);
    // Waking after the release keeps the woken workers from immediately
    // blocking on a mutex this thread still holds. A worker that was about to
    // sleep rechecks the generation under the mutex, so nothing is lost.
    PlatformConditionVariableWakeAll(&pool->startCondition);

    uint32_t work = ExecuteRanges(pool);

    // Bounded spin before parking the dispatcher: the workers usually finish
    // within the work the caller just performed, and sleeping would cost a
    // kernel transition on every short dispatch.
    uint64_t spin = 0u;
    uint64_t budget = SpinBudget(work);
    while (spin < budget && TASK_LOAD_RELAXED(&pool->remainingWorkers) != 0)
    {
        PlatformCpuRelax();
        ++spin;
    }

    if (PlatformAtomicLoadI64(&pool->remainingWorkers) != 0)
    {
        PlatformMutexLock(&pool->doneMutex);
        while (PlatformAtomicLoadI64(&pool->remainingWorkers) != 0)
            PlatformConditionVariableWait(&pool->doneCondition, &pool->doneMutex);
        PlatformMutexUnlock(&pool->doneMutex);
    }
    // Every worker left ExecuteRanges before decrementing the counter, so no
    // participant can still read the job. Clearing it keeps a finished
    // dispatch from leaving a dangling caller context behind.
    pool->function = NULL;
    pool->jobContext = NULL;
}

static void DestroyParallel(ParallelPool *pool)
{
    if (pool->handle.workerCount)
    {
        PlatformMutexLock(&pool->mutex);
        pool->stopping = true;
        PlatformConditionVariableWakeAll(&pool->startCondition);
        PlatformMutexUnlock(&pool->mutex);
        for (uint32_t index = 0u; index < pool->handle.workerCount; ++index)
            PlatformThreadJoin(&pool->workers[index]);
    }
    if (pool->doneConditionReady)
        PlatformConditionVariableDestroy(&pool->doneCondition);
    if (pool->startConditionReady)
        PlatformConditionVariableDestroy(&pool->startCondition);
    if (pool->doneMutexReady)
        PlatformMutexDestroy(&pool->doneMutex);
    if (pool->mutexReady)
        PlatformMutexDestroy(&pool->mutex);
    PlatformFree(pool);
}

LaiueTaskPool *LaiueTaskPoolCreate(uint32_t threadCount)
{
    if (threadCount == 0u || threadCount > TASK_MAX_THREADS)
        return NULL;
    if (threadCount == 1u)
        return PlatformAllocate(sizeof(LaiueTaskPool), true);

    const uint32_t workers = threadCount - 1u;
    ParallelPool *pool =
        PlatformAllocate(sizeof(*pool) + (size_t)workers * sizeof(PlatformThread), true);
    if (!pool)
        return NULL;

    pool->mutexReady = PlatformMutexInitialize(&pool->mutex);
    if (!pool->mutexReady)
        goto failed;
    pool->doneMutexReady = PlatformMutexInitialize(&pool->doneMutex);
    if (!pool->doneMutexReady)
        goto failed;
    pool->startConditionReady = PlatformConditionVariableInitialize(&pool->startCondition);
    if (!pool->startConditionReady)
        goto failed;
    pool->doneConditionReady = PlatformConditionVariableInitialize(&pool->doneCondition);
    if (!pool->doneConditionReady)
        goto failed;

    while (pool->handle.workerCount < workers)
    {
        if (!PlatformThreadStart(&pool->workers[pool->handle.workerCount], WorkerEntry, pool))
            goto failed;
        ++pool->handle.workerCount;
    }
    return &pool->handle;
failed:
    DestroyParallel(pool);
    return NULL;
}

void LaiueTaskPoolDestroy(LaiueTaskPool *pool)
{
    if (!pool)
        return;
    if (pool->workerCount)
        DestroyParallel((ParallelPool *)pool);
    else
        PlatformFree(pool);
}

bool LaiueTaskPoolGetExecutor(LaiueTaskPool *pool, LaiueTaskExecutor *outExecutor)
{
    if (pool == NULL || outExecutor == NULL || outExecutor->structSize < sizeof(*outExecutor))
    {
        return false;
    }
    outExecutor->context = pool;
    outExecutor->run = pool->workerCount ? Run : RunSerial;
    return true;
}

uint32_t LaiueTaskLogicalProcessorCount(void)
{
    uint32_t count = PlatformLogicalProcessorCount();
    return count > 0u ? count : 1u;
}
