#include "mod/service.h"
#include "mod/worker_internal.h"
#include "platform/system.h"

struct LaiueService
{
    PlatformWorkerSession *session;
    PlatformWorkerPacket exchange;
    wchar_t path[];
};

LaiueWorkerStatus LaiueServiceOpenV1(const LaiueServiceSpecV1 *spec, LaiueService **outService)
{
    if (!outService)
        return LAIUE_WORKER_INVALID_ARGUMENT;
    *outService = NULL;
    if (!spec || !spec->workerPath || !*spec->workerPath || spec->moduleName || spec->serviceName ||
        spec->handle || spec->abiVersion || spec->minimumSize)
        return LAIUE_WORKER_INVALID_ARGUMENT;
    /* Only the package's relative worker path, never cwd or a PATH search. */
    wchar_t path[LAIUE_PLATFORM_PATH_CAPACITY];
    if (!PlatformExecutableDirectory(path, LAIUE_PLATFORM_PATH_CAPACITY))
        return LAIUE_WORKER_LAUNCH_FAILED;
    uint32_t length = 0u;
    while (path[length])
        ++length;
    const wchar_t *name = spec->workerPath;
    if (length + 1u >= LAIUE_PLATFORM_PATH_CAPACITY)
        return LAIUE_WORKER_INVALID_ARGUMENT;
    path[length++] = L'/';
    for (uint32_t i = 0u; name[i]; ++i)
    {
        if (length + 1u >= LAIUE_PLATFORM_PATH_CAPACITY || name[i] == L':' || name[i] == L'\\' ||
            (name[i] == L'.' && name[i + 1u] == L'.') || (name[i] == L'/' && !i))
            return LAIUE_WORKER_INVALID_ARGUMENT;
        path[length++] = name[i];
    }
    LaiueService *service =
        PlatformAllocate(sizeof(*service) + (length + 1u) * sizeof(*path), false);
    if (!service)
        return LAIUE_WORKER_OUT_OF_MEMORY;
    service->session = NULL;
    for (uint32_t i = 0u; i < length; ++i)
        service->path[i] = path[i];
    service->path[length] = L'\0';
    *outService = service;
    return LAIUE_WORKER_OK;
}

LaiueWorkerStatus LaiueServiceCallV1(LaiueService *service, LaiueWorkerResultV1 *packet,
                                     uint32_t timeoutMs)
{
    if (!service || !packet || packet->size > LAIUE_WORKER_CAPACITY || !timeoutMs ||
        timeoutMs == UINT32_MAX)
        return LAIUE_WORKER_INVALID_ARGUMENT;
    /* Reuse the transport directly on the caller thread. No coordinator
     * thread, job queue, signal or additional result copy for synchronous use. */
    const uint32_t size = packet->size;
    packet->attempts = 0u;
    packet->code = 0u;
    packet->size = 0u;
    return LaiueWorkerExecute(service->path, packet->bytes, size, timeoutMs, 0u, packet,
                              &service->exchange, &service->session);
}

void LaiueServiceCloseV1(LaiueService *service)
{
    if (!service)
        return;
    PlatformWorkerClose(service->session);
    PlatformFree(service);
}
