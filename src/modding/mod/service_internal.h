#pragma once

#include "mod/module_host.h"
#include "mod/service.h"
#include <stdbool.h>

/* Identical lazy binding in a direct client and a worker process. */
typedef struct ServiceBinding
{
    const LaiueServiceSpecV1 *spec;
    LaiueModuleHost *owner;
    const void *table;
} ServiceBinding;

static inline bool ValidService(const LaiueServiceSpecV1 *spec)
{
    return spec && !spec->workerPath && spec->moduleName && *spec->moduleName &&
           spec->serviceName && *spec->serviceName && spec->abiVersion &&
           spec->minimumSize >= 2u * sizeof(uint32_t) && spec->handle;
}

static inline uint32_t DispatchService(void *context, uint32_t attempt, uint8_t *bytes,
                                       uint32_t *size)
{
    ServiceBinding *binding = context;
    const LaiueServiceSpecV1 *spec = binding->spec;
    if (!binding->table)
    {
        binding->table =
            LaiueModuleOpenServiceV1(spec->moduleName, spec->serviceName, spec->abiVersion,
                                     spec->minimumSize, &binding->owner, NULL);
        if (!binding->table)
            return LAIUE_WORKER_SERVICE_UNAVAILABLE;
    }
    return spec->handle(binding->table, attempt, bytes, size);
}
