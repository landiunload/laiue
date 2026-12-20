#pragma once

#include "auth/auth.h"
#include "mod/module_api.h"

#define LAIUE_AUTH_SERVICE_NAME "laiue.auth"
#define LAIUE_AUTH_SERVICE_ABI_VERSION_1 1u

typedef struct LaiueAuthServiceV1
{
    uint32_t structSize;
    uint32_t abiVersion;
    uint32_t (*randomBytes)(void *out, uint32_t size);
    uint32_t (*derive)(LaiueArgon2idHashRaw provider, const void *password, uint32_t passwordSize,
                       const void *salt, uint32_t saltSize, void *out, uint32_t outSize);
    uint32_t (*verify)(LaiueArgon2idHashRaw provider, const void *password, uint32_t passwordSize,
                       const void *salt, uint32_t saltSize, const void *expected,
                       uint32_t expectedSize);
} LaiueAuthServiceV1;

LAIUE_AUTH_API const LaiueAuthServiceV1 *LaiueAuthGetStaticServiceV1(void);
LAIUE_AUTH_API const LaiueModuleApiV1 *LaiueAuthGetStaticModuleApiV1(void);
