#pragma once

#include "mod/module_api.h"

/* Stateless providers publish a borrowed constant table during create.
 * The host owns the registration and drops it on unload. */
static inline uint32_t PublishStaticService(const LaiueModuleHostV1 *host, void **outContext,
                                            const char *name, uint32_t version, const void *table,
                                            uint32_t tableSize)
{
    if (!outContext)
        return 0u;
    *outContext = NULL;
    if (!host ||
        host->structSize <
            offsetof(LaiueModuleHostV1, publishService) + sizeof(host->publishService) ||
        host->abiVersion != LAIUE_MODULE_ABI_VERSION_1 || !host->publishService)
        return 0u;
    const LaiueModuleServiceV1 published = {
        .name = name,
        .version = version,
        .table = table,
        .tableSize = tableSize,
    };
    return host->publishService(host->context, &published) == LAIUE_MODULE_OK;
}

static inline void DestroyStaticService(void *context)
{
    (void)context;
}
