#include "auth/auth_service.h"
#include "test_runtime.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define CHECK(expr)                                                                                \
    do                                                                                             \
    {                                                                                              \
        if (!(expr))                                                                               \
        {                                                                                          \
            LaiueTestRuntimeWrite("Auth check failed: " #expr "\n");                               \
            LaiueTestRuntimeExit(1);                                                               \
        }                                                                                          \
    } while (0)

static uint8_t input[1048577];
static const uint8_t salt[17] = {0u, 42u, 255u};
static const uint8_t fixture[32] = {13u, 0u, 87u, 255u};
static uint32_t length, calls;
static int providerResult;

/* Deliberately write even on error so a leaked partial result is observable. */
static int Provider(uint32_t t, uint32_t m, uint32_t p, const void *password, size_t passwordSize,
                    const void *nonce, size_t saltSize, void *out, size_t outSize)
{
    ++calls;
    CHECK(t == 1u && m == 65536u && p == 4u);
    CHECK(password && passwordSize == length && !memcmp(password, input, length));
    CHECK(nonce && saltSize == 16u && !memcmp(nonce, salt, saltSize));
    CHECK(out && outSize == sizeof(fixture));
    memcpy(out, fixture, sizeof(fixture));
    return providerResult;
}

LAIUE_TEST_ENTRY(AuthTestEntry)
{
    const LaiueAuthServiceV1 *api = LaiueAuthGetStaticServiceV1();
    CHECK(api && api->randomBytes && api->derive && api->verify);
    uint8_t buffer[258] = {0};
    uint8_t *out = buffer + 1u;
    CHECK(api->randomBytes(NULL, 1u) == LAIUE_AUTH_INVALID);
    CHECK(api->randomBytes(out, 0u) == LAIUE_AUTH_INVALID);
    CHECK(api->randomBytes(out, 257u) == LAIUE_AUTH_INVALID);
    for (size_t i = 0u; i < sizeof(buffer); ++i)
        CHECK(buffer[i] == 0u);
    CHECK(api->randomBytes(out, 1u) == LAIUE_AUTH_OK);
    CHECK(buffer[0] == 0u && buffer[2] == 0u);
    CHECK(api->randomBytes(out, 256u) == LAIUE_AUTH_OK);
    CHECK(buffer[0] == 0u && buffer[257] == 0u);

    input[1] = 179u;
    input[1048575] = 91u;
    const uint32_t sizes[] = {0u, 3u, 1048576u};
    for (size_t i = 0u; i < sizeof(sizes) / sizeof(sizes[0]); ++i)
    {
        length = sizes[i];
        memset(buffer, 0xac, sizeof(buffer));
        CHECK(api->derive(Provider, input, length, salt, 16u, out, 32u) == LAIUE_AUTH_OK);
        CHECK(!memcmp(out, fixture, 32u) && buffer[0] == 0xacu && buffer[33] == 0xacu);
        CHECK(api->verify(Provider, input, length, salt, 16u, out, 32u) == LAIUE_AUTH_OK);
    }
    CHECK(calls == 6u);
    length = 3u;
    for (uint32_t i = 0u; i < 32u; ++i)
    {
        out[i] ^= 1u;
        CHECK(api->verify(Provider, input, length, salt, 16u, out, 32u) == LAIUE_AUTH_MISMATCH);
        out[i] ^= 1u;
    }

#define REJECT(fn, password, n, s, sn, dest, dn, status)                                           \
    do                                                                                             \
    {                                                                                              \
        CHECK(api->derive(fn, password, n, s, sn, dest, dn) == status);                            \
        CHECK(api->verify(fn, password, n, s, sn, dest, dn) == status);                            \
    } while (0)
    memset(out, 0xac, 32u);
    calls = 0u;
    REJECT(NULL, input, 3u, salt, 16u, out, 32u, LAIUE_AUTH_UNAVAILABLE);
    REJECT(Provider, NULL, 0u, salt, 16u, out, 32u, LAIUE_AUTH_INVALID);
    REJECT(Provider, input, 1048577u, salt, 16u, out, 32u, LAIUE_AUTH_INVALID);
    REJECT(Provider, input, 3u, NULL, 16u, out, 32u, LAIUE_AUTH_INVALID);
    REJECT(Provider, input, 3u, salt, 15u, out, 32u, LAIUE_AUTH_INVALID);
    REJECT(Provider, input, 3u, salt, 17u, out, 32u, LAIUE_AUTH_INVALID);
    REJECT(Provider, input, 3u, salt, 16u, NULL, 32u, LAIUE_AUTH_INVALID);
    REJECT(Provider, input, 3u, salt, 16u, out, 31u, LAIUE_AUTH_INVALID);
    REJECT(Provider, input, 3u, salt, 16u, out, 33u, LAIUE_AUTH_INVALID);
    CHECK(calls == 0u);
    providerResult = -1;
    REJECT(Provider, input, 3u, salt, 16u, out, 32u, LAIUE_AUTH_ERROR);
    CHECK(calls == 2u);
    for (size_t i = 0u; i < sizeof(buffer); ++i)
        CHECK(buffer[i] == 0xacu);
#undef REJECT
    LAIUE_TEST_SUCCESS();
}
