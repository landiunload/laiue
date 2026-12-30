#include "json/json_service.h"
#include "mod/static_service.h"

static const LaiueJsonServiceV1 service = {
    .structSize = sizeof(LaiueJsonServiceV1),
    .abiVersion = LAIUE_JSON_SERVICE_ABI_VERSION_1,
    .init = LaiueJsonInit,
    .beginObject = LaiueJsonBeginObject,
    .beginArray = LaiueJsonBeginArray,
    .end = LaiueJsonEnd,
    .key = LaiueJsonKey,
    .string = LaiueJsonString,
    .boolean = LaiueJsonBoolean,
    .nullValue = LaiueJsonNullValue,
    .i64 = LaiueJsonI64,
    .u64 = LaiueJsonU64,
    .number = LaiueJsonNumber,
    .finish = LaiueJsonFinish,
    .read = LaiueJsonRead,
};

static uint32_t ModuleCreate(const LaiueModuleHostV1 *host, void **outContext)
{
    return PublishStaticService(host, outContext, LAIUE_JSON_SERVICE_NAME,
                                LAIUE_JSON_SERVICE_ABI_VERSION_1, &service, sizeof(service));
}

static const char *const provides[] = {LAIUE_JSON_SERVICE_NAME};
static const LaiueModuleApiV1 api = {
    .structSize = sizeof(LaiueModuleApiV1),
    .abiVersion = LAIUE_MODULE_ABI_VERSION_1,
    .descriptor =
        {
            .structSize = sizeof(LaiueModuleDescriptorV1),
            .abiVersion = LAIUE_MODULE_ABI_VERSION_1,
            .id = LAIUE_JSON_SERVICE_NAME,
            .version = "1.0.0",
            .providesServices = provides,
            .providesCount = 1u,
        },
    .create = ModuleCreate,
    .destroy = DestroyStaticService,
};

const LaiueJsonServiceV1 *LaiueJsonGetStaticServiceV1(void)
{
    return &service;
}

const LaiueModuleApiV1 *LaiueJsonGetStaticModuleApiV1(void)
{
    return &api;
}

#if !defined(LAIUE_STATIC)
LAIUE_MODULE_EXPORT const LaiueModuleApiV1 *LAIUE_MODULE_CALL LaiueModuleGetApiV1(void)
{
    return &api;
}
#endif
