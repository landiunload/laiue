#include "math/scalar.h"

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

// Аппаратный sqrt берётся интринсиком, чтобы не тянуть CRT/libm в no-CRT
// сборку. У x86_64 это SSE, у ARM64 — скалярный fsqrt.
#if defined(_M_ARM64) || defined(__aarch64__)
#if defined(_MSC_VER) && !defined(__clang__)
#include <arm64_neon.h>
#else
#include <arm_neon.h>
#endif
#else
#include <xmmintrin.h>
#include <emmintrin.h>
#endif

static float SinWrapped(float x, float x2)
{
    // Taylor expansion through x^15 keeps the full wrapped interval accurate
    // without adding a quadrant-dependent branch to the hot path.
    float series = -7.64716373e-13f;
    series = series * x2 + 1.60590438e-10f;
    series = series * x2 - 2.50521084e-08f;
    series = series * x2 + 2.75573192e-06f;
    series = series * x2 - 1.98412698e-04f;
    series = series * x2 + 8.33333333e-03f;
    series = series * x2 - 1.66666667e-01f;
    series = series * x2 + 1.0f;
    return x * series;
}

static float CosWrapped(float x2)
{
    // Extend through x^16 for a unit-length direction even near a half-turn.
    float series = 4.77947733e-14f;
    series = series * x2 - 1.14707456e-11f;
    series = series * x2 + 2.08767570e-09f;
    series = series * x2 - 2.75573192e-07f;
    series = series * x2 + 2.48015873e-05f;
    series = series * x2 - 1.38888889e-03f;
    series = series * x2 + 4.16666667e-02f;
    series = series * x2 - 5.00000000e-01f;
    series = series * x2 + 1.0f;
    return series;
}

float ScalarSin(float radians)
{
    const float x = ScalarWrap(radians);
    return SinWrapped(x, x * x);
}

float ScalarCos(float radians)
{
    const float x = ScalarWrap(radians);
    return CosWrapped(x * x);
}

void ScalarSinCos(float radians, float* outSin, float* outCos)
{
    const float x = ScalarWrap(radians);
    const float x2 = x * x;
    *outSin = SinWrapped(x, x2);
    *outCos = CosWrapped(x2);
}

float ScalarTan(float radians)
{
    return ScalarSin(radians) / ScalarCos(radians);
}

float ScalarClamp(float value, float minimum, float maximum)
{
    if (value < minimum) return minimum;
    if (value > maximum) return maximum;
    return value;
}

float ScalarSqrt(float value)
{
    if (value <= 0.0f)
    {
        return 0.0f;
    }
#if defined(_M_ARM64) || defined(__aarch64__)
    // Скалярного vsqrts_f32 нет в общем наборе заголовков; однополосный
    // вектор компилируется в ту же одну инструкцию fsqrt.
    return vget_lane_f32(vsqrt_f32(vdup_n_f32(value)), 0);
#else
    return _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(value)));
#endif
}

double ScalarSqrtDouble(double value)
{
    if (!(value > 0.0)) return 0.0;
#if defined(_M_ARM64) || defined(__aarch64__)
    return vget_lane_f64(vsqrt_f64(vdup_n_f64(value)), 0);
#else
    __m128d input = _mm_set_sd(value);
    return _mm_cvtsd_f64(_mm_sqrt_sd(input, input));
#endif
}

// Схема Cephes atanf: два порога редукции диапазона
// (tan(pi/8) и tan(3*pi/8)), затем полином 4-й степени по x^2.
float ScalarAtan(float value)
{
    float sign = 1.0f;
    float x = value;
    if (x < 0.0f)
    {
        sign = -1.0f;
        x = -x;
    }

    float offset = 0.0f;
    if (x > 2.414213562f)        // tan(3*pi/8)
    {
        offset = 1.570796327f;   // pi/2
        x = -1.0f / x;
    }
    else if (x > 0.414213562f)   // tan(pi/8)
    {
        offset = 0.785398163f;   // pi/4
        x = (x - 1.0f) / (x + 1.0f);
    }

    float x2 = x * x;
    float series = 8.05374449538e-2f;
    series = series * x2 - 1.38776856032e-1f;
    series = series * x2 + 1.99777106478e-1f;
    series = series * x2 - 3.33329491539e-1f;
    return sign * (series * x2 * x + x + offset);
}

float ScalarAtan2(float y, float x)
{
    if (x == 0.0f)
    {
        if (y > 0.0f) return 1.570796327f;
        if (y < 0.0f) return -1.570796327f;
        return 0.0f;
    }

    float angle = ScalarAtan(y / x);
    if (x < 0.0f)
    {
        angle += y >= 0.0f ? 3.141592654f : -3.141592654f;
    }
    return angle;
}

float ScalarAcos(float value)
{
    float x = ScalarClamp(value, -1.0f, 1.0f);
    // Factor the radicand so rounding x*x cannot erase precision near ±1.
    return ScalarAtan2(ScalarSqrt((1.0f - x) * (1.0f + x)), x);
}

/* Reduce finite binary32 angles with a 192-bit reciprocal of 2*pi.
 * For exponent e, the 24-bit significand times the reciprocal is scaled
 * by 2^(e-23-192). The top 64 fractional bits determine the nearest turn. */
static float ScalarWrapLarge(float radians)
{
    static const uint32_t reciprocal[6] = {
        UINT32_C(0x4f10e410), UINT32_C(0x36d8a566), UINT32_C(0x7d4d3770),
        UINT32_C(0x7f09d5f4), UINT32_C(0x9391054a), UINT32_C(0x28be60db)
    };
    uint32_t bits;
    memcpy(&bits, &radians, sizeof(bits));
    const uint32_t exponent = (bits >> 23) & 255u;
    if (exponent == 255u) return radians;
    const uint32_t mantissa = (bits & UINT32_C(0x7fffff)) | UINT32_C(0x800000);
    uint32_t product[8] = {0};
    uint64_t carry = 0;
    for (uint32_t j = 0; j < 6; ++j)
    {
        const uint64_t value = (uint64_t)reciprocal[j] * mantissa + carry;
        product[j] = (uint32_t)value;
        carry = value >> 32;
    }
    product[6] = (uint32_t)carry;
    const uint32_t shift = 192u + 23u + 127u - exponent - 64u;
    const uint32_t word = shift / 32u;
    const uint32_t bit = shift % 32u;
    uint64_t fraction = ((uint64_t)product[word + 1u] << 32) | product[word];
    if (bit != 0u)
        fraction = (fraction >> bit) | ((uint64_t)product[word + 2u] << (64u - bit));
    const bool negative = (fraction >> 63) != 0u;
    const uint64_t magnitude = negative ? UINT64_C(0) - fraction : fraction;
    const double reduced = (double)magnitude * (6.2831853071795864769 / 18446744073709551616.0);
    return (negative != ((bits >> 31) != 0u)) ? -(float)reduced : (float)reduced;
}

/* Keep the split subtraction ordered on Windows fast-FP builds. The
 * high part has 33 significant bits, and the bounded turn count at most
 * 18, so their product is exact in binary64. */
#if defined(_MSC_VER)
#pragma float_control(precise, on, push)
__declspec(noinline)
#endif
static float ScalarWrapModerate(float magnitude)
{
    const double x = magnitude;
    const int32_t whole = (int32_t)(x * 0.15915494309189533577 + 0.5);
    return (float)((x - (double)whole * 0x1.921fb54400000p+2) -
                   (double)whole * 0x1.0b4611a6262f7p-32);
}
#if defined(_MSC_VER)
#pragma float_control(pop)
#endif

float ScalarWrap(float radians)
{
    uint32_t bits;
    memcpy(&bits, &radians, sizeof(bits));
    const uint32_t magnitudeBits = bits & UINT32_C(0x7fffffff);
    if (magnitudeBits <= UINT32_C(0x40490fda)) return radians;
    if (magnitudeBits < UINT32_C(0x49800000))
    {
        float magnitude;
        memcpy(&magnitude, &magnitudeBits, sizeof(magnitude));
        float reduced = ScalarWrapModerate(magnitude);
        uint32_t reducedBits;
        memcpy(&reducedBits, &reduced, sizeof(reducedBits));
        reducedBits ^= bits & UINT32_C(0x80000000);
        memcpy(&reduced, &reducedBits, sizeof(reduced));
        return reduced;
    }
    return ScalarWrapLarge(radians);
}
