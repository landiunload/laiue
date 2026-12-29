#include "latency/latency_service.h"

static const LaiueLatencyServiceV1 service = {
    .structSize = sizeof(LaiueLatencyServiceV1),
    .abiVersion = LAIUE_LATENCY_SERVICE_ABI_VERSION_1,
    .init = LaiueLatencyInit,
    .submit = LaiueLatencySubmit,
    .summarize = LaiueLatencySummarize,
};

/* The table has static storage. Only the host owns a registration, which
 * it removes on unload. Each caller supplies its own measurement window. */
static uint32_t ModuleCreate(const LaiueModuleHostV1 *host, void **outContext)
{
    if (outContext == NULL)
        return 0u;
    *outContext = NULL;
    if (host == NULL ||
        host->structSize <
            offsetof(LaiueModuleHostV1, publishService) + sizeof(host->publishService) ||
        host->abiVersion != LAIUE_MODULE_ABI_VERSION_1 || host->publishService == NULL)
        return 0u;
    const LaiueModuleServiceV1 published = {
        .name = LAIUE_LATENCY_SERVICE_NAME,
        .version = LAIUE_LATENCY_SERVICE_ABI_VERSION_1,
        .table = &service,
        .tableSize = sizeof(service),
    };
    return host->publishService(host->context, &published) == LAIUE_MODULE_OK;
}

static void ModuleDestroy(void *context)
{
    (void)context;
}

static const char *const provides[] = {LAIUE_LATENCY_SERVICE_NAME};
static const LaiueModuleApiV1 api = {
    .structSize = sizeof(LaiueModuleApiV1),
    .abiVersion = LAIUE_MODULE_ABI_VERSION_1,
    .descriptor =
        {
            .structSize = sizeof(LaiueModuleDescriptorV1),
            .abiVersion = LAIUE_MODULE_ABI_VERSION_1,
            .id = LAIUE_LATENCY_SERVICE_NAME,
            .version = "1.0.0",
            .providesServices = provides,
            .providesCount = 1u,
        },
    .create = ModuleCreate,
    .destroy = ModuleDestroy,
};

const LaiueLatencyServiceV1 *LaiueLatencyGetStaticServiceV1(void)
{
    return &service;
}

const LaiueModuleApiV1 *LaiueLatencyGetStaticModuleApiV1(void)
{
    return &api;
}

#if !defined(LAIUE_STATIC)
LAIUE_MODULE_EXPORT const LaiueModuleApiV1 *LAIUE_MODULE_CALL LaiueModuleGetApiV1(void)
{
    return &api;
}
#endif
