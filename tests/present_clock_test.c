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

static void CheckQueueStall(void)
{
    PresentClock clock = {0};
    (void)PresentClockEarly(&clock, 1000, 1000, 1, 1);
    (void)PresentClockEarly(&clock, 2900, 2000, 2, 2);
    const int64_t pending = PresentClockReady(&clock, 2900, 4010);
    Expect(!PresentClockIdle(pending, 4011, 600), "a blocked queue is not an idle application");
    Expect(PresentClockEarly(&clock, 4011, 4000, 4, 4),
           "a fast frame after a queue stall does not present immediately");
    Expect(PresentClockIdle(pending, 4610, 600), "idle flush still runs after a stall");
    (void)PresentClockEarly(&clock, 5050, 5000, 5, 14);
    Expect(PresentClockReady(&clock, 5050, 6070) == 6070 && clock.previous == 5050,
           "a composited stream retains the full render interval");
    clock = (PresentClock){0};
    Expect(PresentClockReady(&clock, 100, 200) == 200 && clock.previous == 0,
           "a missing refresh sample still arms the idle timer");
}

static void CheckRefresh(int64_t period)
{
    PresentClock clock = {0};
    int64_t sync = 1000000;
    Expect(!PresentClockEarly(&clock, sync + period - 1, sync, UINT32_MAX, 0), "first frame");
    sync += period;
    Expect(PresentClockEarly(&clock, sync + 1, sync, 0, 0), "skip early frame across wrap");
    Expect(!PresentClockEarly(&clock, sync + period / 2, sync, 0, 0), "slow render");
    const int64_t deadline = sync + period - period / 4;
    Expect(!PresentClockEarly(&clock, deadline - 1, sync, 0, 0), "slow near deadline");
    Expect(!PresentClockEarly(&clock, deadline, sync, 0, 0), "late frame");
    Expect(!PresentClockEarly(&clock, deadline + 1, sync, 0, 0), "late replacement");
    sync += period * 2;
    Expect(!PresentClockEarly(&clock, sync, sync, 2, 0), "resume after pause");
    Expect(PresentClockEarly(&clock, sync + 1, sync, 2, 0), "missed refresh sample");
    Expect(!PresentClockEarly(&clock, sync + 3 * period, sync, 2, 0), "stale");
    Expect(!PresentClockEarly(&clock, sync + 3 * period + 1, sync, 2, 0), "still stale");
    Expect(!PresentClockEarly(&clock, sync + 3 * period + 2, sync + 4 * period, 6, 0), "future");
    Expect(!PresentClockEarly(&clock, sync + 3 * period + 3, 0, 0, 0), "missing");

    // At most one queued and one replacement present per refresh.
    clock = (PresentClock){0};
    (void)PresentClockEarly(&clock, sync - 1, sync - period, UINT32_MAX, UINT32_MAX);
    const int64_t normal = sync + period - period / 4;
    (void)PresentClockEarly(&clock, normal - 1, sync, 0, 0);
    Expect(PresentClockEarly(&clock, normal, sync, 0, 0), "fast paced output can wait");
    const int64_t latest = sync + period - period / 8;
    (void)PresentClockEarly(&clock, latest - 2, sync, 0, 0);
    Expect(PresentClockEarly(&clock, latest - 1, sync, 0, 0), "last replacement");
    Expect(!PresentClockEarly(&clock, latest, sync, 0, 0), "leave time for the GPU");
    Expect(!PresentClockEarly(&clock, latest + 1, sync, 0, 0), "deadline stays open");
    sync += period;
    (void)PresentClockEarly(&clock, sync + period * 7 / 10, sync, 1, 2);
    Expect(!PresentClockEarly(&clock, sync + period * 78 / 100, sync, 1, 2),
           "slower render reserves three frame intervals");
    sync += period;
    (void)PresentClockEarly(&clock, sync + period - period / 4 - 1, sync, 2, 6);
    Expect(!PresentClockEarly(&clock, sync + period - period / 4, sync, 2, 6),
           "composited output keeps the full margin");
    sync += period * 2;
    (void)PresentClockEarly(&clock, sync + period - period / 4 - 1, sync, 4, 7);
    Expect(!PresentClockEarly(&clock, sync + period - period / 4, sync, 4, 7),
           "a missed refresh restores the full margin");
}

LAIUE_TEST_ENTRY(PresentClockTestEntryPoint)
{
    CheckQueueStall();
    Expect(!PresentClockMailbox('0', true, false), "explicit immediate mode");
    Expect(PresentClockMailbox(0, true, false), "default windowed mode");
    Expect(PresentClockMailbox('1', true, false), "explicit mailbox");
    Expect(!PresentClockMailbox(0, false, false), "hidden");
    Expect(!PresentClockMailbox(0, true, true), "VSync");
    Expect(!PresentClockIdle(0, 1000, 100), "already presented");
    Expect(!PresentClockIdle(901, 1000, 100), "keep the newest frame while rendering");
    Expect(PresentClockIdle(900, 1000, 100), "submit the final frame on idle");
    CheckRefresh(333333);
    CheckRefresh(166667);
    CheckRefresh(69444);
    CheckRefresh(41667);
    CheckRefresh(20833);
    PresentClock clock = {.sync = 1000, .period = 100, .previous = 1099, .refresh = 15};
    Expect(!PresentClockEarly(&clock, 1101, 1100, 1, 0), "different output");
    Expect(!PresentClockEarly(&clock, 1102, 1090, 0, 0), "backwards sample");
    LAIUE_TEST_SUCCESS();
}
