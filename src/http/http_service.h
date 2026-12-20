#pragma once

#include "http/http.h"
#include "mod/module_api.h"

#define LAIUE_HTTP_SERVICE_NAME "laiue.http"
#define LAIUE_HTTP_SERVICE_ABI_VERSION_1 1u

typedef struct LaiueHttpServiceV1
{
    uint32_t structSize;
    uint32_t abiVersion;
    LaiueHttpServer *(*open)(uint16_t port, uint32_t maxBodyBytes, uint32_t timeoutMs);
    uint16_t (*port)(const LaiueHttpServer *server);
    uint32_t (*poll)(LaiueHttpServer *server, LaiueHttpRequest *request);
    bool (*reply)(LaiueHttpServer *server, uint32_t status, const void *body, uint32_t size);
    void (*cancel)(LaiueHttpServer *server);
    void (*close)(LaiueHttpServer *server);
    const char *(*header)(const LaiueHttpServer *server, const char *name);
    bool (*replyTyped)(LaiueHttpServer *server, uint32_t status, uint32_t type, const void *body,
                       uint32_t size);
    /* Optional tail. Check structSize before use with an earlier provider. */
    LaiueHttpServer *(*openPool)(uint16_t port, uint32_t maxBodyBytes, uint32_t timeoutMs,
                                 uint32_t maxClients, uint32_t flags);
} LaiueHttpServiceV1;

LAIUE_HTTP_API const LaiueHttpServiceV1 *LaiueHttpGetStaticServiceV1(void);
LAIUE_HTTP_API const LaiueModuleApiV1 *LaiueHttpGetStaticModuleApiV1(void);
