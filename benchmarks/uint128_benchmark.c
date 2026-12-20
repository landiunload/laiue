/* The timed loops use the same deterministic inputs. Reference conversion
 * and full output checks run outside the measured intervals. */
#include "numeric/decimal_service.h"
#include "platform/system.h"
#include "test_runtime.h"
#include "uint128_reference.h"

#include <string.h>

#define SAMPLES 128u
#define PASSES 1024u

typedef struct Sample
{
    LaiueUInt128 value;
    uint32_t length;
    char text[LAIUE_UINT128_TEXT_CAPACITY];
} Sample;

static uint32_t RandomDigitSource(void)
{
    static uint32_t state = 17u;
    state = state * 1664525u + 1013904223u;
    return state >> 8u;
}

static void Generate(Sample *sample, uint32_t digits)
{
    memset(sample->text, '?', sizeof(sample->text));
    sample->length = digits ? digits : 1u + RandomDigitSource() % 39u;
    for (uint32_t i = 0u; i < sample->length; ++i)
    {
        uint32_t digit = RandomDigitSource() % 10u;
        if (!i && sample->length > 1u)
            digit = 1u + digit % (sample->length == 39u ? 2u : 9u);
        sample->text[i] = (char)('0' + digit);
    }
    sample->text[sample->length] = '\0';
    sample->value = ReferenceUInt128(sample->text, sample->length);
}

static void Column(uint64_t value)
{
    char text[22];
    uint32_t start = sizeof(text) - 1u;
    text[start] = '\0';
    do
    {
        text[--start] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value);
    text[--start] = ',';
    LaiueTestRuntimeWrite(text + start);
}

static void Measure(const char *scenario, uint32_t digits, uint32_t valid)
{
    static Sample samples[SAMPLES];
    static LaiueUInt128 parsed[SAMPLES];
    static char formatted[SAMPLES][LAIUE_UINT128_TEXT_CAPACITY];
    memset(parsed, 0, sizeof(parsed));
    memset(formatted, '?', sizeof(formatted));
    for (uint32_t i = 0u; i < SAMPLES; ++i)
    {
        Generate(&samples[i], digits);
        if (!valid)
            samples[i].text[RandomDigitSource() % samples[i].length] = 'x';
    }

    uint32_t errors = 0u;
    const uint64_t start = PlatformMonotonicNanoseconds();
    for (uint32_t pass = 0u; pass < PASSES; ++pass)
        for (uint32_t i = 0u; i < SAMPLES; ++i)
            errors |= LaiueUInt128TryParse(samples[i].text, samples[i].length, &parsed[i]) ^ valid;
    const uint64_t middle = PlatformMonotonicNanoseconds();
    for (uint32_t pass = 0u; pass < PASSES; ++pass)
        for (uint32_t i = 0u; i < SAMPLES; ++i)
            errors |=
                LaiueUInt128Format(samples[i].value, formatted[i], samples[i].length + valid) ^
                (samples[i].length * valid);
    const uint64_t end = PlatformMonotonicNanoseconds();

    uint64_t checksum = 0u;
    for (uint32_t i = 0u; i < SAMPLES; ++i)
    {
        const LaiueUInt128 expected = valid ? samples[i].value : (LaiueUInt128){0};
        if (!valid)
            memset(samples[i].text, '?', sizeof(samples[i].text));
        if (errors || parsed[i].hi != expected.hi || parsed[i].lo != expected.lo ||
            memcmp(formatted[i], samples[i].text, sizeof(formatted[i])) != 0)
            LaiueTestRuntimeExit(1);
        checksum += parsed[i].hi ^ parsed[i].lo ^ (uint64_t)formatted[i][0];
    }
    LaiueTestRuntimeWrite(scenario);
    Column((uint64_t)SAMPLES * PASSES);
    Column(middle - start);
    Column(end - middle);
    Column(checksum);
    LaiueTestRuntimeWrite("\n");
}

LAIUE_TEST_ENTRY(UInt128BenchmarkEntryPoint)
{
    LaiueTestRuntimeWrite("scenario,operations,parse_ns,format_ns,checksum\n");
    for (uint32_t n = 1u; n < LAIUE_UINT128_TEXT_CAPACITY; ++n)
    {
        const char label[] = {(char)('0' + n / 10u), (char)('0' + n % 10u), '\0'};
        Measure(label + (n < 10u), n, 1u);
    }
    Measure("mixed", 0u, 1u);
    Measure("invalid", 0u, 0u);
    LAIUE_TEST_SUCCESS();
}
