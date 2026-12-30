#include "logic.h"

/* Try changing this step while the application is running. */
#ifndef LAIUE_DEMO_STEP
#define LAIUE_DEMO_STEP 1
#endif
#ifndef LAIUE_DEMO_GENERATION
#define LAIUE_DEMO_GENERATION 1
#endif

_Static_assert(LAIUE_DEMO_GENERATION >= 1, "Each build needs a positive generation");

typedef struct DemoInstance
{
    const LaiueModuleHostV1 *host;
} DemoInstance;

static uint32_t LAIUE_MODULE_CALL Accept(uint32_t stateVersion, const void *state, uint64_t size)
{
    if (stateVersion != 1u || !state || size != sizeof(DemoState))
        return 0u;
    return LAIUE_DEMO_REJECT ? 0u : 1u;
}

static void LAIUE_MODULE_CALL Tick(DemoState *state)
{
    const int64_t step = LAIUE_DEMO_STEP;
    if (state == NULL || state->ticks == UINT64_MAX ||
        (step > 0 && state->position > INT64_MAX - step) ||
        (step < 0 && state->position < INT64_MIN - step))
        return;
    ++state->ticks;
    state->position += step;
}

static uint32_t LAIUE_MODULE_CALL Create(const LaiueModuleHostV1 *host, void **context)
{
    if (!host || !context || host->abiVersion != LAIUE_MODULE_ABI_VERSION_1 ||
        host->structSize < offsetof(LaiueModuleHostV1, reserved) || !host->allocate ||
        !host->free || !host->publishService)
        return 0u;
    DemoInstance *instance = host->allocate(host->context, sizeof(*instance));
    if (!instance)
        return 0u;
    instance->host = host;
    *context = instance;
    return 1u;
}

static uint32_t LAIUE_MODULE_CALL Start(void *context)
{
    const LaiueModuleHostV1 *host = ((DemoInstance *)context)->host;
    static const DemoLogic logic = {
        .live = {sizeof(DemoLogic), LAIUE_DEMO_ABI, LAIUE_DEMO_GENERATION, Accept}, .tick = Tick};
    const LaiueModuleServiceV1 service = {"sample.logic", LAIUE_DEMO_ABI, &logic, sizeof(logic)};
    return host->publishService(host->context, &service) == LAIUE_MODULE_OK ? 1u : 0u;
}

static void LAIUE_MODULE_CALL Stop(void *context)
{
    /* The host removes owned services during unload. */
    (void)context;
}

static void LAIUE_MODULE_CALL Destroy(void *context)
{
    const LaiueModuleHostV1 *host = ((DemoInstance *)context)->host;
    host->free(host->context, context);
}

LAIUE_MODULE_EXPORT const LaiueModuleApiV1 *LAIUE_MODULE_CALL LaiueModuleGetApiV1(void)
{
    static const char *const services[] = {"sample.logic"};
    static const LaiueModuleApiV1 api = {
        .structSize = sizeof(api),
        .abiVersion = LAIUE_MODULE_ABI_VERSION_1,
        .descriptor = {.structSize = sizeof(LaiueModuleDescriptorV1),
                       .abiVersion = LAIUE_MODULE_ABI_VERSION_1,
                       .id = "sample.logic",
                       .version = "1.0.0",
                       .providesServices = services,
                       .providesCount = 1u},
        .create = Create,
        .start = Start,
        .stop = Stop,
        .destroy = Destroy};
    return &api;
}
