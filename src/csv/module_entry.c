#include "csv/csv_service.h"
#include "mod/static_service.h"

static const LaiueCsvServiceV1 service = {
    .structSize = sizeof(LaiueCsvServiceV1),
    .abiVersion = LAIUE_CSV_SERVICE_ABI_VERSION_1,
    .init = LaiueCsvInit,
    .feed = LaiueCsvFeed,
    .finish = LaiueCsvFinish,
    .writeRow = LaiueCsvWriteRow,
};

static uint32_t ModuleCreate(const LaiueModuleHostV1 *host, void **outContext)
{
    return PublishStaticService(host, outContext, LAIUE_CSV_SERVICE_NAME,
                                LAIUE_CSV_SERVICE_ABI_VERSION_1, &service, sizeof(service));
}

static const char *const provides[] = {LAIUE_CSV_SERVICE_NAME};
static const LaiueModuleApiV1 api = {
    .structSize = sizeof(LaiueModuleApiV1),
    .abiVersion = LAIUE_MODULE_ABI_VERSION_1,
    .descriptor =
        {
            .structSize = sizeof(LaiueModuleDescriptorV1),
            .abiVersion = LAIUE_MODULE_ABI_VERSION_1,
            .id = LAIUE_CSV_SERVICE_NAME,
            .version = "1.0.0",
            .providesServices = provides,
            .providesCount = 1u,
        },
    .create = ModuleCreate,
    .destroy = DestroyStaticService,
};

const LaiueCsvServiceV1 *LaiueCsvGetStaticServiceV1(void)
{
    return &service;
}

const LaiueModuleApiV1 *LaiueCsvGetStaticModuleApiV1(void)
{
    return &api;
}

#if !defined(LAIUE_STATIC)
LAIUE_MODULE_EXPORT const LaiueModuleApiV1 *LAIUE_MODULE_CALL LaiueModuleGetApiV1(void)
{
    return &api;
}
#endif
