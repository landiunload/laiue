#include "auth/auth.h"
#include "crypto/wipe.h"
#include "platform/system.h"

uint32_t LaiueAuthRandomBytes(void *out, uint32_t size)
{
    if (!out || !size || size > LAIUE_AUTH_RANDOM_MAX)
        return LAIUE_AUTH_INVALID;
    uint8_t bytes[LAIUE_AUTH_RANDOM_MAX];
    const bool success = PlatformRandomBytes(bytes, size);
    if (success)
        memcpy(out, bytes, size);
    CryptoWipe(bytes, size);
    return success ? LAIUE_AUTH_OK : LAIUE_AUTH_ERROR;
}

static uint32_t Process(LaiueArgon2idHashRaw provider, const void *password, uint32_t passwordSize,
                        const void *salt, uint32_t saltSize, void *out, const void *expected,
                        uint32_t hashSize)
{
    if (!password || passwordSize > LAIUE_AUTH_PASSWORD_MAX || !salt ||
        saltSize != LAIUE_AUTH_SALT_BYTES || (!out && !expected) ||
        hashSize != LAIUE_AUTH_HASH_BYTES)
        return LAIUE_AUTH_INVALID;
    if (!provider)
        return LAIUE_AUTH_UNAVAILABLE;

    uint8_t hash[LAIUE_AUTH_HASH_BYTES] = {0};
    uint32_t result = LAIUE_AUTH_ERROR;
    if (provider(1u, 65536u, 4u, password, passwordSize, salt, saltSize, hash, sizeof(hash)) == 0)
    {
        result = LAIUE_AUTH_OK;
        if (out)
            memcpy(out, hash, sizeof(hash));
        else if (!PlatformConstantTimeEqual(hash, expected, sizeof(hash)))
            result = LAIUE_AUTH_MISMATCH;
    }
    CryptoWipe(hash, sizeof(hash));
    return result;
}

uint32_t LaiueAuthDerive(LaiueArgon2idHashRaw provider, const void *password, uint32_t passwordSize,
                         const void *salt, uint32_t saltSize, void *out, uint32_t outSize)
{
    return Process(provider, password, passwordSize, salt, saltSize, out, NULL, outSize);
}

uint32_t LaiueAuthVerify(LaiueArgon2idHashRaw provider, const void *password, uint32_t passwordSize,
                         const void *salt, uint32_t saltSize, const void *expected,
                         uint32_t expectedSize)
{
    return Process(provider, password, passwordSize, salt, saltSize, NULL, expected, expectedSize);
}
