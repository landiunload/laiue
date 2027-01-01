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
    LAIUE_TEST_SUCCESS();
}
