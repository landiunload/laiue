#pragma once

#include "api.h"

#include <stddef.h>
#include <stdint.h>

#define LAIUE_AUTH_OK 0u
#define LAIUE_AUTH_INVALID 1u
#define LAIUE_AUTH_UNAVAILABLE 2u
#define LAIUE_AUTH_ERROR 3u
#define LAIUE_AUTH_MISMATCH 4u

#define LAIUE_AUTH_RANDOM_MAX 256u
#define LAIUE_AUTH_PASSWORD_MAX 1048576u
#define LAIUE_AUTH_SALT_BYTES 16u
#define LAIUE_AUTH_HASH_BYTES 32u

/* Pass argon2id_hash_raw from a trusted libargon2 using version 0x13.
 * The application owns the provider and all inputs for the duration of
 * the call. A missing provider always fails. No callbacks are retained. */
typedef int (*LaiueArgon2idHashRaw)(uint32_t t, uint32_t m, uint32_t p, const void *password,
                                    size_t passwordSize, const void *salt, size_t saltSize,
                                    void *out, size_t outSize);

/* All spans are binary. Only OK publishes output. Random requests accept
 * 1..256 bytes. Derive and verify use exactly 16 salt bytes, 32 hash bytes,
 * t=1, m=65536 KiB, p=4. Password must be non-NULL even at length zero. */
LAIUE_AUTH_API uint32_t LaiueAuthRandomBytes(void *out, uint32_t size);
LAIUE_AUTH_API uint32_t LaiueAuthDerive(LaiueArgon2idHashRaw provider, const void *password,
                                        uint32_t passwordSize, const void *salt, uint32_t saltSize,
                                        void *out, uint32_t outSize);
LAIUE_AUTH_API uint32_t LaiueAuthVerify(LaiueArgon2idHashRaw provider, const void *password,
                                        uint32_t passwordSize, const void *salt, uint32_t saltSize,
                                        const void *expected, uint32_t expectedSize);
