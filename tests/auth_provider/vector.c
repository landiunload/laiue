#include "auth/auth_service.h"
#include "mod/module_host.h"
#include <argon2.h>
#include <string.h>

_Static_assert(ARGON2_VERSION_NUMBER == 0x13, "Argon2 v19 required");

int main(void)
{
    LaiueModuleDiagnostic diagnostic;
    LaiueModuleHost *owner = NULL;
    const LaiueAuthServiceV1 *api =
        LaiueModuleOpenServiceV1("auth", LAIUE_AUTH_SERVICE_NAME, LAIUE_AUTH_SERVICE_ABI_VERSION_1,
                                 sizeof(*api), &owner, &diagnostic);
    if (!api)
        return 1;

    /* Fixture generated with argon2-cffi-bindings, version=19.
     * Embedded NUL is data. The trailing C string terminator is excluded. */
    static const char password[] = "test\0password";
    static const uint8_t salt[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    static const uint8_t expected[32] = {0x3e, 0x19, 0x0d, 0x2d, 0xc9, 0x33, 0xc2, 0x30,
                                         0x9b, 0x23, 0x2b, 0x97, 0x1f, 0x26, 0xf2, 0xd3,
                                         0xb2, 0x57, 0x86, 0x5e, 0x73, 0x57, 0x72, 0x35,
                                         0x83, 0x27, 0xde, 0xbd, 0x14, 0x62, 0x1c, 0x96};
    uint8_t result[32];
    const uint32_t length = sizeof(password) - 1u;
    const int ok =
        api->randomBytes(result, 16u) == LAIUE_AUTH_OK &&
        api->derive(argon2id_hash_raw, password, length, salt, 16u, result, 32u) == LAIUE_AUTH_OK &&
        memcmp(result, expected, sizeof(result)) == 0 &&
        api->verify(argon2id_hash_raw, password, length, salt, 16u, expected, 32u) ==
            LAIUE_AUTH_OK &&
        api->verify(argon2id_hash_raw, password, 4u, salt, 16u, expected, 32u) ==
            LAIUE_AUTH_MISMATCH;
    LaiueModuleHostDestroy(owner);
    return ok ? 0 : 2;
}
