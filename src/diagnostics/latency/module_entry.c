#include "latency/latency_service.h"
#include "mod/static_service.h"

static const LaiueLatencyServiceV1 service = {
    .structSize = sizeof(LaiueLatencyServiceV1),
    .abiVersion = LAIUE_LATENCY_SERVICE_ABI_VERSION_1,
    .init = LaiueLatencyInit,
    .submit = LaiueLatencySubmit,
    .summarize = LaiueLatencySummarize,
};

static uint32_t ModuleCreate(const LaiueModuleHostV1 *host, void **outContext)
{
    return PublishStaticService(host, outContext, LAIUE_LATENCY_SERVICE_NAME,
                                LAIUE_LATENCY_SERVICE_ABI_VERSION_1, &service, sizeof(service));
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
    .destroy = DestroyStaticService,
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
