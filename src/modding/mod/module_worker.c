#include "mod/service_internal.h"

int LaiueWorkerServeServiceV1(int argc, char **argv, const char *moduleName,
                              const char *serviceName, uint32_t abiVersion, uint32_t minimumSize,
                              LaiueWorkerServiceHandlerV1 handler)
{
    const LaiueServiceSpecV1 spec = {.moduleName = moduleName,
                                     .serviceName = serviceName,
                                     .abiVersion = abiVersion,
                                     .minimumSize = minimumSize,
                                     .handle = handler};
    if (!ValidService(&spec))
        return LAIUE_WORKER_INVALID_ARGUMENT;
    ServiceBinding worker = MakeBinding(&spec);
    const int status = LaiueWorkerServeV1(argc, argv, DispatchService, &worker);
    if (worker.owner)
        LaiueModuleHostDestroy(worker.owner);
    return status;
}
