#include "numeric/decimal_service.h"
#include "wide_arithmetic.h"

#include <stddef.h>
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

static uint32_t ParseGroups(const char *text, uint32_t length, uint32_t prefix, LaiueUInt128 *out)
{
    LaiueUInt128 value = {0u, prefix};
    for (uint32_t i = 0u; i < length; i += 8u)
    {
        uint64_t word;
        memcpy(&word, text + i, sizeof(word));
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
        word = __builtin_bswap64(word);
#endif
        /* The first non-digit sets a high bit in one of the two words.
         * Valid bytes neither borrow nor carry into their neighbours. */
        const uint64_t digits = word - UINT64_C(0x3030303030303030);
        if ((digits | (word + UINT64_C(0x4646464646464646))) & UINT64_C(0x8080808080808080))
            return 0u;
        /* Combine adjacent digits in parallel, first into pairs, then into
         * four-digit groups. Only the low half of each lane is significant. */
        const uint64_t pairs = (digits * 10u + (digits >> 8u)) & UINT64_C(0x00ff00ff00ff00ff);
        const uint64_t quads = (pairs * 100u + (pairs >> 16u)) & UINT64_C(0x0000ffff0000ffff);
        const uint32_t group = (uint32_t)quads * 10000u + (uint32_t)(quads >> 32u);
        /* Base 2^32 keeps partial products and carries within 64 bits. */
        const uint64_t low = (value.lo & UINT32_MAX) * 100000000u + group;
        const uint64_t high = (value.lo >> 32u) * 100000000u + (low >> 32u);
        value.lo = (high << 32u) | (uint32_t)low;
        value.hi = value.hi * 100000000u + (high >> 32u);
    }
    *out = value;
    return 1u;
}

uint32_t LaiueUInt128TryParse(const char *text, uint32_t length, LaiueUInt128 *out)
{
    static const char maximum[] = "340282366920938463463374607431768211455";
    if (!text || !out || !length || length >= sizeof(maximum))
        return 0u;
    uint32_t prefix = (uint32_t)(text[0] - '0');
    if (length == 1u)
    {
        if (prefix > 9u)
            return 0u;
        *out = (LaiueUInt128){0u, prefix};
        return 1u;
    }
    /* Longer spans start with 1..9. Read 2..9 digits into one 32-bit
     * prefix so the remainder consists entirely of eight-byte groups. */
    if (prefix - 1u > 8u)
        return 0u;
    const uint32_t prefixLength = 2u + (length - 2u) % 8u;
    const uint32_t second = (uint32_t)(text[1] - '0');
    if (second > 9u)
        return 0u;
    prefix = prefix * 10u + second;
    for (uint32_t i = 2u; i < prefixLength; ++i)
    {
        const uint32_t digit = (uint32_t)(text[i] - '0');
        if (digit > 9u)
            return 0u;
        prefix = prefix * 10u + digit;
    }
    if (prefixLength == length)
    {
        *out = (LaiueUInt128){0u, prefix};
        return 1u;
    }
    if (length == sizeof(maximum) - 1u && memcmp(text, maximum, length) > 0)
        return 0u;
    return ParseGroups(text + prefixLength, length - prefixLength, prefix, out);
}

uint32_t LaiueUInt128Format(LaiueUInt128 value, char *out, uint32_t capacity)
{
    static const char pairs[] = "0001020304050607080910111213141516171819"
                                "2021222324252627282930313233343536373839"
                                "4041424344454647484950515253545556575859"
                                "6061626364656667686970717273747576777879"
                                "8081828384858687888990919293949596979899";
    if (!out || capacity < 2u)
        return 0u;
    if (!value.hi && value.lo < 100u)
    {
        if (value.lo < 10u)
        {
            out[0] = (char)('0' + value.lo);
            out[1] = '\0';
            return 1u;
        }
        if (capacity < 3u)
            return 0u;
        memcpy(out, pairs + value.lo * 2u, 2u);
        out[2] = '\0';
        return 2u;
    }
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
        for (uint32_t i = 0u; i < 4u; ++i)
        {
            start -= 2u;
            memcpy(buffer + start, pairs + (size_t)(digits % 100u) * 2u, 2u);
            digits /= 100u;
        }
        buffer[--start] = (char)('0' + digits);
    }
    while (value.lo >= 100u)
    {
        start -= 2u;
        memcpy(buffer + start, pairs + (value.lo % 100u) * 2u, 2u);
        value.lo /= 100u;
    }
    if (value.lo < 10u)
        buffer[--start] = (char)('0' + value.lo);
    else
    {
        start -= 2u;
        memcpy(buffer + start, pairs + value.lo * 2u, 2u);
    }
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
