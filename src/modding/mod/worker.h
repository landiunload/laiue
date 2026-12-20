#pragma once

#include "api.h"

#include <stdint.h>
#include <wchar.h>

#define LAIUE_WORKER_CAPACITY 4096u
#define LAIUE_WORKER_MAX_RETRIES 2u

typedef uint32_t LaiueWorkerStatus;
#define LAIUE_WORKER_OK 0u
#define LAIUE_WORKER_LAUNCH_FAILED 1u
#define LAIUE_WORKER_FAILED 2u
#define LAIUE_WORKER_TIMEOUT 3u
#define LAIUE_WORKER_PROTOCOL 4u
#define LAIUE_WORKER_IO_ERROR 5u
#define LAIUE_WORKER_INVALID_ARGUMENT 6u
#define LAIUE_WORKER_UNSUPPORTED 7u
#define LAIUE_WORKER_OUT_OF_MEMORY 8u

typedef struct LaiueWorkerResultV1
{
    uint32_t attempts;
    uint32_t code;
    uint32_t size;
    uint8_t bytes[LAIUE_WORKER_CAPACITY];
} LaiueWorkerResultV1;

/* Synchronous. Start a trusted executable by absolute path, without a shell.
 * A fresh process handles each attempt. timeoutMs is a finite wait per
 * attempt, excluding OS launch and cleanup. Only FAILED and TIMEOUT can be
 * retried. Pass zero retries unless repeating the request is safe.
 * OK means a valid reply, including a nonzero application code. Only the
 * first size bytes are valid. Failure leaves code and size zero. The result
 * must not overlap the input. This is crash containment, not a sandbox. */
LAIUE_MOD_API LaiueWorkerStatus LaiueWorkerRunV1(const wchar_t *executable, const void *input,
                                                 uint32_t size, uint32_t timeoutMs,
                                                 uint32_t retries, LaiueWorkerResultV1 *result);

/* Worker side. Validate the request in bytes[0..*size), replace it with a
 * reply up to LAIUE_WORKER_CAPACITY bytes and set *size. Attempt starts at
 * one. A nonzero return is an application error and discards the payload. */
typedef uint32_t (*LaiueWorkerHandlerV1)(void *context, uint32_t attempt, uint8_t *bytes,
                                         uint32_t *size);

/* Return this value from the dedicated worker's main. */
LAIUE_MOD_API int LaiueWorkerServeV1(int argc, char **argv, LaiueWorkerHandlerV1 handler,
                                     void *context);
