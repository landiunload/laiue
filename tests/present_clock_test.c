#include "render/present_clock.h"
#include "test_runtime.h"

static void Expect(bool condition, const char *message)
{
    if (!condition)
    {
        LaiueTestRuntimeWrite(message);
        LaiueTestRuntimeExit(1);
    }
}

static void CheckRefresh(int64_t period)
{
    PresentClock clock = {0};
    int64_t sync = 1000000;
    Expect(!PresentClockEarly(&clock, sync + period - 1, sync, UINT32_MAX), "first frame");
    sync += period;
    Expect(PresentClockEarly(&clock, sync + 1, sync, 0), "skip early frame across wrap");
    Expect(!PresentClockEarly(&clock, sync + period / 2, sync, 0), "slow render");
    const int64_t deadline = sync + period - period / 4;
    Expect(!PresentClockEarly(&clock, deadline - 1, sync, 0), "slow near deadline");
    Expect(!PresentClockEarly(&clock, deadline, sync, 0), "late frame");
    Expect(!PresentClockEarly(&clock, deadline + 1, sync, 0), "late replacement");
    sync += period * 2;
    Expect(!PresentClockEarly(&clock, sync, sync, 2), "resume after pause");
    Expect(PresentClockEarly(&clock, sync + 1, sync, 2), "missed refresh sample");
    Expect(!PresentClockEarly(&clock, sync + 3 * period, sync, 2), "stale");
    Expect(!PresentClockEarly(&clock, sync + 3 * period + 1, sync, 2), "still stale");
    Expect(!PresentClockEarly(&clock, sync + 3 * period + 2, sync + 4 * period, 6), "future");
    Expect(!PresentClockEarly(&clock, sync + 3 * period + 3, 0, 0), "missing");
}

LAIUE_TEST_ENTRY(PresentClockTestEntryPoint)
{
    CheckRefresh(333333);
    CheckRefresh(166667);
    CheckRefresh(69444);
    CheckRefresh(41667);
    CheckRefresh(20833);
    PresentClock clock = {1000, 100, 1099, 15};
    Expect(!PresentClockEarly(&clock, 1101, 1100, 1), "different output");
    Expect(!PresentClockEarly(&clock, 1102, 1090, 0), "backwards sample");
    LAIUE_TEST_SUCCESS();
}
