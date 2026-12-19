#include "numeric/decimal_service.h"
#include "test_runtime.h"

#include <stdbool.h>
#include <stddef.h>

static void Expect(bool condition, const char *message)
{
    if (!condition)
    {
        LaiueTestRuntimeWrite(message);
        LaiueTestRuntimeWrite("\n");
        LaiueTestRuntimeExit(1);
    }
}

LAIUE_TEST_ENTRY(DecimalTestEntry)
{
    int64_t units = 0;
    Expect(
        LaiueDecimalTryParseI64("001.2x", 5u, 2u, &units) && units == 120 &&
            LaiueDecimalTryParseI64("-0.01", 5u, 2u, &units) && units == -1 &&
            LaiueDecimalTryParseI64("1", 1u, 18u, &units) &&
            units == INT64_C(1000000000000000000) &&
            LaiueDecimalTryParseI64("9223372036854775807", 19u, 0u, &units) && units == INT64_MAX &&
            LaiueDecimalTryParseI64("-92233720368547758.08", 21u, 2u, &units) && units == INT64_MIN,
        "decimal reads exact bounded spans including signed limits");
    Expect(!LaiueDecimalTryParseI64("9223372036854775808", 19u, 0u, &units) &&
               !LaiueDecimalTryParseI64("-92233720368547758.09", 21u, 2u, &units) &&
               !LaiueDecimalTryParseI64("10", 2u, 18u, &units) &&
               !LaiueDecimalTryParseI64("0", 1u, 19u, &units) &&
               !LaiueDecimalTryParseI64("1.234", 5u, 2u, &units) &&
               !LaiueDecimalTryParseI64("1.", 2u, 2u, &units) &&
               !LaiueDecimalTryParseI64(".1", 2u, 2u, &units) &&
               !LaiueDecimalTryParseI64("1.2.3", 5u, 2u, &units) &&
               !LaiueDecimalTryParseI64("1e2", 3u, 2u, &units) &&
               !LaiueDecimalTryParseI64("-", 1u, 0u, &units) &&
               !LaiueDecimalTryParseI64("", 0u, 0u, &units) &&
               !LaiueDecimalTryParseI64(NULL, 1u, 0u, &units) &&
               !LaiueDecimalTryParseI64("0", 1u, 0u, NULL) && units == INT64_MIN,
           "decimal rejects malformed or inexact inputs without modifying output");

    static const char *const invalid[] = {
        "+1", " 1", "1 ", "1,2", "1.0", "1\0x", "-9223372036854775809"};
    static const uint32_t lengths[] = {2u, 2u, 2u, 3u, 3u, 3u, 20u};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
    {
        units = 42;
        Expect(!LaiueDecimalTryParseI64(invalid[i], lengths[i], 0u, &units) && units == 42,
               "bad decimal leaves the sentinel unchanged");
    }
    Expect(LaiueDecimalTryParseI64("-0", 2u, 18u, &units) && units == 0,
           "zero accepts the maximum scale");
    LAIUE_TEST_SUCCESS();
}
