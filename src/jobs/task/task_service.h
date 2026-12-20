#pragma once

/* The synchronous executor and the optional background queue have
 * independent service tables. Loading the module starts no threads. */

#include "api.h"
#include "mod/module_api.h"
#include "task/task_pool.h"
#include "task/task_queue.h"

#include <stddef.h>
#include <stdint.h>

#define LAIUE_TASK_SERVICE_ABI_VERSION_1 1u
#define LAIUE_TASK_SERVICE_NAME "laiue.jobs"

typedef LaiueTaskPool *(*LaiueTaskCreatePoolFn)(uint32_t threadCount);
typedef void (*LaiueTaskDestroyPoolFn)(LaiueTaskPool *pool);
typedef uint32_t (*LaiueTaskGetExecutorFn)(LaiueTaskPool *pool, LaiueTaskExecutor *outExecutor);
typedef uint32_t (*LaiueTaskLogicalProcessorCountFn)(void);

typedef struct LaiueTaskServiceV1
{
    uint32_t structSize;
    uint32_t abiVersion;
    LaiueTaskCreatePoolFn createPool;
    LaiueTaskDestroyPoolFn destroyPool;
    LaiueTaskGetExecutorFn getExecutor;
    LaiueTaskLogicalProcessorCountFn logicalProcessorCount;
    uintptr_t reserved[8];
} LaiueTaskServiceV1;

#define LAIUE_TASK_QUEUE_SERVICE_NAME "laiue.jobs.queue"
#define LAIUE_TASK_QUEUE_SERVICE_ABI_VERSION_1 1u

typedef struct LaiueTaskQueueServiceV1
{
    uint32_t structSize;
    uint32_t abiVersion;
    LaiueTaskQueue *(*create)(uint32_t workers, uint32_t capacity);
    uint32_t (*submit)(LaiueTaskQueue *, LaiueTaskFunction, void *, uint64_t *);
    uint32_t (*take)(LaiueTaskQueue *, uint64_t, uint32_t *);
    uint32_t (*cancel)(LaiueTaskQueue *, uint64_t);
    void (*stop)(LaiueTaskQueue *);
    void (*destroy)(LaiueTaskQueue *);
    /* Optional V1 extension. Check structSize before accessing. */
    LaiueTaskQueue *(*createWithCompletions)(uint32_t, uint32_t);
    uint32_t (*takeNext)(LaiueTaskQueue *, uint64_t *, uint32_t *);
    /* Optional owner-side shutdown after the completion extension. */
    void (*join)(LaiueTaskQueue *);
} LaiueTaskQueueServiceV1;

#define LAIUE_TASK_QUEUE_SERVICE_V1_BASE_SIZE                                                      \
    ((uint32_t)offsetof(LaiueTaskQueueServiceV1, createWithCompletions))

#define LAIUE_TASK_QUEUE_SERVICE_V1_COMPLETIONS_SIZE                                               \
    ((uint32_t)offsetof(LaiueTaskQueueServiceV1, join))
#define LAIUE_TASK_QUEUE_SERVICE_V1_JOIN_SIZE                                                      \
    ((uint32_t)(offsetof(LaiueTaskQueueServiceV1, join) +                                          \
                sizeof(((LaiueTaskQueueServiceV1 *)0)->join)))

LAIUE_TASK_API const LaiueModuleApiV1 *LaiueTaskGetStaticModuleApiV1(void);
