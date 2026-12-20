#include "task/task_service.h"

#include "platform/system.h"

typedef struct LaiueTaskModuleState
{
    const LaiueModuleHostV1 *host;
} LaiueTaskModuleState;

static uint32_t GetExecutor(LaiueTaskPool *pool, LaiueTaskExecutor *outExecutor)
{
    return LaiueTaskPoolGetExecutor(pool, outExecutor) ? 1u : 0u;
}

static const LaiueTaskServiceV1 service = {
    .structSize = sizeof(LaiueTaskServiceV1),
    .abiVersion = LAIUE_TASK_SERVICE_ABI_VERSION_1,
    .createPool = LaiueTaskPoolCreate,
    .destroyPool = LaiueTaskPoolDestroy,
    .getExecutor = GetExecutor,
    .logicalProcessorCount = LaiueTaskLogicalProcessorCount,
};

static const LaiueTaskQueueServiceV1 queueService = {
    .structSize = sizeof(LaiueTaskQueueServiceV1),
    .abiVersion = LAIUE_TASK_QUEUE_SERVICE_ABI_VERSION_1,
    .create = LaiueTaskQueueCreate,
    .submit = LaiueTaskQueueSubmit,
    .take = LaiueTaskQueueTake,
    .cancel = LaiueTaskQueueCancel,
    .stop = LaiueTaskQueueStop,
    .destroy = LaiueTaskQueueDestroy,
    .createWithCompletions = LaiueTaskQueueCreateWithCompletions,
    .takeNext = LaiueTaskQueueTakeNext,
    .join = LaiueTaskQueueJoin,
};

static uint32_t ModuleCreate(const LaiueModuleHostV1 *host, void **outContext)
{
    if (host == NULL || outContext == NULL || host->publishService == NULL ||
        host->unpublishService == NULL || host->allocate == NULL || host->free == NULL)
        return 0u;
    *outContext = NULL;
    LaiueTaskModuleState *state =
        (LaiueTaskModuleState *)host->allocate(host->context, sizeof(*state));
    if (state == NULL)
        return 0u;
    state->host = host;
    *outContext = state;
    return 1u;
}

static uint32_t ModuleStart(void *context)
{
    LaiueTaskModuleState *state = (LaiueTaskModuleState *)context;
    LaiueModuleServiceV1 published = {
        .name = LAIUE_TASK_SERVICE_NAME,
        .version = LAIUE_TASK_SERVICE_ABI_VERSION_1,
        .table = &service,
        .tableSize = sizeof(service),
    };
    const LaiueModuleServiceV1 queues = {
        .name = LAIUE_TASK_QUEUE_SERVICE_NAME,
        .version = LAIUE_TASK_QUEUE_SERVICE_ABI_VERSION_1,
        .table = &queueService,
        .tableSize = sizeof(queueService),
    };
    if (!state || !state->host)
        return 0u;
    const LaiueModuleHostV1 *host = state->host;
    if (host->publishService(host->context, &published) != LAIUE_MODULE_OK)
        return 0u;
    if (host->publishService(host->context, &queues) != LAIUE_MODULE_OK)
    {
        (void)host->unpublishService(host->context, LAIUE_TASK_SERVICE_NAME);
        return 0u;
    }
    return 1u;
}

static void ModuleStop(void *context)
{
    LaiueTaskModuleState *state = (LaiueTaskModuleState *)context;
    if (state != NULL && state->host != NULL && state->host->unpublishService != NULL)
    {
        (void)state->host->unpublishService(state->host->context, LAIUE_TASK_QUEUE_SERVICE_NAME);
        (void)state->host->unpublishService(state->host->context, LAIUE_TASK_SERVICE_NAME);
    }
}

static void ModuleDestroy(void *context)
{
    LaiueTaskModuleState *state = (LaiueTaskModuleState *)context;
    if (state != NULL)
    {
        const LaiueModuleHostV1 *host = state->host;
        state->host = NULL;
        if (host != NULL && host->free != NULL)
            host->free(host->context, state);
    }
}

static const char *const provides[] = {LAIUE_TASK_SERVICE_NAME, LAIUE_TASK_QUEUE_SERVICE_NAME};

static const LaiueModuleApiV1 api = {
    .structSize = sizeof(LaiueModuleApiV1),
    .abiVersion = LAIUE_MODULE_ABI_VERSION_1,
    .descriptor =
        {
            .structSize = sizeof(LaiueModuleDescriptorV1),
            .abiVersion = LAIUE_MODULE_ABI_VERSION_1,
            .id = "laiue.task",
            .version = "1.0.0",
            .providesServices = provides,
            .providesCount = 2u,
        },
    .create = ModuleCreate,
    .start = ModuleStart,
    .stop = ModuleStop,
    .destroy = ModuleDestroy,
};

const LaiueModuleApiV1 *LaiueTaskGetStaticModuleApiV1(void)
{
    return &api;
}

#if !defined(LAIUE_STATIC)
LAIUE_MODULE_EXPORT const LaiueModuleApiV1 *LAIUE_MODULE_CALL LaiueModuleGetApiV1(void)
{
    return &api;
}
#endif
