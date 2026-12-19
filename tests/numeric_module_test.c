#include "mod/module_host.h"
#include "numeric/decimal_service.h"
#include "numeric/numeric_service.h"
#include "test_runtime.h"

#include <stdbool.h>

static void Expect(bool condition, const char *message)
{
    if (!condition)
    {
        LaiueTestRuntimeWrite(message);
        LaiueTestRuntimeWrite("\n");
        LaiueTestRuntimeExit(1);
    }
}

LAIUE_TEST_ENTRY(NumericModuleTestEntryPoint)
{
    LaiueModuleDiagnostic diagnostic;
    LaiueModuleHost *host = NULL;
    const LaiueDecimalServiceV1 *decimal = LaiueModuleOpenServiceV1(
        "numeric", LAIUE_DECIMAL_SERVICE_NAME, LAIUE_DECIMAL_SERVICE_ABI_VERSION_1,
        sizeof(*decimal), &host, &diagnostic);
    Expect(host != NULL && decimal != NULL && decimal->tryParseI64 != NULL, diagnostic.message);

    uint32_t version = 0u;
    uint32_t size = 0u;
    const LaiueNumericServiceV1 *numeric =
        (const LaiueNumericServiceV1 *)LaiueModuleHostQueryService(
            host, LAIUE_NUMERIC_SERVICE_NAME, LAIUE_NUMERIC_SERVICE_ABI_VERSION_1,
            sizeof(LaiueNumericServiceV1), &version, &size);
    Expect(numeric != NULL && version == LAIUE_NUMERIC_SERVICE_ABI_VERSION_1 &&
               size >= sizeof(*numeric) && numeric->init != NULL &&
               numeric->tryAddInt64InPlace != NULL && numeric->destroy != NULL,
           "numeric service table is published");

    int64_t units = 0;
    Expect(decimal->tryParseI64("001.2", 5u, 2u, &units) && units == 120,
           "decimal service parses fixed-point units");

    InfiniteCoord value;
    numeric->init(&value);
    Expect(numeric->tryAddInt64InPlace(&value, 42) != 0u,
           "numeric service performs exact integer addition");
    Expect(numeric->compareAddInt64ToInt64(&value, 0, 42) == 0,
           "numeric service preserves exact comparison");
    Expect(numeric->toDoubleSaturating(&value) == 42.0, "numeric service converts the exact value");
    numeric->destroy(&value);

    LaiueModuleHostUnloadAll(host);
    Expect(LaiueModuleHostQueryService(host, LAIUE_DECIMAL_SERVICE_NAME, 1u, 1u, NULL, NULL) ==
               NULL,
           "decimal service disappears after unload");
    Expect(LaiueModuleHostQueryService(host, LAIUE_NUMERIC_SERVICE_NAME, 1u, 1u, NULL, NULL) ==
               NULL,
           "numeric service disappears after unload");
    LaiueModuleHostDestroy(host);
    host = NULL;
    Expect(!LaiueModuleOpenServiceAtV1(L"", "numeric", LAIUE_DECIMAL_SERVICE_NAME, 1u,
                                       sizeof(*decimal), &host, &diagnostic) &&
               !host && diagnostic.status == LAIUE_MODULE_INVALID_ARGUMENT,
           "an invalid explicit directory never falls back to the executable directory");
    Expect(
        !LaiueModuleOpenServiceV1("numeric", "missing", 1u, sizeof(*decimal), &host, &diagnostic) &&
            !host && diagnostic.status == LAIUE_MODULE_SERVICE_NOT_FOUND,
        "missing service rolls back");
    Expect(!LaiueModuleOpenServiceV1("numeric", LAIUE_DECIMAL_SERVICE_NAME, 2u, sizeof(*decimal),
                                     &host, &diagnostic) &&
               !host && diagnostic.status == LAIUE_MODULE_ABI_MISMATCH,
           "incompatible service version rolls back");
    Expect(!LaiueModuleOpenServiceV1("numeric", LAIUE_DECIMAL_SERVICE_NAME, 1u, UINT32_MAX, &host,
                                     &diagnostic) &&
               !host && diagnostic.status == LAIUE_MODULE_ABI_MISMATCH,
           "oversized service request rolls back");
    Expect(!LaiueModuleOpenServiceV1("../numeric", LAIUE_DECIMAL_SERVICE_NAME, 1u, sizeof(*decimal),
                                     &host, &diagnostic) &&
               !host && diagnostic.status == LAIUE_MODULE_INVALID_ARGUMENT,
           "invalid artifact name is rejected");
    Expect(!LaiueModuleOpenServiceV1("numeric", LAIUE_DECIMAL_SERVICE_NAME, 1u, sizeof(*decimal),
                                     NULL, NULL),
           "service cannot escape without its host");
    LAIUE_TEST_SUCCESS();
}
