#pragma once

#include "mod/worker.h"

/* Standalone SDK service. The adapter defines this constant in DIRECT builds
 * and in the child. In ISOLATED clients CMake supplies only the worker path.
 * Open copies the binding. DIRECT borrows both names until close. */
typedef struct LaiueServiceSpecV1
{
    const char *moduleName;
    const char *serviceName;
    uint32_t abiVersion;
    uint32_t minimumSize;
    LaiueWorkerServiceHandlerV1 handle;
    const wchar_t *workerPath;
} LaiueServiceSpecV1;

typedef struct LaiueService LaiueService;

/* One owner per handle. Open does not start a child or load a provider.
 * Calls on one handle must be serialized, including close. */
LAIUE_MOD_API LaiueWorkerStatus LaiueServiceOpenV1(const LaiueServiceSpecV1 *spec,
                                                   LaiueService **outService);
/* Synchronous. Send packet->bytes[0..size), replace with reply. No automatic
 * retries. An application error has status OK, nonzero code and no bytes.
 * Only ISOLATED can enforce the finite timeout. Avoid blocking a UI thread. */
LAIUE_MOD_API LaiueWorkerStatus LaiueServiceCallV1(LaiueService *service,
                                                   LaiueWorkerResultV1 *packet, uint32_t timeoutMs);
LAIUE_MOD_API void LaiueServiceCloseV1(LaiueService *service);
