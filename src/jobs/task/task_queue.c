#include "task/task_queue.h"
#include "platform/system.h"

#include <stddef.h>

_Static_assert(LAIUE_TASK_QUEUE_MAX_CAPACITY <= UINT16_MAX, "slot count must fit");

typedef enum JobState
{
    QUEUED,
    RUNNING,
    COMPLETED,
    CANCELLED
} JobState;

typedef struct QueueJob
{
    struct QueueJob *next;
    struct QueueJob *previous;
    LaiueTaskFunction function;
    void *context;
    uint64_t ticket;
    uint32_t result;
    JobState state;
} QueueJob;

typedef struct JobList
{
    QueueJob *head;
    QueueJob *tail;
} JobList;

struct LaiueTaskQueue
{
    PlatformMutex mutex;
    PlatformConditionVariable work;
    JobList ready;
    QueueJob *available;
    JobList pending;
    uint64_t sequence;
    uint32_t capacity;
    uint32_t started;
    uint32_t outstanding;
    bool stopped;
    bool completions;
    uint16_t unused;
};

/* The queue, slots and worker handles share one allocation. */
static QueueJob *Slots(LaiueTaskQueue *queue)
{
    return (QueueJob *)(queue + 1);
}

static PlatformThread *Workers(LaiueTaskQueue *queue)
{
    return (PlatformThread *)(Slots(queue) + queue->capacity);
}

/* A slot uses the same links for the pending and ready lists. Running jobs
 * are on neither. The mutex protects every transition, never the callback. */
static void Append(JobList *list, QueueJob *job)
{
    job->next = NULL;
    job->previous = list->tail;
    if (list->tail)
        list->tail->next = job;
    else
        list->head = job;
    list->tail = job;
}

static void Unlink(JobList *list, QueueJob *job)
{
    if (job->previous)
        job->previous->next = job->next;
    else
        list->head = job->next;
    if (job->next)
        job->next->previous = job->previous;
    else
        list->tail = job->previous;
}

static uint32_t RunQueue(void *context)
{
    LaiueTaskQueue *queue = context;
    PlatformMutexLock(&queue->mutex);
    for (;;)
    {
        while (!queue->pending.head && !queue->stopped)
            PlatformConditionVariableWait(&queue->work, &queue->mutex);
        QueueJob *job = queue->pending.head;
        if (!job)
            break;
        Unlink(&queue->pending, job);
        job->state = RUNNING;
        PlatformMutexUnlock(&queue->mutex);

        const uint32_t result = job->function(job->context);

        PlatformMutexLock(&queue->mutex);
        job->result = result;
        job->state = COMPLETED;
        if (queue->completions)
            Append(&queue->ready, job);
    }
    PlatformMutexUnlock(&queue->mutex);
    return 0u;
}

void LaiueTaskQueueStop(LaiueTaskQueue *queue)
{
    if (!queue)
        return;
    PlatformMutexLock(&queue->mutex);
    queue->stopped = true;
    PlatformConditionVariableWakeAll(&queue->work);
    PlatformMutexUnlock(&queue->mutex);
}

void LaiueTaskQueueJoin(LaiueTaskQueue *queue)
{
    if (!queue || !queue->started)
        return;
    LaiueTaskQueueStop(queue);
    for (uint32_t i = 0u; i < queue->started; ++i)
        PlatformThreadJoin(&Workers(queue)[i]);
    queue->started = 0u;
}

void LaiueTaskQueueDestroy(LaiueTaskQueue *queue)
{
    if (!queue)
        return;
    LaiueTaskQueueJoin(queue);
    PlatformConditionVariableDestroy(&queue->work);
    PlatformMutexDestroy(&queue->mutex);
    PlatformFree(queue);
}

static LaiueTaskQueue *Create(uint32_t workers, uint32_t capacity, bool completions)
{
    if (!workers || workers > LAIUE_TASK_QUEUE_MAX_WORKERS || workers > capacity ||
        capacity > LAIUE_TASK_QUEUE_MAX_CAPACITY)
        return NULL;

    const size_t size =
        sizeof(LaiueTaskQueue) + capacity * sizeof(QueueJob) + workers * sizeof(PlatformThread);
    LaiueTaskQueue *queue = PlatformAllocate(size, false);
    if (!queue)
        return NULL;
    *queue = (LaiueTaskQueue){
        .capacity = capacity, .unused = (uint16_t)capacity, .completions = completions};
    if (!PlatformMutexInitialize(&queue->mutex))
    {
        PlatformFree(queue);
        return NULL;
    }
    if (!PlatformConditionVariableInitialize(&queue->work))
    {
        PlatformMutexDestroy(&queue->mutex);
        PlatformFree(queue);
        return NULL;
    }
    while (queue->started < workers)
    {
        if (!PlatformThreadStart(&Workers(queue)[queue->started], RunQueue, queue))
        {
            LaiueTaskQueueDestroy(queue);
            return NULL;
        }
        ++queue->started;
    }
    return queue;
}

LaiueTaskQueue *LaiueTaskQueueCreate(uint32_t workers, uint32_t capacity)
{
    return Create(workers, capacity, false);
}

LaiueTaskQueue *LaiueTaskQueueCreateWithCompletions(uint32_t workers, uint32_t capacity)
{
    return Create(workers, capacity, true);
}

/* Index in the low bits, monotonically increasing generation above it.
 * Retiring a queue at the generation limit prevents ticket reuse. */
static QueueJob *Find(LaiueTaskQueue *queue, uint64_t ticket)
{
    const uint32_t slot = (uint32_t)(ticket % LAIUE_TASK_QUEUE_MAX_CAPACITY);
    /* Slots below unused have never been initialized. */
    if (!ticket || slot < queue->unused || slot >= queue->capacity ||
        Slots(queue)[slot].ticket != ticket)
        return NULL;
    return &Slots(queue)[slot];
}

uint32_t LaiueTaskQueueSubmit(LaiueTaskQueue *queue, LaiueTaskFunction function, void *context,
                              uint64_t *ticket)
{
    if (!queue || !function || !ticket)
        return LAIUE_TASK_QUEUE_INVALID;
    PlatformMutexLock(&queue->mutex);
    QueueJob *job = queue->available;
    uint32_t status = LAIUE_TASK_QUEUE_OK;
    if (queue->stopped || queue->sequence == UINT64_MAX / LAIUE_TASK_QUEUE_MAX_CAPACITY)
        status = LAIUE_TASK_QUEUE_STOPPED;
    else if (!job && !queue->unused)
        status = LAIUE_TASK_QUEUE_FULL;
    else
    {
        if (job)
            queue->available = job->next;
        else
            job = &Slots(queue)[--queue->unused];
        const uint64_t id =
            ++queue->sequence * LAIUE_TASK_QUEUE_MAX_CAPACITY + (uint32_t)(job - Slots(queue));
        job->function = function;
        job->context = context;
        job->ticket = id;
        job->state = QUEUED;
        Append(&queue->pending, job);
        if (queue->completions)
            ++queue->outstanding;
        *ticket = id;
        PlatformConditionVariableWakeOne(&queue->work);
    }
    PlatformMutexUnlock(&queue->mutex);
    return status;
}

static uint32_t Consume(LaiueTaskQueue *queue, QueueJob *job, uint32_t *result)
{
    if (queue->completions)
    {
        Unlink(&queue->ready, job);
        --queue->outstanding;
    }
    const uint32_t status =
        job->state == CANCELLED ? LAIUE_TASK_QUEUE_CANCELLED : LAIUE_TASK_QUEUE_OK;
    if (status == LAIUE_TASK_QUEUE_OK)
        *result = job->result;
    job->ticket = 0u;
    job->next = queue->available;
    queue->available = job;
    return status;
}

uint32_t LaiueTaskQueueTake(LaiueTaskQueue *queue, uint64_t ticket, uint32_t *result)
{
    if (!queue || !result)
        return LAIUE_TASK_QUEUE_INVALID;
    PlatformMutexLock(&queue->mutex);
    QueueJob *job = Find(queue, ticket);
    uint32_t status = LAIUE_TASK_QUEUE_INVALID;
    if (job)
        status = job->state == QUEUED || job->state == RUNNING ? LAIUE_TASK_QUEUE_PENDING
                                                               : Consume(queue, job, result);
    PlatformMutexUnlock(&queue->mutex);
    return status;
}

uint32_t LaiueTaskQueueTakeNext(LaiueTaskQueue *queue, uint64_t *ticket, uint32_t *result)
{
    if (!queue || !queue->completions || !ticket || !result)
        return LAIUE_TASK_QUEUE_INVALID;
    PlatformMutexLock(&queue->mutex);
    QueueJob *job = queue->ready.head;
    uint32_t status = LAIUE_TASK_QUEUE_PENDING;
    if (job)
    {
        *ticket = job->ticket;
        status = Consume(queue, job, result);
    }
    else if (queue->stopped && !queue->outstanding)
        status = LAIUE_TASK_QUEUE_STOPPED;
    PlatformMutexUnlock(&queue->mutex);
    return status;
}

uint32_t LaiueTaskQueueCancel(LaiueTaskQueue *queue, uint64_t ticket)
{
    if (!queue)
        return LAIUE_TASK_QUEUE_INVALID;
    PlatformMutexLock(&queue->mutex);
    QueueJob *job = Find(queue, ticket);
    uint32_t status = job ? LAIUE_TASK_QUEUE_BUSY : LAIUE_TASK_QUEUE_INVALID;
    if (job && job->state == QUEUED)
    {
        Unlink(&queue->pending, job);
        job->state = CANCELLED;
        if (queue->completions)
            Append(&queue->ready, job);
        status = LAIUE_TASK_QUEUE_OK;
    }
    PlatformMutexUnlock(&queue->mutex);
    return status;
}
