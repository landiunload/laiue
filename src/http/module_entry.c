#include "http/http_service.h"

static const LaiueHttpServiceV1 service = {
    .structSize = sizeof(LaiueHttpServiceV1),
    .abiVersion = LAIUE_HTTP_SERVICE_ABI_VERSION_1,
    .open = LaiueHttpOpen,
    .port = LaiueHttpPort,
    .poll = LaiueHttpPoll,
    .reply = LaiueHttpReply,
    .cancel = LaiueHttpCancel,
    .close = LaiueHttpClose,
    .header = LaiueHttpHeader,
    .replyTyped = LaiueHttpReplyTyped,
    .openPool = LaiueHttpOpenPool,
};

typedef struct HttpModuleState
{
    const LaiueModuleHostV1 *host;
} HttpModuleState;

static uint32_t ModuleCreate(const LaiueModuleHostV1 *host, void **outContext)
{
    if (host == NULL || outContext == NULL || host->publishService == NULL ||
        host->unpublishService == NULL || host->allocate == NULL || host->free == NULL)
        return 0u;
    *outContext = NULL;
    HttpModuleState *state = host->allocate(host->context, sizeof(*state));
    if (state == NULL)
        return 0u;
    state->host = host;
    *outContext = state;
    return 1u;
}

static uint32_t ModuleStart(void *context)
{
    HttpModuleState *state = context;
    const LaiueModuleServiceV1 published = {
        .name = LAIUE_HTTP_SERVICE_NAME,
        .version = LAIUE_HTTP_SERVICE_ABI_VERSION_1,
        .table = &service,
        .tableSize = sizeof(service),
    };
    return state != NULL && state->host != NULL &&
                   state->host->publishService(state->host->context, &published) == LAIUE_MODULE_OK
               ? 1u
               : 0u;
}

static void ModuleStop(void *context)
{
    HttpModuleState *state = context;
    if (state != NULL && state->host != NULL)
        (void)state->host->unpublishService(state->host->context, LAIUE_HTTP_SERVICE_NAME);
}

static void ModuleDestroy(void *context)
{
    HttpModuleState *state = context;
    if (state == NULL)
        return;
    const LaiueModuleHostV1 *host = state->host;
    state->host = NULL;
    if (host != NULL)
        host->free(host->context, state);
}

static const char *const provides[] = {LAIUE_HTTP_SERVICE_NAME};

static const LaiueModuleApiV1 api = {
    .structSize = sizeof(LaiueModuleApiV1),
    .abiVersion = LAIUE_MODULE_ABI_VERSION_1,
    .descriptor =
        {
            .structSize = sizeof(LaiueModuleDescriptorV1),
            .abiVersion = LAIUE_MODULE_ABI_VERSION_1,
            .id = "laiue.http",
            .version = "1.0.0",
            .providesServices = provides,
            .providesCount = 1u,
        },
    .create = ModuleCreate,
    .start = ModuleStart,
    .stop = ModuleStop,
    .destroy = ModuleDestroy,
};

const LaiueHttpServiceV1 *LaiueHttpGetStaticServiceV1(void)
{
    return &service;
}

const LaiueModuleApiV1 *LaiueHttpGetStaticModuleApiV1(void)
{
    return &api;
}

#if !defined(LAIUE_STATIC)
LAIUE_MODULE_EXPORT const LaiueModuleApiV1 *LAIUE_MODULE_CALL LaiueModuleGetApiV1(void)
{
    return &api;
}
#endif
