#include "mod/module_host.h"
#include "numeric/decimal_service.h"

#include <inttypes.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

static int PrintTotal(const LaiueDecimalServiceV1 *decimal, int count, char **prices)
{
    int64_t total = 0;
    for (int i = 0; i < count; ++i)
    {
        const char *price = prices[i];
        const size_t length = strlen(price);
        int64_t cents = 0;
        /* Scale 2 converts "1.5" to 150 and rejects "1.501" without rounding. */
        if (price[0] == '-' || length > UINT32_MAX ||
            !decimal->tryParseI64(price, (uint32_t)length, 2u, &cents))
        {
            fprintf(stderr, "Invalid price at item %d. Use a value like 12.34.\n", i + 1);
            return 2;
        }
        if (cents > INT64_MAX - total)
        {
            fprintf(stderr, "Total too large at item %d.\n", i + 1);
            return 2;
        }
        total += cents;
    }
    return printf("Total %" PRId64 ".%02" PRId64 "\n", total / 100, total % 100) < 0 ? 1 : 0;
}

int main(int argc, char **argv)
{
    if (argc < 2)
    {
        fputs("Usage: receipt PRICE [PRICE ...]\n", stderr);
        return 2;
    }

    LaiueModuleHost *host = NULL;
    LaiueModuleDiagnostic error = {0};
    /* Only the first function in the V1 table is required. */
    const LaiueDecimalServiceV1 *decimal = LaiueModuleOpenServiceV1(
        "numeric", LAIUE_DECIMAL_SERVICE_NAME, LAIUE_DECIMAL_SERVICE_ABI_VERSION_1,
        offsetof(LaiueDecimalServiceV1, tryParseU128), &host, &error);
    if (!decimal || !decimal->tryParseI64)
    {
        fprintf(stderr, "Decimal service unavailable. %s\n", error.message);
        if (host)
            LaiueModuleHostDestroy(host);
        return 1;
    }

    const int result = PrintTotal(decimal, argc - 1, argv + 1);
    LaiueModuleHostDestroy(host);
    return result;
}
