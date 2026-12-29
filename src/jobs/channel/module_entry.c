#include "channel/channel_service.h"
#include "mod/static_service.h"

static const LaiueChannelServiceV1 service = {
    .structSize = sizeof(LaiueChannelServiceV1),
    .abiVersion = LAIUE_CHANNEL_SERVICE_ABI_VERSION_1,
    .create = LaiueChannelCreate,
    .destroy = LaiueChannelDestroy,
    .write = LaiueChannelWrite,
    .read = LaiueChannelRead,
};

static uint32_t ModuleCreate(const LaiueModuleHostV1 *host, void **outContext)
{
    return PublishStaticService(host, outContext, LAIUE_CHANNEL_SERVICE_NAME,
                                LAIUE_CHANNEL_SERVICE_ABI_VERSION_1, &service, sizeof(service));
}

static const char *const provides[] = {LAIUE_CHANNEL_SERVICE_NAME};
static const LaiueModuleApiV1 api = {
    .structSize = sizeof(LaiueModuleApiV1),
    .abiVersion = LAIUE_MODULE_ABI_VERSION_1,
    .descriptor =
        {
            .structSize = sizeof(LaiueModuleDescriptorV1),
            .abiVersion = LAIUE_MODULE_ABI_VERSION_1,
            .id = LAIUE_CHANNEL_SERVICE_NAME,
            .version = "1.0.0",
            .providesServices = provides,
            .providesCount = 1u,
        },
    .create = ModuleCreate,
    .destroy = DestroyStaticService,
};

const LaiueChannelServiceV1 *LaiueChannelGetStaticServiceV1(void)
{
    return &service;
}

const LaiueModuleApiV1 *LaiueChannelGetStaticModuleApiV1(void)
{
    return &api;
}

#if !defined(LAIUE_STATIC)
LAIUE_MODULE_EXPORT const LaiueModuleApiV1 *LAIUE_MODULE_CALL LaiueModuleGetApiV1(void)
{
    return &api;
}
#endif
