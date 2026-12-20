#include "mod/worker.h"
#include "mod/module_host.h"

/* Kept separate so raw worker users of the static bootstrap do not pull
 * in the module loader. Each child dispatches its requests serially. */
typedef struct ServiceWorker
{
    const char *module;
    const char *name;
    uint32_t version;
    uint32_t minimumSize;
    LaiueWorkerServiceHandlerV1 handle;
    LaiueModuleHost *owner;
    const void *table;
} ServiceWorker;

static uint32_t Dispatch(void *context, uint32_t attempt, uint8_t *bytes, uint32_t *size)
{
    ServiceWorker *worker = context;
    /* Load only after transport validation, inside the request deadline. */
    if (!worker->table)
    {
        worker->table = LaiueModuleOpenServiceV1(worker->module, worker->name, worker->version,
                                                 worker->minimumSize, &worker->owner, NULL);
        if (!worker->table)
            return LAIUE_WORKER_SERVICE_UNAVAILABLE;
    }
    return worker->handle(worker->table, attempt, bytes, size);
}

int LaiueWorkerServeServiceV1(int argc, char **argv, const char *moduleName,
                              const char *serviceName, uint32_t abiVersion, uint32_t minimumSize,
                              LaiueWorkerServiceHandlerV1 handler)
{
    if (!moduleName || !*moduleName || !serviceName || !*serviceName || !abiVersion ||
        minimumSize < 2u * sizeof(uint32_t) || !handler)
        return LAIUE_WORKER_INVALID_ARGUMENT;
    ServiceWorker worker = {.module = moduleName,
                            .name = serviceName,
                            .version = abiVersion,
                            .minimumSize = minimumSize,
                            .handle = handler};
    const int status = LaiueWorkerServeV1(argc, argv, Dispatch, &worker);
    if (worker.owner)
        LaiueModuleHostDestroy(worker.owner);
    return status;
}
