#include "mod/worker.h"

#include "platform/system.h"
#include "platform/worker.h"

#include <string.h>

#if !defined(LAIUE_NO_PROCESS_WORKER)
#define WORKER_REQUEST_V1 UINT32_C(0x4C575101)
#define WORKER_REPLY_V1 UINT32_C(0x4C575201)

_Static_assert(sizeof(((PlatformWorkerPacket *)0)->bytes) == LAIUE_WORKER_CAPACITY,
               "worker transport capacity mismatch");
_Static_assert(PLATFORM_WORKER_OK == LAIUE_WORKER_OK &&
                   PLATFORM_WORKER_LAUNCH_FAILED == LAIUE_WORKER_LAUNCH_FAILED &&
                   PLATFORM_WORKER_FAILED == LAIUE_WORKER_FAILED &&
                   PLATFORM_WORKER_TIMEOUT == LAIUE_WORKER_TIMEOUT &&
                   PLATFORM_WORKER_PROTOCOL == LAIUE_WORKER_PROTOCOL &&
                   PLATFORM_WORKER_IO_ERROR == LAIUE_WORKER_IO_ERROR,
               "worker status mismatch");

typedef struct WorkerHandler
{
    LaiueWorkerHandlerV1 handle;
    void *context;
} WorkerHandler;

static void HandleRequest(PlatformWorkerPacket *packet, void *context)
{
    WorkerHandler *worker = context;
    const uint32_t marker = packet->marker;
    packet->marker = 0u;
    if (marker != WORKER_REQUEST_V1 || packet->size > LAIUE_WORKER_CAPACITY ||
        packet->attempt == 0u || packet->attempt > LAIUE_WORKER_MAX_RETRIES + 1u)
        return;
    packet->code = worker->handle(worker->context, packet->attempt, packet->bytes, &packet->size);
    if (packet->code != 0u)
        packet->size = 0u;
    packet->marker = WORKER_REPLY_V1;
}
#endif

int LaiueWorkerServeV1(int argc, char **argv, LaiueWorkerHandlerV1 handler, void *context)
{
#if defined(LAIUE_NO_PROCESS_WORKER)
    (void)argc;
    (void)argv;
    (void)handler;
    (void)context;
    return LAIUE_WORKER_UNSUPPORTED;
#else
    if (handler == NULL || argc < 1 || argv == NULL)
        return LAIUE_WORKER_INVALID_ARGUMENT;
    WorkerHandler worker = {handler, context};
    return (int)PlatformWorkerServe(argc, argv, HandleRequest, &worker);
#endif
}

LaiueWorkerStatus LaiueWorkerRunV1(const wchar_t *executable, const void *input, uint32_t size,
                                   uint32_t timeoutMs, uint32_t retries,
                                   LaiueWorkerResultV1 *result)
{
    if (result == NULL)
        return LAIUE_WORKER_INVALID_ARGUMENT;
    result->attempts = 0u;
    result->code = 0u;
    result->size = 0u;
    if (executable == NULL || executable[0] == L'\0' || (size != 0u && input == NULL) ||
        size > LAIUE_WORKER_CAPACITY || retries > LAIUE_WORKER_MAX_RETRIES || timeoutMs == 0u ||
        timeoutMs == UINT32_MAX)
        return LAIUE_WORKER_INVALID_ARGUMENT;
#if defined(LAIUE_NO_PROCESS_WORKER)
    return LAIUE_WORKER_UNSUPPORTED;
#else
    PlatformWorkerPacket *packet = PlatformAllocate(sizeof(*packet), false);
    if (packet == NULL)
        return LAIUE_WORKER_OUT_OF_MEMORY;
    LaiueWorkerStatus status;
    do
    {
        /* Rebuild from the original even if a failed worker wrote half a reply. */
        memset(packet, 0, sizeof(*packet));
        packet->marker = WORKER_REQUEST_V1;
        packet->attempt = ++result->attempts;
        packet->size = size;
        if (size != 0u)
            memcpy(packet->bytes, input, size);
        status = PlatformWorkerRun(executable, timeoutMs, packet);
    } while ((status == LAIUE_WORKER_FAILED || status == LAIUE_WORKER_TIMEOUT) &&
             result->attempts <= retries);

    if (status == LAIUE_WORKER_OK)
    {
        if (packet->marker != WORKER_REPLY_V1 || packet->attempt != result->attempts ||
            packet->size > LAIUE_WORKER_CAPACITY || (packet->code != 0u && packet->size != 0u))
            status = LAIUE_WORKER_PROTOCOL;
        else
        {
            result->code = packet->code;
            result->size = packet->size;
            memcpy(result->bytes, packet->bytes, packet->size);
        }
    }
    PlatformFree(packet);
    return status;
#endif
}
