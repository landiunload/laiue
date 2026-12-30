#include "numeric/decimal_service.h"
#include "test_runtime.h"
#include "uint128_reference.h"

#include <stdbool.h>
#include <stddef.h>

static void Expect(bool ok, const char *why)
{
    if (!ok)
    {
        LaiueTestRuntimeWrite(why);
        LaiueTestRuntimeWrite("\n");
        LaiueTestRuntimeExit(1);
    }
}

static bool Same(LaiueUInt128 a, LaiueUInt128 b)
{
    return a.hi == b.hi && a.lo == b.lo;
}

static uint32_t Length(const char *text)
{
    uint32_t n = 0u;
    while (text[n])
        ++n;
    return n;
}

static void Reject(const char *text, uint32_t length)
{
    LaiueUInt128 out = {91u, 37u};
    Expect(LaiueUInt128TryParse(text, length, &out) == 0u && out.hi == 91u && out.lo == 37u,
           "invalid or overflowing input must leave both words unchanged");
}

static void CheckText(LaiueUInt128 value, const char *text)
{
    const uint32_t n = Length(text);
    LaiueUInt128 parsed = {7u, 9u};
    Expect(LaiueUInt128TryParse(text, n, &parsed) == 1u && Same(parsed, value),
           "parse canonical digits");
    char buffer[LAIUE_UINT128_TEXT_CAPACITY + 1u];
    for (size_t k = 0u; k < sizeof(buffer); ++k)
        buffer[k] = '#';
    for (uint32_t capacity = 0u; capacity <= n; ++capacity)
        Expect(LaiueUInt128Format(value, buffer, capacity) == 0u, "require space for NUL");
    for (size_t k = 0u; k < sizeof(buffer); ++k)
        Expect(buffer[k] == '#', "short buffers remain untouched");
    Expect(LaiueUInt128Format(value, buffer, n + 1u) == n && buffer[n + 1u] == '#',
           "exact capacity and returned digit count");
    for (uint32_t k = 0u; k <= n; ++k)
        Expect(buffer[k] == text[k], "canonical digits and terminator");
}

static void CheckDigitLengths(void)
{
    uint32_t seed = 42u;
    for (uint32_t n = 1u; n < LAIUE_UINT128_TEXT_CAPACITY; ++n)
    {
        char text[LAIUE_UINT128_TEXT_CAPACITY];
        for (uint32_t sample = 0u; sample < 17u; ++sample)
        {
            /* Powers of ten and sparse groups exercise zero padding. Restrict the leading digit
             * of 39-digit samples so every generated value fits. */
            for (uint32_t i = 0u; i < n; ++i)
            {
                seed = seed * 1664525u + 1013904223u;
                uint32_t digit = (seed >> 16u) % 10u;
                if (!sample)
                    digit = i == 0u ? 1u : 0u;
                else if (sample == 1u)
                    digit = i == 0u || (n - 1u - i) % 9u == 0u ? 1u : 0u;
                else if (sample == 16u)
                    digit = i == 0u ? 1u : (n - 1u - i) % 8u == 0u ? 9u : 0u;
                else if (!i)
                    digit = 1u + digit % (n == 39u ? 2u : 9u);
                text[i] = (char)('0' + digit);
            }
            text[n] = '\0';
            CheckText(ReferenceUInt128(text, n), text);
        }
        for (uint32_t i = 0u; i < n; ++i)
        {
            const char saved = text[i];
            text[i] = '/';
            Reject(text, n);
            text[i] = ':';
            Reject(text, n);
            text[i] = '\0';
            Reject(text, n);
            text[i] = '\xFF';
            Reject(text, n);
            text[i] = saved;
        }
    }
}

LAIUE_TEST_ENTRY(UInt128TestEntry)
{
    static const struct
    {
        LaiueUInt128 value;
        const char *text;
    } cases[] = {
        {{0u, 0u}, "0"},
        {{0u, 1u}, "1"},
        {{0u, UINT64_MAX}, "18446744073709551615"},
        {{1u, 0u}, "18446744073709551616"},
        {{1u, 1u}, "18446744073709551617"},
        {{INT64_MAX, UINT64_MAX}, "170141183460469231731687303715884105727"},
        {{UINT64_C(1) << 63u, 0u}, "170141183460469231731687303715884105728"},
        {{UINT64_MAX, UINT64_MAX}, "340282366920938463463374607431768211455"},
    };
    const size_t count = sizeof(cases) / sizeof(cases[0]);
    for (size_t i = 0u; i < count; ++i)
    {
        const LaiueUInt128 value = cases[i].value;
        CheckText(value, cases[i].text);
        for (size_t j = 0u; j < count; ++j)
            Expect(LaiueUInt128Compare(value, cases[j].value) == (i > j) - (i < j),
                   "unsigned ordering across both words");
    }

    CheckDigitLengths();

    static const char *const invalid[] = {"",
                                          "00",
                                          "01",
                                          "-0",
                                          "+1",
                                          "-1",
                                          " 1",
                                          "1 ",
                                          "1\n",
                                          "1.0",
                                          "1e2",
                                          "0x1",
                                          "1,2",
                                          "\x80",
                                          "340282366920938463463374607431768211456",
                                          "1000000000000000000000000000000000000000"};
    for (size_t i = 0u; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
        Reject(invalid[i], Length(invalid[i]));
    Reject(NULL, 1u);
    Reject("1\0x", 3u);
    LaiueUInt128 out = {0u, 0u};
    Expect(LaiueUInt128TryParse("42x", 2u, &out) == 1u && out.hi == 0u && out.lo == 42u,
           "read exactly the supplied span");
    const LaiueUInt128 zero = cases[0].value, one = cases[1].value, max = cases[7].value;
    Expect(!LaiueUInt128TryParse("0", 1u, NULL) && !LaiueUInt128Format(max, NULL, 40u) &&
               !LaiueUInt128TryAdd(one, one, NULL) && !LaiueUInt128TrySub(one, one, NULL),
           "reject missing destinations");
    for (size_t i = 0u; i + 1u < count; ++i)
    {
        if (cases[i].value.lo != UINT64_MAX)
            continue;
        out = cases[i].value;
        Expect(LaiueUInt128TryAdd(out, one, &out) == 1u && Same(out, cases[i + 1u].value) &&
                   LaiueUInt128TrySub(out, one, &out) == 1u && Same(out, cases[i].value),
               "carry and borrow across the word boundary");
    }
    const LaiueUInt128 half = cases[6].value;
    Expect(LaiueUInt128TryAdd(half, cases[5].value, &out) == 1u && Same(out, max) &&
               LaiueUInt128TrySub(max, max, &out) == 1u && Same(out, zero),
           "exact arithmetic limits");
    const LaiueUInt128 sentinel = {19u, 23u};
    out = sentinel;
    Expect(!LaiueUInt128TryAdd(max, one, &out) && Same(out, sentinel) &&
               !LaiueUInt128TryAdd(half, half, &out) && Same(out, sentinel) &&
               !LaiueUInt128TrySub(zero, one, &out) && Same(out, sentinel) &&
               !LaiueUInt128TrySub(one, half, &out) && Same(out, sentinel),
           "overflow and underflow preserve both output words");

    uint64_t q = 0u;
    const uint64_t top = UINT64_C(1) << 63u;
    Expect(LaiueUInt64TryMulDivFloor(0u, UINT64_MAX, 1u, &q) && q == 0u &&
               LaiueUInt64TryMulDivFloor(7u, 5u, 6u, &q) && q == 5u &&
               LaiueUInt64TryMulDivFloor(UINT64_MAX, 1u, 1u, &q) && q == UINT64_MAX,
           "zero product, floor and narrow limit");
    Expect(LaiueUInt64TryMulDivFloor(top, 2u, 3u, &q) && q == UINT64_MAX / 3u &&
               LaiueUInt64TryMulDivFloor(top, top, top + 1u, &q) && q == top - 1u &&
               LaiueUInt64TryMulDivFloor(UINT64_MAX, UINT64_MAX, UINT64_MAX, &q) && q == UINT64_MAX,
           "full-width products and largest representable quotient");
    q = 123u;
    Expect(!LaiueUInt64TryMulDivFloor(0u, 0u, 0u, &q) && q == 123u &&
               !LaiueUInt64TryMulDivFloor(top, 2u, 1u, &q) && q == 123u &&
               !LaiueUInt64TryMulDivFloor(UINT64_MAX, UINT64_MAX, UINT64_MAX - 1u, &q) &&
               q == 123u && !LaiueUInt64TryMulDivFloor(1u, 1u, 1u, NULL),
           "reject zero divisor, quotient at or above 2^64 and null output");
    LAIUE_TEST_SUCCESS();
}
