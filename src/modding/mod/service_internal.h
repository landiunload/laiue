#pragma once

#include "mod/module_host.h"
#include "mod/service.h"
#include <stdbool.h>

/* Identical lazy binding in a direct client and a worker process. */
typedef struct ServiceBinding
{
    const char *moduleName;
    const char *serviceName;
    uint32_t abiVersion;
    uint32_t minimumSize;
    LaiueWorkerServiceHandlerV1 handle;
    LaiueModuleHost *owner;
    const void *table;
} ServiceBinding;

static inline bool ValidService(const LaiueServiceSpecV1 *spec)
{
    return spec && !spec->workerPath && spec->moduleName && *spec->moduleName &&
           spec->serviceName && *spec->serviceName && spec->abiVersion &&
           spec->minimumSize >= 2u * sizeof(uint32_t) && spec->handle;
}

static inline ServiceBinding MakeBinding(const LaiueServiceSpecV1 *spec)
{
    return (ServiceBinding){.moduleName = spec->moduleName,
                            .serviceName = spec->serviceName,
                            .abiVersion = spec->abiVersion,
                            .minimumSize = spec->minimumSize,
                            .handle = spec->handle};
}

static inline uint32_t DispatchService(void *context, uint32_t attempt, uint8_t *bytes,
                                       uint32_t *size)
{
    ServiceBinding *binding = context;
    if (!binding->table)
    {
        binding->table =
            LaiueModuleOpenServiceV1(binding->moduleName, binding->serviceName, binding->abiVersion,
                                     binding->minimumSize, &binding->owner, NULL);
        if (!binding->table)
            return LAIUE_WORKER_SERVICE_UNAVAILABLE;
    }
    return binding->handle(binding->table, attempt, bytes, size);
}
