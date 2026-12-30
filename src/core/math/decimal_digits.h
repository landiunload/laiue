#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

static const char DecimalDigitPairs[] = "0001020304050607080910111213141516171819"
                                        "2021222324252627282930313233343536373839"
                                        "4041424344454647484950515253545556575859"
                                        "6061626364656667686970717273747576777879"
                                        "8081828384858687888990919293949596979899";

/* Write a group in [0, 9999], including any leading zeroes. */
static inline void WriteFourDigits(char *out, uint32_t value)
{
    memcpy(out, DecimalDigitPairs + (size_t)(value / 100u) * 2u, 2u);
    memcpy(out + 2u, DecimalDigitPairs + (size_t)(value % 100u) * 2u, 2u);
}

/* Write the magnitude backwards, ending just before end. The caller
 * reserves enough space for its digits (at most 20). No terminator. */
static inline uint32_t PrependDecimalU64(char *buffer, uint32_t end, uint64_t value)
{
    /* Split the low four digits in 32-bit arithmetic. */
    while (value >= 10000u)
    {
        const uint32_t low = (uint32_t)(value % 10000u);
        value /= 10000u;
        end -= 4u;
        WriteFourDigits(buffer + end, low);
    }
    if (value >= 100u)
    {
        end -= 2u;
        memcpy(buffer + end, DecimalDigitPairs + (value % 100u) * 2u, 2u);
        value /= 100u;
    }
    if (value < 10u)
        buffer[--end] = (char)('0' + value);
    else
    {
        end -= 2u;
        memcpy(buffer + end, DecimalDigitPairs + value * 2u, 2u);
    }
    return end;
}
