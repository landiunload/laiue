#include "numeric/decimal_service.h"
#include "wide_arithmetic.h"

#include <string.h>

int32_t LaiueUInt128Compare(LaiueUInt128 a, LaiueUInt128 b)
{
    if (a.hi != b.hi)
        return a.hi < b.hi ? -1 : 1;
    return (a.lo > b.lo) - (a.lo < b.lo);
}

uint32_t LaiueUInt128TryAdd(LaiueUInt128 a, LaiueUInt128 b, LaiueUInt128 *out)
{
    const uint64_t lo = a.lo + b.lo;
    const uint64_t hi = a.hi + b.hi;
    const uint64_t carry = lo < a.lo;
    if (!out || hi < a.hi || (carry && hi == UINT64_MAX))
        return 0u;
    *out = (LaiueUInt128){hi + carry, lo};
    return 1u;
}

uint32_t LaiueUInt128TrySub(LaiueUInt128 a, LaiueUInt128 b, LaiueUInt128 *out)
{
    if (!out || LaiueUInt128Compare(a, b) < 0)
        return 0u;
    *out = (LaiueUInt128){a.hi - b.hi - (a.lo < b.lo), a.lo - b.lo};
    return 1u;
}

uint32_t LaiueUInt128TryParse(const char *text, uint32_t length, LaiueUInt128 *out)
{
    static const char maximum[] = "340282366920938463463374607431768211455";
    if (!text || !out || !length || length >= sizeof(maximum) || (length > 1u && text[0] == '0') ||
        (length == sizeof(maximum) - 1u && memcmp(text, maximum, length) > 0))
        return 0u;

    LaiueUInt128 value = {0};
    for (uint32_t i = 0u; i < length; ++i)
    {
        const uint32_t digit = (uint32_t)(text[i] - '0');
        if (digit > 9u)
            return 0u;
        /* Every 19-digit prefix fits in the low word. Beyond it, multiply
         * in base 2^32 to keep the carry without compiler-specific types. */
        if (i < 19u)
            value.lo = value.lo * 10u + digit;
        else
        {
            const uint64_t low = (value.lo & UINT32_MAX) * 10u + digit;
            const uint64_t high = (value.lo >> 32u) * 10u + (low >> 32u);
            value.lo = (high << 32u) | (uint32_t)low;
            value.hi = value.hi * 10u + (high >> 32u);
        }
    }
    *out = value;
    return 1u;
}

uint32_t LaiueUInt128Format(LaiueUInt128 value, char *out, uint32_t capacity)
{
    if (!out || capacity < 2u)
        return 0u;
    char buffer[LAIUE_UINT128_TEXT_CAPACITY];
    uint32_t start = LAIUE_UINT128_TEXT_CAPACITY - 1u;
    buffer[start] = '\0';
    /* Each division yields nine digits. A remainder shifted by 32 bits
     * still fits in uint64_t, including on compilers without __int128. */
    while (value.hi)
    {
        const uint32_t base = 1000000000u;
        const uint64_t high = ((value.hi % base) << 32u) | (value.lo >> 32u);
        const uint64_t low = ((high % base) << 32u) | (uint32_t)value.lo;
        value.hi /= base;
        value.lo = ((high / base) << 32u) | (low / base);
        uint32_t digits = (uint32_t)(low % base);
        for (uint32_t i = 0u; i < 9u; ++i)
        {
            buffer[--start] = (char)('0' + digits % 10u);
            digits /= 10u;
        }
    }
    do
    {
        buffer[--start] = (char)('0' + value.lo % 10u);
        value.lo /= 10u;
    } while (value.lo);
    const uint32_t bytes = LAIUE_UINT128_TEXT_CAPACITY - start;
    if (bytes > capacity)
        return 0u;
    memcpy(out, buffer + start, bytes);
    return bytes - 1u;
}

uint32_t LaiueUInt64TryMulDivFloor(uint64_t a, uint64_t b, uint64_t divisor, uint64_t *out)
{
    if (!out)
        return 0u;
    uint64_t high;
    const uint64_t low = Multiply64(a, b, &high);
    /* a*b >= divisor * 2^64 iff high >= divisor. This also rejects zero
     * before hardware division, which would otherwise trap. */
    if (high >= divisor)
        return 0u;
    uint64_t remainder;
    *out = high ? Divide128By64(high, low, divisor, &remainder) : low / divisor;
    return 1u;
}
