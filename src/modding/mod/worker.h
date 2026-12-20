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
#define LAIUE_WORKER_FULL 9u
#define LAIUE_WORKER_PENDING 10u
#define LAIUE_WORKER_CANCELLED 11u
#define LAIUE_WORKER_BUSY 12u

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

/* Return this value from the dedicated worker's main. For pooled calls
 * this runs the handler repeatedly, serially, with the same context. */
LAIUE_MOD_API int LaiueWorkerServeV1(int argc, char **argv, LaiueWorkerHandlerV1 handler,
                                     void *context);

/* Worker-side adapter for a standalone service. The handler borrows the
 * checked table for this call and follows LaiueWorkerHandlerV1 byte rules.
 * The module and service names are trusted constants in the worker, never
 * selected by packet contents. Open on first request, reuse until exit.
 * Missing/incompatible services return OK with this reserved reply code
 * and no bytes. A later request may try to open the service again. */
#define LAIUE_WORKER_SERVICE_UNAVAILABLE UINT32_MAX
typedef uint32_t (*LaiueWorkerServiceHandlerV1)(const void *service, uint32_t attempt,
                                                uint8_t *bytes, uint32_t *size);
LAIUE_MOD_API int LaiueWorkerServeServiceV1(int argc, char **argv, const char *moduleName,
                                            const char *serviceName, uint32_t abiVersion,
                                            uint32_t minimumSize,
                                            LaiueWorkerServiceHandlerV1 handler);

typedef struct LaiueWorkerPool LaiueWorkerPool;
#define LAIUE_WORKER_MAX_PROCESSES 64u
#define LAIUE_WORKER_MAX_CAPACITY 1024u

/* A fixed number of background threads, each with a lazily started process.
 * The executable path is copied. Launch errors surface on Take. Capacity
 * includes queued, running and completed requests until their result is taken.
 * Choose 1 <= workers <= capacity, subject to the limits above. */
LAIUE_MOD_API LaiueWorkerStatus LaiueWorkerPoolCreateV1(const wchar_t *executable, uint32_t workers,
                                                        uint32_t capacity,
                                                        LaiueWorkerPool **outPool);

/* Submit, Take and Cancel can run concurrently. Submit copies the request
 * into a free slot or returns FULL without waiting for space. The timeout
 * starts after dispatch and process launch. Tickets belong to this pool. */
LAIUE_MOD_API LaiueWorkerStatus LaiueWorkerPoolSubmitV1(LaiueWorkerPool *pool, const void *input,
                                                        uint32_t size, uint32_t timeoutMs,
                                                        uint32_t retries, uint64_t *ticket);

/* A nonzero wait blocks until completion. Otherwise PENDING leaves the ticket
 * and result untouched. A completed ticket can be taken exactly once, also
 * on error or cancellation. Only bytes[0..size) of the reply are valid. */
LAIUE_MOD_API LaiueWorkerStatus LaiueWorkerPoolTakeV1(LaiueWorkerPool *pool, uint64_t ticket,
                                                      uint32_t wait, LaiueWorkerResultV1 *result);

/* Cancel a queued request. Take still consumes its CANCELLED result. Running
 * or completed requests return BUSY. Unknown or consumed tickets are invalid. */
LAIUE_MOD_API LaiueWorkerStatus LaiueWorkerPoolCancelV1(LaiueWorkerPool *pool, uint64_t ticket);

/* Exclude concurrent API calls first. Discard pending work and results, wait
 * for active requests (including retries), then close all children. */
LAIUE_MOD_API void LaiueWorkerPoolDestroyV1(LaiueWorkerPool *pool);
