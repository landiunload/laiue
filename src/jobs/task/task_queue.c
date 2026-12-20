#include "task/task_queue.h"
#include "platform/system.h"

#include <stddef.h>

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

struct LaiueTaskQueue
{
    PlatformMutex mutex;
    PlatformConditionVariable work;
    PlatformThread *workers;
    QueueJob *slots;
    QueueJob *available;
    QueueJob *head;
    QueueJob *tail;
    uint64_t sequence;
    uint32_t capacity;
    uint32_t started;
    bool stopped;
};

/* A slot stays occupied while running and until its result is taken.
 * The mutex protects both lists and every transition between states. */
static void Unlink(LaiueTaskQueue *queue, QueueJob *job)
{
    if (job->previous)
        job->previous->next = job->next;
    else
        queue->head = job->next;
    if (job->next)
        job->next->previous = job->previous;
    else
        queue->tail = job->previous;
}

static uint32_t RunQueue(void *context)
{
    LaiueTaskQueue *queue = context;
    PlatformMutexLock(&queue->mutex);
    for (;;)
    {
        while (!queue->head && !queue->stopped)
            PlatformConditionVariableWait(&queue->work, &queue->mutex);
        QueueJob *job = queue->head;
        if (!job)
            break;
        Unlink(queue, job);
        job->state = RUNNING;
        PlatformMutexUnlock(&queue->mutex);

        const uint32_t result = job->function(job->context);

        PlatformMutexLock(&queue->mutex);
        job->result = result;
        job->state = COMPLETED;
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

void LaiueTaskQueueDestroy(LaiueTaskQueue *queue)
{
    if (!queue)
        return;
    LaiueTaskQueueStop(queue);
    for (uint32_t i = 0u; i < queue->started; ++i)
        PlatformThreadJoin(&queue->workers[i]);
    PlatformConditionVariableDestroy(&queue->work);
    PlatformMutexDestroy(&queue->mutex);
    PlatformFree(queue);
}

LaiueTaskQueue *LaiueTaskQueueCreate(uint32_t workers, uint32_t capacity)
{
    if (!workers || workers > LAIUE_TASK_QUEUE_MAX_WORKERS || workers > capacity ||
        capacity > LAIUE_TASK_QUEUE_MAX_CAPACITY)
        return NULL;

    const size_t size =
        sizeof(LaiueTaskQueue) + capacity * sizeof(QueueJob) + workers * sizeof(PlatformThread);
    LaiueTaskQueue *queue = PlatformAllocate(size, true);
    if (!queue)
        return NULL;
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
    queue->capacity = capacity;
    queue->slots = (QueueJob *)(queue + 1);
    queue->workers = (PlatformThread *)(queue->slots + capacity);
    for (uint32_t i = 0u; i < capacity; ++i)
    {
        queue->slots[i].next = queue->available;
        queue->available = &queue->slots[i];
    }
    while (queue->started < workers)
    {
        if (!PlatformThreadStart(&queue->workers[queue->started], RunQueue, queue))
        {
            LaiueTaskQueueDestroy(queue);
            return NULL;
        }
        ++queue->started;
    }
    return queue;
}

/* Index in the low bits, monotonically increasing generation above it.
 * Retiring a queue at the generation limit prevents ticket reuse. */
static QueueJob *Find(const LaiueTaskQueue *queue, uint64_t ticket)
{
    const uint32_t slot = (uint32_t)(ticket % LAIUE_TASK_QUEUE_MAX_CAPACITY);
    if (!ticket || slot >= queue->capacity || queue->slots[slot].ticket != ticket)
        return NULL;
    return &queue->slots[slot];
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
    else if (!job)
        status = LAIUE_TASK_QUEUE_FULL;
    else
    {
        queue->available = job->next;
        const uint64_t id =
            ++queue->sequence * LAIUE_TASK_QUEUE_MAX_CAPACITY + (uint32_t)(job - queue->slots);
        *job = (QueueJob){.previous = queue->tail,
                          .function = function,
                          .context = context,
                          .ticket = id,
                          .state = QUEUED};
        if (queue->tail)
            queue->tail->next = job;
        else
            queue->head = job;
        queue->tail = job;
        *ticket = id;
        PlatformConditionVariableWakeOne(&queue->work);
    }
    PlatformMutexUnlock(&queue->mutex);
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
    {
        if (job->state == QUEUED || job->state == RUNNING)
            status = LAIUE_TASK_QUEUE_PENDING;
        else
        {
            status = job->state == CANCELLED ? LAIUE_TASK_QUEUE_CANCELLED : LAIUE_TASK_QUEUE_OK;
            if (status == LAIUE_TASK_QUEUE_OK)
                *result = job->result;
            *job = (QueueJob){.next = queue->available};
            queue->available = job;
        }
    }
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
        Unlink(queue, job);
        job->state = CANCELLED;
        status = LAIUE_TASK_QUEUE_OK;
    }
    PlatformMutexUnlock(&queue->mutex);
    return status;
}
