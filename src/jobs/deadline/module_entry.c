#include "deadline/deadline_service.h"
#include "mod/static_service.h"

static const LaiueDeadlineServiceV1 service = {
    .structSize = sizeof(LaiueDeadlineServiceV1),
    .abiVersion = LAIUE_DEADLINE_SERVICE_ABI_VERSION_1,
    .init = LaiueDeadlineInit,
    .arm = LaiueDeadlineArm,
    .cancel = LaiueDeadlineCancel,
    .peek = LaiueDeadlinePeek,
    .popDue = LaiueDeadlinePopDue,
};

static uint32_t ModuleCreate(const LaiueModuleHostV1 *host, void **outContext)
{
    return PublishStaticService(host, outContext, LAIUE_DEADLINE_SERVICE_NAME,
                                LAIUE_DEADLINE_SERVICE_ABI_VERSION_1, &service, sizeof(service));
}

static const char *const provides[] = {LAIUE_DEADLINE_SERVICE_NAME};
static const LaiueModuleApiV1 api = {
    .structSize = sizeof(LaiueModuleApiV1),
    .abiVersion = LAIUE_MODULE_ABI_VERSION_1,
    .descriptor =
        {
            .structSize = sizeof(LaiueModuleDescriptorV1),
            .abiVersion = LAIUE_MODULE_ABI_VERSION_1,
            .id = LAIUE_DEADLINE_SERVICE_NAME,
            .version = "1.0.0",
            .providesServices = provides,
            .providesCount = 1u,
        },
    .create = ModuleCreate,
    .destroy = DestroyStaticService,
};

const LaiueDeadlineServiceV1 *LaiueDeadlineGetStaticServiceV1(void)
{
    return &service;
}

const LaiueModuleApiV1 *LaiueDeadlineGetStaticModuleApiV1(void)
{
    return &api;
}

#if !defined(LAIUE_STATIC)
LAIUE_MODULE_EXPORT const LaiueModuleApiV1 *LAIUE_MODULE_CALL LaiueModuleGetApiV1(void)
{
    return &api;
}
#endif
