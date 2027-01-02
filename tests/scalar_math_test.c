#include "core/math/scalar.h"
#include "test_runtime.h"

static void ExpectNear(float actual, float expected, float tolerance)
{
    const float error = actual - expected;
    if (!(error >= -tolerance && error <= tolerance))
    {
        LaiueTestRuntimeWrite("ScalarAcos: angular accuracy regression\n");
        LaiueTestRuntimeExit(1);
    }
}

static void TestScalarWrap(void)
{
    /* Principal angles for the exact represented inputs, independently
     * reduced using a 100-decimal-digit pi oracle. */
    const float cases[][2] = {
        {0x0.0p+0f, 0x0.0p+0f},
        {0x1.0000000000000p+0f, 0x1.0000000000000p+0f},
        {0x1.921fb40000000p+1f, 0x1.921fb40000000p+1f},
        {0x1.921fb60000000p+1f, -0x1.921fb40000000p+1f},
        {0x1.921fb80000000p+1f, -0x1.921fb20000000p+1f},
        {0x1.921fb40000000p+2f, -0x1.4442d20000000p-22f},
        {0x1.921fb60000000p+2f, 0x1.777a5c0000000p-23f},
        {0x1.921fb80000000p+2f, 0x1.5dde980000000p-21f},
        {0x1.fffffc0000000p+19f, 0x1.b1d1d80000000p-3f},
        {0x1.fffffe0000000p+19f, 0x1.18e8ec0000000p-2f},
        {0x1.0000000000000p+20f, 0x1.58e8ec0000000p-2f},
        {0x1.0000020000000p+20f, 0x1.d8e8ec0000000p-2f},
        {0x1.0000040000000p+20f, 0x1.2c74760000000p-1f},
        {0x1.0000000000000p+31f, -0x1.54a7680000000p+0f},
        {0x1.921fb60000000p+33f, -0x1.835cf80000000p+0f},
        {0x1.0000000000000p+34f, 0x1.ebc26c0000000p+0f},
        {0x1.0000000000000p+64f, 0x1.8f1a5c0000000p+1f},
        {0x1.0000000000000p+96f, 0x1.89a58c0000000p+1f},
        {0x1.fffffc0000000p+126f, -0x1.38dc7c0000000p+0f},
        {0x1.0000000000000p+127f, 0x1.589bfc0000000p-1f},
        {0x1.fffffe0000000p+127f, -0x1.191cfe0000000p-1f},
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i)
    {
        const float input = cases[i][0];
        const float expected = cases[i][1];
        if (ScalarWrap(input) != expected || ScalarWrap(-input) != -expected)
        {
            LaiueTestRuntimeWrite("ScalarWrap: principal angle regression\n");
            LaiueTestRuntimeExit(1);
        }
    }
}

static void TestScalarSinCos(void)
{
    /* The shared reduction must preserve both individual polynomial results
     * across the principal interval and finite large-angle reduction. */
    for (int32_t i = -2048; i <= 2048; ++i)
    {
        const float angle = (float)i / 512.0f;
        float sine, cosine;
        ScalarSinCos(angle, &sine, &cosine);
        if (sine != ScalarSin(angle) || cosine != ScalarCos(angle))
        {
            LaiueTestRuntimeWrite("ScalarSinCos: paired polynomial mismatch\n");
            LaiueTestRuntimeExit(1);
        }
    }
    const float large[] = {
        0x1.921fb6p+1f, 0x1.921fb6p+2f, 0x1.fffffep+19f,
        0x1.0p+20f, -0x1.0p+20f, 0x1.0p+64f, -0x1.0p+64f,
        0x1.fffffep+127f, -0x1.fffffep+127f
    };
    for (unsigned i = 0u; i < sizeof(large) / sizeof(large[0]); ++i)
    {
        float sine, cosine;
        ScalarSinCos(large[i], &sine, &cosine);
        if (sine != ScalarSin(large[i]) || cosine != ScalarCos(large[i]))
        {
            LaiueTestRuntimeWrite("ScalarSinCos: large angle mismatch\n");
            LaiueTestRuntimeExit(1);
        }
    }
}

LAIUE_TEST_ENTRY(ScalarMathTestEntryPoint)
{
    /* References from the mathematical acos of the exact binary32 inputs.
     * Relative accuracy matters near zero, where subtracting x*x from 1
     * can lose most of the useful bits even for a finite interior input. */
    const float cases[][2] = {
        {0x1.ffe960p-1f, 0x1.306cd6p-6f},
        {0x1.ffe002p-1f, 0x1.6a0078p-6f},
        {0x1.fffe00p-1f, 0x1.6a0a04p-8f},
        {0x1.fffe02p-1f, 0x1.6954d2p-8f},
        {0x1.fffffep-1f, 0x1.6a09e6p-12f},
        {0x1.fe0000p-1f, 0x1.6a2818p-4f},
        {0.5f, 0x1.0c1524p+0f},
        {0.0f, 0x1.921fb6p+0f}
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i)
    {
        const float expected = cases[i][1];
        ExpectNear(ScalarAcos(cases[i][0]), expected, 2e-6f * expected);
        ExpectNear(ScalarAcos(-cases[i][0]), 0x1.921fb6p+1f - expected, 2e-6f);
    }
    ExpectNear(ScalarAcos(1.0f), 0.0f, 0.0f);
    ExpectNear(ScalarAcos(2.0f), 0.0f, 0.0f);
    ExpectNear(ScalarAcos(-1.0f), 0x1.921fb6p+1f, 0.0f);
    ExpectNear(ScalarAcos(-2.0f), 0x1.921fb6p+1f, 0.0f);
    TestScalarWrap();
    TestScalarSinCos();
    LAIUE_TEST_SUCCESS();
}
