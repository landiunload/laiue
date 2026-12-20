#include "mod/service_internal.h"
#include "platform/system.h"

struct LaiueService
{
    ServiceBinding binding;
};

LaiueWorkerStatus LaiueServiceOpenV1(const LaiueServiceSpecV1 *spec, LaiueService **outService)
{
    if (!outService)
        return LAIUE_WORKER_INVALID_ARGUMENT;
    *outService = NULL;
    if (!ValidService(spec))
        return LAIUE_WORKER_INVALID_ARGUMENT;
    LaiueService *service = PlatformAllocate(sizeof(*service), true);
    if (!service)
        return LAIUE_WORKER_OUT_OF_MEMORY;
    service->binding = MakeBinding(spec);
    *outService = service;
    return LAIUE_WORKER_OK;
}

LaiueWorkerStatus LaiueServiceCallV1(LaiueService *service, LaiueWorkerResultV1 *packet,
                                     uint32_t timeoutMs)
{
    if (!service || !packet || packet->size > LAIUE_WORKER_CAPACITY || !timeoutMs ||
        timeoutMs == UINT32_MAX)
        return LAIUE_WORKER_INVALID_ARGUMENT;
    packet->attempts = 1u;
    packet->code = DispatchService(&service->binding, 1u, packet->bytes, &packet->size);
    if (packet->code)
        packet->size = 0u;
    if (packet->size > LAIUE_WORKER_CAPACITY)
    {
        packet->size = 0u;
        return LAIUE_WORKER_PROTOCOL;
    }
    return LAIUE_WORKER_OK;
}

void LaiueServiceCloseV1(LaiueService *service)
{
    if (!service)
        return;
    if (service->binding.owner)
        LaiueModuleHostDestroy(service->binding.owner);
    PlatformFree(service);
}
