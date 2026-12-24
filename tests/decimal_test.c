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

/* Build an exact decimal spelling from integer digits. Unlike the parser,
 * this reference places the decimal point from the requested scale rather
 * than interpreting characters or padding while reading. */
static uint32_t SpellDecimal(uint64_t magnitude, uint32_t fraction, bool negative, char out[64])
{
    char reversed[32];
    uint32_t count = 0u;
    do
    {
        reversed[count++] = (char)('0' + magnitude % 10u);
        magnitude /= 10u;
    } while (magnitude != 0u);
    while (count <= fraction)
        reversed[count++] = '0';
    uint32_t length = 0u;
    if (negative)
        out[length++] = '-';
    for (uint32_t i = count; i != 0u; --i)
    {
        if (fraction != 0u && i == fraction)
            out[length++] = '.';
        out[length++] = reversed[i - 1u];
    }
    return length;
}

static void CheckScalePadding(void)
{
    uint64_t random = UINT64_C(0x9E3779B97F4A7C15);
    for (uint32_t scale = 0u; scale <= 18u; ++scale)
        for (uint32_t fraction = 0u; fraction <= scale; ++fraction)
        {
            uint64_t factor = 1u;
            for (uint32_t i = fraction; i < scale; ++i)
                factor *= 10u;
            for (uint32_t sign = 0u; sign < 2u; ++sign)
            {
                const uint64_t limit = (uint64_t)INT64_MAX + sign;
                const uint64_t bound = limit / factor;
                for (uint32_t sample = 0u; sample < 133u; ++sample)
                {
                    uint64_t magnitude;
                    if (sample < 5u)
                        magnitude = sample < 2u ? bound - (2u - sample) :
                                                 bound + (sample - 2u);
                    else
                    {
                        random ^= random << 13u;
                        random ^= random >> 7u;
                        random ^= random << 17u;
                        magnitude = random % (bound + 3u);
                    }
                    char text[64];
                    const uint32_t length = SpellDecimal(magnitude, fraction, sign != 0u, text);
                    const bool valid = magnitude <= bound;
                    int64_t actual = 42;
                    int64_t expected = 42;
                    if (valid)
                    {
                        const uint64_t scaled = magnitude * factor;
                        expected = scaled > (uint64_t)INT64_MAX ? INT64_MIN :
                                   (sign != 0u ? -(int64_t)scaled : (int64_t)scaled);
                    }
                    const bool result = LaiueDecimalTryParseI64(text, length, scale, &actual) != 0u;
                    Expect(result == valid && actual == expected,
                           "all decimal scales and padding lengths preserve exact signed limits");
                }
            }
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
    CheckScalePadding();
    LAIUE_TEST_SUCCESS();
}
