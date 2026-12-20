/* Installed SDK fixture. No link to the app or the engine. */
#include "fault_service.h"
#include "mod/module_api.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <signal.h>
#include <unistd.h>
#endif

static uint32_t counter;
static const LaiueModuleHostV1 *owner;

static uint32_t Next(uint8_t command)
{
    /* Die inside the shared library, without a crash dialog or a core dump. */
    if (command == '!')
    {
#if defined(_WIN32)
        TerminateProcess(GetCurrentProcess(), 37u);
#else
        raise(SIGKILL);
#endif
        return 0u;
    }
    if (command == 'p')
    {
#if defined(_WIN32)
        return GetCurrentProcessId();
#else
        return (uint32_t)getpid();
#endif
    }
    return ++counter;
}

static uint32_t LAIUE_MODULE_CALL Create(const LaiueModuleHostV1 *host, void **context)
{
    owner = host;
    counter = 0u;
    *context = &counter;
    return 1u;
}

static uint32_t LAIUE_MODULE_CALL Start(void *context)
{
    (void)context;
    static const CounterService table = {sizeof(table), 1u, Next};
    const LaiueModuleServiceV1 service = {
        .name = FAULT_SERVICE, .version = 1u, .table = &table, .tableSize = sizeof(table)};
    return owner->publishService(owner->context, &service) == LAIUE_MODULE_OK;
}

static void LAIUE_MODULE_CALL Stop(void *context)
{
    (void)context;
    owner->unpublishService(owner->context, FAULT_SERVICE);
}

static void LAIUE_MODULE_CALL Destroy(void *context)
{
    (void)context;
    owner = NULL;
}

LAIUE_MODULE_EXPORT const LaiueModuleApiV1 *LAIUE_MODULE_CALL LaiueModuleGetApiV1(void)
{
    static const char *const services[] = {FAULT_SERVICE};
    static const LaiueModuleApiV1 api = {
        .structSize = sizeof(api),
        .abiVersion = LAIUE_MODULE_ABI_VERSION_1,
        .descriptor = {.structSize = sizeof(LaiueModuleDescriptorV1),
                       .abiVersion = LAIUE_MODULE_ABI_VERSION_1,
                       .id = "test.fault",
                       .version = "1.0.0",
                       .providesServices = services,
                       .providesCount = 1u},
        .create = Create,
        .start = Start,
        .stop = Stop,
        .destroy = Destroy};
    return &api;
}
