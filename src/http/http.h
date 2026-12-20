#pragma once

#include "api.h"

#include <stdbool.h>
#include <stdint.h>

#define LAIUE_HTTP_MAX_CLIENTS 16u
#define LAIUE_HTTP_STRICT_BROWSER 1u
#define LAIUE_HTTP_HEADER_BYTES 8192u
#define LAIUE_HTTP_MAX_BODY_BYTES 16777216u
#define LAIUE_HTTP_MAX_TIMEOUT_MS 60000u

#define LAIUE_HTTP_BINARY 0u
#define LAIUE_HTTP_HTML 1u
#define LAIUE_HTTP_CSS 2u
#define LAIUE_HTTP_JAVASCRIPT 3u
#define LAIUE_HTTP_JSON 4u

#define LAIUE_HTTP_GET 1u
#define LAIUE_HTTP_POST 2u

#define LAIUE_HTTP_PENDING 0u
#define LAIUE_HTTP_REQUEST 1u
#define LAIUE_HTTP_SENT 2u
#define LAIUE_HTTP_REJECTED 3u
#define LAIUE_HTTP_TIMEOUT 4u
#define LAIUE_HTTP_ERROR 5u

typedef struct LaiueHttpServer LaiueHttpServer;

typedef struct LaiueHttpRequest
{
    uint32_t method;
    const char *target; /* NUL-terminated origin form including any query. */
    const uint8_t *body;
    uint32_t size;
} LaiueHttpRequest;

/* One owner thread. Bind exclusively to 127.0.0.1. Port zero selects a free
 * port. A nonzero deadline covers the entire request from accept to send. */
LAIUE_HTTP_API LaiueHttpServer *LaiueHttpOpen(uint16_t port, uint32_t maxBodyBytes,
                                              uint32_t timeoutMs);
/* Open uses one slot and flags=0. OpenPool accepts 1..16 clients, with
 * maxBodyBytes per slot and at most 16 MiB across all slots. Flags can
 * enable LAIUE_HTTP_STRICT_BROWSER for CSP and no-referrer headers. */
LAIUE_HTTP_API LaiueHttpServer *LaiueHttpOpenPool(uint16_t port, uint32_t maxBodyBytes,
                                                  uint32_t timeoutMs, uint32_t maxClients,
                                                  uint32_t flags);
LAIUE_HTTP_API uint16_t LaiueHttpPort(const LaiueHttpServer *server);

/* No waiting. A REQUEST remains current until reply, cancellation, timeout
 * or close. Only REQUEST supplies borrowed target and body bytes. */
LAIUE_HTTP_API uint32_t LaiueHttpPoll(LaiueHttpServer *server, LaiueHttpRequest *request);

/* Case-insensitive lookup. Borrowed through the same interval as target.
 * Duplicate names are rejected. NULL means absent or no current request. */
LAIUE_HTTP_API const char *LaiueHttpHeader(const LaiueHttpServer *server, const char *name);

/* Copies the reply, allowing the request body as source. Continue polling
 * through SENT. A rejected reply leaves the current request unchanged. */
LAIUE_HTTP_API bool LaiueHttpReply(LaiueHttpServer *server, uint32_t status, const void *body,
                                   uint32_t size);
LAIUE_HTTP_API bool LaiueHttpReplyTyped(LaiueHttpServer *server, uint32_t status, uint32_t type,
                                        const void *body, uint32_t size);
/* Cancel the current exchange. With no request or reply outstanding,
 * cancel all partial reads while leaving the listener available. */
LAIUE_HTTP_API void LaiueHttpCancel(LaiueHttpServer *server);
LAIUE_HTTP_API void LaiueHttpClose(LaiueHttpServer *server);
