#pragma once

#include <stdint.h>
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif

static inline uint64_t Multiply64(uint64_t left, uint64_t right, uint64_t *outHigh)
{
#if defined(_MSC_VER) && !defined(__clang__) && defined(_M_X64)
    return _umul128(left, right, outHigh);
#elif defined(_MSC_VER) && !defined(__clang__) && defined(_M_ARM64)
    // _umul128 существует только на x64; на ARM64 верхнюю половину даёт umulh,
    // а нижняя — обычное 64-битное произведение с переносом по модулю 2^64.
    *outHigh = __umulh(left, right);
    return left * right;
#else
    // Four 32x32 products avoid the non-standard __int128 extension and
    // keep the exact same result on MSVC, GCC, Clang, glibc and musl.
    uint64_t leftLow = (uint32_t)left;
    uint64_t leftHigh = left >> 32U;
    uint64_t rightLow = (uint32_t)right;
    uint64_t rightHigh = right >> 32U;
    uint64_t lowProduct = leftLow * rightLow;
    uint64_t crossLeft = leftHigh * rightLow;
    uint64_t crossRight = leftLow * rightHigh;
    uint64_t middle = (lowProduct >> 32U) + (uint32_t)crossLeft + (uint32_t)crossRight;
    *outHigh = leftHigh * rightHigh + (crossLeft >> 32U) + (crossRight >> 32U) + (middle >> 32U);
    return (middle << 32U) | (uint32_t)lowProduct;
#endif
}

/* Requires high < divisor. The quotient then fits into one word. */
static inline uint64_t Divide128By64(uint64_t high, uint64_t low, uint64_t divisor,
                                     uint64_t *outRemainder)
{
#if defined(_MSC_VER) && !defined(__clang__) && defined(_M_X64)
    return _udiv128(high, low, divisor, outRemainder);
#elif defined(__clang__) && defined(_M_X64)
    // У clang-cl нет интринсика _udiv128, а деление unsigned __int128
    // требует функций compiler-rt, которых нет в сборке с /NODEFAULTLIB.
    // На каждом шаге high < divisor, поэтому частное помещается в uint64_t.
    __asm__("divq %2" : "+a"(low), "+d"(high) : "r"(divisor) : "cc");
    *outRemainder = high;
    return low;
#else
    // Переносимый резервный путь без деления расширенного целого.
    uint64_t quotient = 0;
    for (uint32_t bit = 64; bit > 0; --bit)
    {
        uint32_t shift = bit - 1;
        uint64_t carry = high >> 63;
        high = (high << 1) | ((low >> shift) & 1u);
        if (carry != 0 || high >= divisor)
        {
            high -= divisor;
            quotient |= 1ull << shift;
        }
    }
    *outRemainder = high;
    return quotient;
#endif
}
