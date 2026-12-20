#include "mod/worker_internal.h"
#include "platform/system.h"

#include <string.h>

#if !defined(LAIUE_NO_PROCESS_WORKER)
#define WORKER_REQUEST_V1 UINT32_C(0x4C575101)
#define WORKER_REPLY_V1 UINT32_C(0x4C575201)

_Static_assert(sizeof(((PlatformWorkerPacket *)0)->bytes) == LAIUE_WORKER_CAPACITY,
               "worker transport capacity mismatch");
_Static_assert(PLATFORM_WORKER_OK == LAIUE_WORKER_OK &&
                   PLATFORM_WORKER_LAUNCH_FAILED == LAIUE_WORKER_LAUNCH_FAILED &&
                   PLATFORM_WORKER_FAILED == LAIUE_WORKER_FAILED &&
                   PLATFORM_WORKER_TIMEOUT == LAIUE_WORKER_TIMEOUT &&
                   PLATFORM_WORKER_PROTOCOL == LAIUE_WORKER_PROTOCOL &&
                   PLATFORM_WORKER_IO_ERROR == LAIUE_WORKER_IO_ERROR,
               "worker status mismatch");

typedef struct WorkerHandler
{
    LaiueWorkerHandlerV1 handle;
    void *context;
} WorkerHandler;

static void HandleRequest(PlatformWorkerPacket *packet, void *context)
{
    WorkerHandler *worker = context;
    const uint32_t marker = packet->marker;
    packet->marker = 0u;
    if (marker != WORKER_REQUEST_V1 || packet->size > LAIUE_WORKER_CAPACITY ||
        packet->attempt == 0u || packet->attempt > LAIUE_WORKER_MAX_RETRIES + 1u)
        return;
    packet->code = worker->handle(worker->context, packet->attempt, packet->bytes, &packet->size);
    if (packet->code != 0u)
        packet->size = 0u;
    packet->marker = WORKER_REPLY_V1;
}
#endif

int LaiueWorkerServeV1(int argc, char **argv, LaiueWorkerHandlerV1 handler, void *context)
{
#if defined(LAIUE_NO_PROCESS_WORKER)
    (void)argc;
    (void)argv;
    (void)handler;
    (void)context;
    return LAIUE_WORKER_UNSUPPORTED;
#else
    if (handler == NULL || argc < 1 || argv == NULL)
        return LAIUE_WORKER_INVALID_ARGUMENT;
    WorkerHandler worker = {handler, context};
    return (int)PlatformWorkerServe(argc, argv, HandleRequest, &worker);
#endif
}

static bool ValidRequest(const void *input, uint32_t size, uint32_t timeoutMs, uint32_t retries)
{
    return (size == 0u || input != NULL) && size <= LAIUE_WORKER_CAPACITY &&
           retries <= LAIUE_WORKER_MAX_RETRIES && timeoutMs != 0u && timeoutMs != UINT32_MAX;
}

#if !defined(LAIUE_NO_PROCESS_WORKER)
/* One-shot and pooled calls share validation and replay semantics. The slot's
 * input may occupy result->bytes, so publish a reply only after the last try. */
LaiueWorkerStatus LaiueWorkerExecute(const wchar_t *executable, const void *input, uint32_t size,
                                     uint32_t timeoutMs, uint32_t retries,
                                     LaiueWorkerResultV1 *result, PlatformWorkerPacket *packet,
                                     PlatformWorkerSession **session)
{
    LaiueWorkerStatus status;
    do
    {
        memset(packet, 0, sizeof(*packet));
        packet->marker = WORKER_REQUEST_V1;
        packet->attempt = ++result->attempts;
        packet->size = size;
        if (size != 0u)
            memcpy(packet->bytes, input, size);
        status = session == NULL ? PlatformWorkerRun(executable, timeoutMs, packet)
                                 : PlatformWorkerExchange(session, executable, timeoutMs, packet);
        if (status == LAIUE_WORKER_OK)
        {
            if (packet->marker == WORKER_REPLY_V1 && packet->attempt == result->attempts &&
                packet->size <= LAIUE_WORKER_CAPACITY && (packet->code == 0u || packet->size == 0u))
            {
                result->code = packet->code;
                result->size = packet->size;
                memcpy(result->bytes, packet->bytes, packet->size);
                return LAIUE_WORKER_OK;
            }
            status = LAIUE_WORKER_PROTOCOL;
        }
        if (session != NULL)
        {
            PlatformWorkerClose(*session);
            *session = NULL;
        }
    } while ((status == LAIUE_WORKER_FAILED || status == LAIUE_WORKER_TIMEOUT) &&
             result->attempts <= retries);
    return status;
}
#endif

LaiueWorkerStatus LaiueWorkerRunV1(const wchar_t *executable, const void *input, uint32_t size,
                                   uint32_t timeoutMs, uint32_t retries,
                                   LaiueWorkerResultV1 *result)
{
    if (result == NULL)
        return LAIUE_WORKER_INVALID_ARGUMENT;
    result->attempts = 0u;
    result->code = 0u;
    result->size = 0u;
    if (executable == NULL || executable[0] == L'\0' ||
        !ValidRequest(input, size, timeoutMs, retries))
        return LAIUE_WORKER_INVALID_ARGUMENT;
#if defined(LAIUE_NO_PROCESS_WORKER)
    return LAIUE_WORKER_UNSUPPORTED;
#else
    PlatformWorkerPacket *packet = PlatformAllocate(sizeof(*packet), false);
    if (packet == NULL)
        return LAIUE_WORKER_OUT_OF_MEMORY;
    const LaiueWorkerStatus status =
        LaiueWorkerExecute(executable, input, size, timeoutMs, retries, result, packet, NULL);
    PlatformFree(packet);
    return status;
#endif
}

typedef struct WorkerJob
{
    struct WorkerJob *next;
    uint64_t ticket;
    uint32_t size;
    uint32_t timeoutMs;
    uint32_t retries;
    LaiueWorkerStatus status;
    bool running;
    LaiueWorkerResultV1 result;
} WorkerJob;

typedef struct PoolWorker
{
    PlatformThread thread;
    LaiueWorkerPool *pool;
    PlatformWorkerPacket packet;
} PoolWorker;

struct LaiueWorkerPool
{
    PlatformMutex mutex;
    PlatformConditionVariable work;
    PlatformConditionVariable completed;
    bool stopping;
    uint32_t started;
    PoolWorker *workers;
    uint32_t capacity;
    uint64_t sequence;
    WorkerJob *slots;
    WorkerJob *available;
    WorkerJob *head;
    WorkerJob *tail;
    wchar_t executable[LAIUE_PLATFORM_PATH_CAPACITY];
};

#if !defined(LAIUE_NO_PROCESS_WORKER)
static uint32_t ProcessJobs(void *context)
{
    PoolWorker *worker = context;
    LaiueWorkerPool *pool = worker->pool;
    PlatformWorkerSession *session = NULL;
    PlatformMutexLock(&pool->mutex);
    for (;;)
    {
        while (!pool->stopping && pool->head == NULL)
            PlatformConditionVariableWait(&pool->work, &pool->mutex);
        if (pool->stopping)
            break;
        WorkerJob *job = pool->head;
        pool->head = job->next;
        if (pool->head == NULL)
            pool->tail = NULL;
        job->running = true;
        PlatformMutexUnlock(&pool->mutex);

        const LaiueWorkerStatus status =
            LaiueWorkerExecute(pool->executable, job->result.bytes, job->size, job->timeoutMs,
                               job->retries, &job->result, &worker->packet, &session);

        PlatformMutexLock(&pool->mutex);
        job->status = status;
        job->running = false;
        /* Waiters can be interested in different tickets. */
        PlatformConditionVariableWakeAll(&pool->completed);
    }
    PlatformMutexUnlock(&pool->mutex);
    PlatformWorkerClose(session);
    return 0u;
}
#endif

void LaiueWorkerPoolDestroyV1(LaiueWorkerPool *pool)
{
    if (pool == NULL)
        return;
    PlatformMutexLock(&pool->mutex);
    pool->stopping = true;
    PlatformConditionVariableWakeAll(&pool->work);
    PlatformMutexUnlock(&pool->mutex);
    for (uint32_t i = 0u; i < pool->started; ++i)
        PlatformThreadJoin(&pool->workers[i].thread);
    PlatformConditionVariableDestroy(&pool->completed);
    PlatformConditionVariableDestroy(&pool->work);
    PlatformMutexDestroy(&pool->mutex);
    PlatformFree(pool->workers);
    PlatformFree(pool->slots);
    PlatformFree(pool);
}

LaiueWorkerStatus LaiueWorkerPoolCreateV1(const wchar_t *executable, uint32_t workers,
                                          uint32_t capacity, LaiueWorkerPool **outPool)
{
    if (outPool == NULL)
        return LAIUE_WORKER_INVALID_ARGUMENT;
    *outPool = NULL;
    if (executable == NULL || executable[0] == L'\0' || workers == 0u || workers > capacity ||
        workers > LAIUE_WORKER_MAX_PROCESSES || capacity > LAIUE_WORKER_MAX_CAPACITY)
        return LAIUE_WORKER_INVALID_ARGUMENT;
#if defined(LAIUE_NO_PROCESS_WORKER)
    return LAIUE_WORKER_UNSUPPORTED;
#else
    uint32_t length = 0u;
    while (length < LAIUE_PLATFORM_PATH_CAPACITY && executable[length] != L'\0')
        ++length;
    if (length == LAIUE_PLATFORM_PATH_CAPACITY)
        return LAIUE_WORKER_INVALID_ARGUMENT;
    LaiueWorkerPool *pool = PlatformAllocate(sizeof(*pool), true);
    if (pool == NULL)
        return LAIUE_WORKER_OUT_OF_MEMORY;
    if (!PlatformMutexInitialize(&pool->mutex))
        goto fail;
    if (!PlatformConditionVariableInitialize(&pool->work))
        goto failMutex;
    if (!PlatformConditionVariableInitialize(&pool->completed))
        goto failWork;

    memcpy(pool->executable, executable, (length + 1u) * sizeof(*executable));
    pool->capacity = capacity;
    pool->slots = PlatformAllocate(capacity * sizeof(*pool->slots), true);
    pool->workers = PlatformAllocate(workers * sizeof(*pool->workers), true);
    if (pool->slots == NULL || pool->workers == NULL)
    {
        LaiueWorkerPoolDestroyV1(pool);
        return LAIUE_WORKER_OUT_OF_MEMORY;
    }
    for (uint32_t i = 0u; i < capacity; ++i)
    {
        pool->slots[i].next = pool->available;
        pool->available = &pool->slots[i];
    }
    for (uint32_t i = 0u; i < workers; ++i)
    {
        PoolWorker *worker = &pool->workers[i];
        worker->pool = pool;
        if (!PlatformThreadStart(&worker->thread, ProcessJobs, worker))
        {
            LaiueWorkerPoolDestroyV1(pool);
            return LAIUE_WORKER_IO_ERROR;
        }
        ++pool->started;
    }
    *outPool = pool;
    return LAIUE_WORKER_OK;

failWork:
    PlatformConditionVariableDestroy(&pool->work);
failMutex:
    PlatformMutexDestroy(&pool->mutex);
fail:
    PlatformFree(pool);
    return LAIUE_WORKER_IO_ERROR;
#endif
}

/* The low bits address a slot, the sequence rejects stale tickets after
 * reuse. All slot state is protected by the mutex except the result buffer
 * while it belongs exclusively to a running worker. */
static WorkerJob *FindJob(const LaiueWorkerPool *pool, uint64_t ticket)
{
    const uint32_t index = (uint32_t)(ticket % LAIUE_WORKER_MAX_CAPACITY);
    if (ticket == 0u || index >= pool->capacity || pool->slots[index].ticket != ticket)
        return NULL;
    return &pool->slots[index];
}

LaiueWorkerStatus LaiueWorkerPoolSubmitV1(LaiueWorkerPool *pool, const void *input, uint32_t size,
                                          uint32_t timeoutMs, uint32_t retries, uint64_t *ticket)
{
    if (pool == NULL || ticket == NULL || !ValidRequest(input, size, timeoutMs, retries))
        return LAIUE_WORKER_INVALID_ARGUMENT;
    PlatformMutexLock(&pool->mutex);
    WorkerJob *job = pool->available;
    if (job == NULL)
    {
        PlatformMutexUnlock(&pool->mutex);
        return LAIUE_WORKER_FULL;
    }
    pool->available = job->next;
    job->next = NULL;
    job->size = size;
    job->timeoutMs = timeoutMs;
    job->retries = retries;
    job->status = LAIUE_WORKER_PENDING;
    job->result.attempts = 0u;
    job->result.size = 0u;
    job->result.code = 0u;
    if (size != 0u)
        memcpy(job->result.bytes, input, size);
    pool->sequence += LAIUE_WORKER_MAX_CAPACITY;
    if (pool->sequence == 0u)
        pool->sequence = LAIUE_WORKER_MAX_CAPACITY;
    job->ticket = pool->sequence + (uint32_t)(job - pool->slots);
    *ticket = job->ticket;
    if (pool->tail != NULL)
        pool->tail->next = job;
    else
        pool->head = job;
    pool->tail = job;
    PlatformConditionVariableWakeOne(&pool->work);
    PlatformMutexUnlock(&pool->mutex);
    return LAIUE_WORKER_OK;
}

LaiueWorkerStatus LaiueWorkerPoolTakeV1(LaiueWorkerPool *pool, uint64_t ticket, uint32_t wait,
                                        LaiueWorkerResultV1 *result)
{
    if (pool == NULL || result == NULL)
        return LAIUE_WORKER_INVALID_ARGUMENT;
    PlatformMutexLock(&pool->mutex);
    WorkerJob *job = FindJob(pool, ticket);
    while (job != NULL && job->status == LAIUE_WORKER_PENDING && wait != 0u)
    {
        PlatformConditionVariableWait(&pool->completed, &pool->mutex);
        job = FindJob(pool, ticket);
    }
    const LaiueWorkerStatus status = job == NULL ? LAIUE_WORKER_INVALID_ARGUMENT : job->status;
    if (job != NULL && status != LAIUE_WORKER_PENDING)
    {
        memcpy(result, &job->result, offsetof(LaiueWorkerResultV1, bytes) + job->result.size);
        job->ticket = 0u;
        job->next = pool->available;
        pool->available = job;
    }
    PlatformMutexUnlock(&pool->mutex);
    return status;
}

LaiueWorkerStatus LaiueWorkerPoolCancelV1(LaiueWorkerPool *pool, uint64_t ticket)
{
    if (pool == NULL)
        return LAIUE_WORKER_INVALID_ARGUMENT;
    PlatformMutexLock(&pool->mutex);
    WorkerJob *job = FindJob(pool, ticket);
    LaiueWorkerStatus status = job == NULL ? LAIUE_WORKER_INVALID_ARGUMENT : LAIUE_WORKER_BUSY;
    if (job != NULL && job->status == LAIUE_WORKER_PENDING && !job->running)
    {
        WorkerJob *previous = NULL;
        for (WorkerJob *entry = pool->head; entry != job; entry = entry->next)
            previous = entry;
        if (previous != NULL)
            previous->next = job->next;
        else
            pool->head = job->next;
        if (pool->tail == job)
            pool->tail = previous;
        job->status = LAIUE_WORKER_CANCELLED;
        PlatformConditionVariableWakeAll(&pool->completed);
        status = LAIUE_WORKER_OK;
    }
    PlatformMutexUnlock(&pool->mutex);
    return status;
}
