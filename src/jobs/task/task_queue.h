#pragma once

#include "api.h"
#include <stdint.h>

typedef struct LaiueTaskQueue LaiueTaskQueue;
typedef uint32_t (*LaiueTaskFunction)(void *context);

#define LAIUE_TASK_QUEUE_OK 0u
#define LAIUE_TASK_QUEUE_INVALID 1u
#define LAIUE_TASK_QUEUE_FULL 2u
#define LAIUE_TASK_QUEUE_PENDING 3u
#define LAIUE_TASK_QUEUE_BUSY 4u
#define LAIUE_TASK_QUEUE_CANCELLED 5u
#define LAIUE_TASK_QUEUE_STOPPED 6u
#define LAIUE_TASK_QUEUE_MAX_WORKERS 64u
#define LAIUE_TASK_QUEUE_MAX_CAPACITY 4096u

/* Explicit background threads, 1 <= workers <= capacity. A single worker
 * guarantees FIFO execution. Capacity includes unconsumed results. */
LAIUE_TASK_API LaiueTaskQueue *LaiueTaskQueueCreate(uint32_t workers, uint32_t capacity);

/* Opt in to tracking publication order for TakeNext, with the same limits. */
LAIUE_TASK_API LaiueTaskQueue *LaiueTaskQueueCreateWithCompletions(uint32_t workers,
                                                                   uint32_t capacity);

/* These calls may run concurrently. They never wait for a callback or for
 * free space. On success retain the callback, context and provider until
 * Take or TakeNext consumes the ticket or Join or Destroy returns. Tickets are queue-local. */
LAIUE_TASK_API uint32_t LaiueTaskQueueSubmit(LaiueTaskQueue *queue, LaiueTaskFunction function,
                                             void *context, uint64_t *ticket);
/* PENDING keeps the ticket. OK writes the callback's result and consumes
 * the ticket. CANCELLED consumes it without changing result. */
LAIUE_TASK_API uint32_t LaiueTaskQueueTake(LaiueTaskQueue *queue, uint64_t ticket,
                                           uint32_t *result);
/* Requires CreateWithCompletions. Returns INVALID on a plain queue.
 * Consume the oldest published completion or cancellation in O(1), even
 * if an earlier submission is still running. OK writes both outputs,
 * CANCELLED writes only ticket. PENDING means no result is ready. STOPPED
 * means Stop was called and all tickets have been consumed. Take and
 * TakeNext share ownership: only one caller can consume each result. */
LAIUE_TASK_API uint32_t LaiueTaskQueueTakeNext(LaiueTaskQueue *queue, uint64_t *ticket,
                                               uint32_t *result);
/* Cancel only queued work. Running or completed jobs return BUSY. */
LAIUE_TASK_API uint32_t LaiueTaskQueueCancel(LaiueTaskQueue *queue, uint64_t ticket);
/* Stop rejects new work and drains accepted jobs in the background. */
LAIUE_TASK_API void LaiueTaskQueueStop(LaiueTaskQueue *queue);
/* Owner only, never from a callback on this queue. Stop accepting work
 * and wait for all workers, preserving results for Take and TakeNext.
 * May block indefinitely. Repeated calls and NULL are harmless. Do not
 * overlap Join with another Join or Destroy. */
LAIUE_TASK_API void LaiueTaskQueueJoin(LaiueTaskQueue *queue);
/* Exclusive owner only, never from a callback on this queue. Stops and
 * joins all workers, discarding unconsumed results. NULL is harmless. */
LAIUE_TASK_API void LaiueTaskQueueDestroy(LaiueTaskQueue *queue);
