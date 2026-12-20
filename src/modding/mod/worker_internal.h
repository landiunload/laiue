#pragma once
#include "mod/worker.h"
#include "platform/worker.h"

LaiueWorkerStatus LaiueWorkerExecute(const wchar_t *executable, const void *input, uint32_t size,
                                     uint32_t timeoutMs, uint32_t retries,
                                     LaiueWorkerResultV1 *result, PlatformWorkerPacket *packet,
                                     PlatformWorkerSession **session);
