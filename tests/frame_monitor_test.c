#include "frame_monitor/frame_monitor_service.h"
#include "platform/system.h"
#include "test_runtime.h"

#include <stddef.h>
#include <string.h>

static void Expect(bool condition, const char *message)
{
    if (!condition)
    {
        LaiueTestRuntimeWrite("Frame monitor failure: ");
        LaiueTestRuntimeWrite(message);
        LaiueTestRuntimeWrite("\n");
        LaiueTestRuntimeExit(1);
    }
}

static uint32_t randomState = 0x2545F491u;

static uint32_t NextRandom(void)
{
    randomState ^= randomState << 13u;
    randomState ^= randomState >> 17u;
    randomState ^= randomState << 5u;
    return randomState;
}

static LaiueFrameMonitor *Create(uint32_t history, uint64_t budget, uint32_t medianPercent)
{
    LaiueFrameMonitorDesc desc = {sizeof(desc), history, budget, medianPercent, 8u};
    LaiueFrameMonitor *monitor = NULL;
    Expect(LaiueFrameMonitorCreate(&desc, &monitor), "create");
    return monitor;
}

static LaiueFrameMonitorSummary Summary(const LaiueFrameMonitor *monitor)
{
    LaiueFrameMonitorSummary summary;
    memset(&summary, 0, sizeof(summary));
    summary.structSize = sizeof(summary);
    Expect(LaiueFrameMonitorGetSummary(monitor, &summary), "summary");
    return summary;
}

/* Эталон перцентиля по ближайшему рангу: сортировка вставками. */
static uint64_t ReferencePercentile(const uint64_t *values, uint32_t count, uint32_t perMille)
{
    static uint64_t sorted[1024];
    memcpy(sorted, values, count * sizeof(uint64_t));
    for (uint32_t index = 1u; index < count; ++index)
    {
        const uint64_t value = sorted[index];
        uint32_t position = index;
        while (position != 0u && sorted[position - 1u] > value)
        {
            sorted[position] = sorted[position - 1u];
            --position;
        }
        sorted[position] = value;
    }
    uint64_t rank = ((uint64_t)count * perMille + 999u) / 1000u;
    return sorted[(rank == 0u ? 1u : rank) - 1u];
}

static void TestPercentiles(void)
{
    LaiueFrameMonitorDesc bad = {sizeof(bad), 8u, 0u, 0u, 8u};
    LaiueFrameMonitor *none = NULL;
    Expect(!LaiueFrameMonitorCreate(&bad, &none) && none == NULL, "tiny history rejected");

    for (uint32_t trial = 0u; trial < 20u; ++trial)
    {
        const uint32_t history = 16u + NextRandom() % 1000u;
        LaiueFrameMonitor *monitor = Create(history, 0u, 0u);
        static uint64_t values[1024];
        const uint32_t frames = history + NextRandom() % 300u;
        for (uint32_t frame = 0u; frame < frames; ++frame)
        {
            /* Много одинаковых значений проверяют выбор при равенствах. */
            const uint64_t duration = (uint64_t)(NextRandom() % 50u) * 100000u + 1u;
            LaiueFrameMonitorSubmitFrame(monitor, duration, NULL, 0u);
            values[frame % history] = duration;
        }
        const LaiueFrameMonitorSummary summary = Summary(monitor);
        Expect(summary.frames == history && summary.totalFrames == frames, "window counts");
        Expect(summary.p50Nanoseconds == ReferencePercentile(values, history, 500u), "p50");
        Expect(summary.p90Nanoseconds == ReferencePercentile(values, history, 900u), "p90");
        Expect(summary.p99Nanoseconds == ReferencePercentile(values, history, 990u), "p99");
        Expect(summary.p999Nanoseconds == ReferencePercentile(values, history, 999u), "p99.9");
        Expect(summary.maximumNanoseconds == ReferencePercentile(values, history, 1000u), "max");
        LaiueFrameMonitorDestroy(monitor);
    }

    LaiueFrameMonitor *steady = Create(60u, 0u, 0u);
    for (uint32_t frame = 0u; frame < 60u; ++frame)
        LaiueFrameMonitorSubmitFrame(steady, 16666667u, NULL, 0u);
    const LaiueFrameMonitorSummary summary = Summary(steady);
    Expect(summary.meanNanoseconds == 16666667u && summary.framesPerSecondMilli == 59999u,
           "steady 60 Hz mean and rate");
    LaiueFrameMonitorDestroy(steady);
}

static void TestSpikes(void)
{
    LaiueFrameMonitor *monitor = Create(64u, 20000000u, 300u);
    const uint32_t simulation = LaiueFrameMonitorRegisterZone(monitor, "simulation");
    const uint32_t render = LaiueFrameMonitorRegisterZone(monitor, "render");
    const uint32_t ui = LaiueFrameMonitorRegisterZone(monitor, "ui");
    const uint32_t audio = LaiueFrameMonitorRegisterZone(monitor, "audio");
    Expect(LaiueFrameMonitorRegisterZone(monitor, "render") == render, "zone names are unique");
    Expect(simulation == 0u && audio == 3u, "zone ids are dense");
    uint64_t zones[4] = {4000000u, 3000000u, 500000u, 200000u};
    for (uint32_t frame = 0u; frame < 64u; ++frame)
        LaiueFrameMonitorSubmitFrame(monitor, 8000000u, zones, 4u);
    Expect(LaiueFrameMonitorSpikeCount(monitor) == 0u, "steady frames are not spikes");

    /* Вдвое длиннее медианы, но в бюджете и ниже 300 %: не спайк. */
    LaiueFrameMonitorSubmitFrame(monitor, 16000000u, zones, 4u);
    Expect(LaiueFrameMonitorSpikeCount(monitor) == 0u, "within budget and below median factor");
    /* 3,5 медианы — спайк по медиане, хотя бюджет не превышен. */
    zones[1] = 20000000u;
    LaiueFrameMonitorSubmitFrame(monitor, 28000000u, zones, 4u);
    Expect(LaiueFrameMonitorSpikeCount(monitor) == 1u, "median spike recorded");
    LaiueFrameMonitorSpike spike;
    memset(&spike, 0, sizeof(spike));
    spike.structSize = sizeof(spike);
    Expect(LaiueFrameMonitorGetSpike(monitor, 0u, &spike), "spike read");
    Expect(spike.durationNanoseconds == 28000000u && spike.thresholdNanoseconds == 20000000u &&
               spike.frameIndex == 65u,
           "spike values");
    Expect(spike.zone[0] == render && spike.zone[1] == simulation && spike.zone[2] == ui &&
               spike.zoneNanoseconds[0] == 20000000u,
           "heaviest zones first");
    const char *name = LaiueFrameMonitorZoneName(monitor, spike.zone[0]);
    Expect(name != NULL && memcmp(name, "render", 7u) == 0, "zone name");

    for (uint32_t extra = 0u; extra < 10u; ++extra)
        LaiueFrameMonitorSubmitFrame(monitor, 50000000u + extra, zones, 4u);
    Expect(LaiueFrameMonitorSpikeCount(monitor) == 8u, "spike log is bounded");
    Expect(LaiueFrameMonitorGetSpike(monitor, 0u, &spike) && spike.durationNanoseconds == 50000009u,
           "newest spike first");
    LaiueFrameMonitorSummary zoneSummary;
    memset(&zoneSummary, 0, sizeof(zoneSummary));
    zoneSummary.structSize = sizeof(zoneSummary);
    Expect(LaiueFrameMonitorGetZoneSummary(monitor, simulation, &zoneSummary) &&
               zoneSummary.p50Nanoseconds == 4000000u,
           "zone percentiles");
    Expect(!LaiueFrameMonitorGetZoneSummary(monitor, 40u, &zoneSummary), "unknown zone");
    LaiueFrameMonitorReset(monitor);
    Expect(Summary(monitor).frames == 0u && LaiueFrameMonitorSpikeCount(monitor) == 0u, "reset");
    LaiueFrameMonitorDestroy(monitor);
}

static void TestPartialZones(void)
{
    LaiueFrameMonitor *monitor = Create(16u, 100u, 0u);
    const uint32_t first = LaiueFrameMonitorRegisterZone(monitor, "first");
    const uint64_t zones[] = {4u, 16u};
    LaiueFrameMonitorSubmitFrame(monitor, 80u, zones, 2u);
    const uint32_t late = LaiueFrameMonitorRegisterZone(monitor, "late");
    LaiueFrameMonitorSummary summary = {.structSize = sizeof(summary)};
    Expect(LaiueFrameMonitorGetZoneSummary(monitor, late, &summary) && summary.frames == 1u &&
               summary.maximumNanoseconds == 0u,
           "unregistered zones do not appear in earlier frames");

    for (uint32_t frame = 0u; frame < 16u; ++frame)
        LaiueFrameMonitorSubmitFrame(monitor, 80u, zones, 2u);
    LaiueFrameMonitorSubmitFrame(monitor, 101u, zones, 1u);
    Expect(LaiueFrameMonitorGetZoneSummary(monitor, late, &summary) &&
               summary.meanNanoseconds == 15u,
           "an omitted zone replaces its old sample with zero when the ring wraps");
    LaiueFrameMonitorSpike spike = {.structSize = sizeof(spike)};
    Expect(LaiueFrameMonitorGetSpike(monitor, 0u, &spike) && spike.frameIndex == 17u &&
               spike.zone[0] == first && spike.zoneNanoseconds[0] == 4u &&
               spike.zone[1] == LAIUE_FRAME_MONITOR_INVALID_ZONE,
           "a spike includes only submitted zones");

    LaiueFrameMonitorReset(monitor);
    LaiueFrameMonitorSubmitFrame(monitor, 101u, NULL, 0u);
    Expect(LaiueFrameMonitorGetZoneSummary(monitor, first, &summary) &&
               summary.maximumNanoseconds == 0u && LaiueFrameMonitorGetSpike(monitor, 0u, &spike) &&
               spike.zone[0] == LAIUE_FRAME_MONITOR_INVALID_ZONE,
           "a frame without zones after reset clears the reused row");
    LaiueFrameMonitorDestroy(monitor);
}

static void TestGrowingZones(bool reserve)
{
    LaiueFrameMonitor *monitor = Create(17u, 0u, 0u);
    if (reserve)
    {
        const LaiueFrameMonitorServiceV1 *api = LaiueFrameMonitorGetStaticServiceV1();
        Expect(api && api->structSize >= sizeof(*api) && api->reserveZones &&
                   !api->reserveZones(NULL, 4u) && !api->reserveZones(monitor, 65u) &&
                   api->reserveZones(monitor, 64u) && api->reserveZones(monitor, 0u) &&
                   !api->zoneName(monitor, 0u),
               "reservation does not register zones");
        for (uint32_t i = 0u; i < 17u; ++i)
            LaiueFrameMonitorSubmitFrame(monitor, 1u, NULL, 0u);
    }
    uint64_t row[LAIUE_FRAME_MONITOR_MAXIMUM_ZONES];
    LaiueFrameMonitorSummary result = {.structSize = sizeof(result)};
    for (uint32_t zone = 0u; zone < LAIUE_FRAME_MONITOR_MAXIMUM_ZONES; ++zone)
    {
        const char name[] = {'z', (char)('A' + zone / 10u), (char)('0' + zone % 10u), 0};
        Expect(LaiueFrameMonitorRegisterZone(monitor, name) == zone, "grow zone storage");
        Expect(LaiueFrameMonitorGetZoneSummary(monitor, zone, &result) &&
                   result.maximumNanoseconds == 0u,
               "older samples for a new zone start at zero");
        if (zone != 0u)
        {
            Expect(LaiueFrameMonitorGetZoneSummary(monitor, zone - 1u, &result) &&
                       result.p50Nanoseconds == 17u * (100u * zone + 10u) &&
                       result.maximumNanoseconds == 17u * (100u * zone + 18u),
                   "growth preserves history across a wrapped ring");
            /* The zero must evict frame 2, leaving 3 through 18. Scaling
             * by 17 keeps a one-frame indexing error visible in the mean. */
            LaiueFrameMonitorSubmitFrame(monitor, 1u, NULL, 0u);
            Expect(LaiueFrameMonitorGetZoneSummary(monitor, zone - 1u, &result) &&
                       result.meanNanoseconds == 1600u * zone + 168u,
                   "growth preserves the oldest row");
        }
        for (uint32_t frame = 0u; frame < 19u; ++frame)
        {
            for (uint32_t i = 0u; i <= zone; ++i)
                row[i] = 17u * (100u * (i + 1u) + frame);
            LaiueFrameMonitorSubmitFrame(monitor, 200000u, row, zone + 1u);
        }
    }
    Expect(LaiueFrameMonitorRegisterZone(monitor, "excess") == LAIUE_FRAME_MONITOR_INVALID_ZONE &&
               LaiueFrameMonitorRegisterZone(monitor, "zA0") == 0u,
           "existing zones remain available at capacity");
    for (uint32_t i = 0u; i < LAIUE_FRAME_MONITOR_MAXIMUM_ZONES; ++i)
        Expect(LaiueFrameMonitorGetZoneSummary(monitor, i, &result) &&
                   result.meanNanoseconds == 17u * (100u * (i + 1u) + 10u),
               "all zone rows survive the last wrap");
    /* Overwrite a full ring with shorter prefixes on either side of each block boundary. */
    const uint32_t prefixes[] = {17u, 16u, 5u, 4u, 0u};
    for (size_t n = 0u; n < sizeof(prefixes) / sizeof(prefixes[0]); ++n)
    {
        for (uint32_t frame = 0u; frame < 17u; ++frame)
            LaiueFrameMonitorSubmitFrame(monitor, 200000u, row, prefixes[n]);
        for (uint32_t i = 0u; i < LAIUE_FRAME_MONITOR_MAXIMUM_ZONES; ++i)
            Expect(LaiueFrameMonitorGetZoneSummary(monitor, i, &result) &&
                       result.maximumNanoseconds == (i < prefixes[n] ? row[i] : 0u),
                   "omitted zones across blocks are cleared on reuse");
    }
    LaiueFrameMonitorReset(monitor);
    for (uint32_t frame = 0u; frame < 17u; ++frame)
        LaiueFrameMonitorSubmitFrame(monitor, 200000u, row, LAIUE_FRAME_MONITOR_MAXIMUM_ZONES);
    for (uint32_t frame = 0u; frame < 17u; ++frame)
    {
        LaiueFrameMonitorBeginFrame(monitor);
        LaiueFrameMonitorEndFrame(monitor);
    }
    for (uint32_t i = 0u; i < LAIUE_FRAME_MONITOR_MAXIMUM_ZONES; ++i)
        Expect(LaiueFrameMonitorGetZoneSummary(monitor, i, &result) &&
                   result.maximumNanoseconds == 0u,
               "timed frames overwrite submitted values in every block");
    LaiueFrameMonitorDestroy(monitor);
}

static void TestSpikeThresholds(void)
{
    LaiueFrameMonitorSpike spike = {.structSize = sizeof(spike)};
    LaiueFrameMonitor *monitor = Create(16u, 100u, 0u);
    for (uint32_t frame = 0u; frame < 32u; ++frame)
        LaiueFrameMonitorSubmitFrame(monitor, frame, NULL, 0u);
    LaiueFrameMonitorSubmitFrame(monitor, 100u, NULL, 0u);
    LaiueFrameMonitorSubmitFrame(monitor, 101u, NULL, 0u);
    Expect(LaiueFrameMonitorSpikeCount(monitor) == 1u &&
               LaiueFrameMonitorGetSpike(monitor, 0u, &spike) && spike.thresholdNanoseconds == 100u,
           "only the fixed budget applies when the median factor is disabled");
    LaiueFrameMonitorDestroy(monitor);

    monitor = Create(16u, 0u, 200u);
    LaiueFrameMonitorSubmitFrame(monitor, 10u, NULL, 0u);
    for (uint32_t frame = 0u; frame < 16u; ++frame)
        LaiueFrameMonitorSubmitFrame(monitor, 0u, NULL, 0u);
    for (uint32_t frame = 0u; frame < 9u; ++frame)
        LaiueFrameMonitorSubmitFrame(monitor, 40u, NULL, 0u);
    LaiueFrameMonitorSubmitFrame(monitor, 81u, NULL, 0u);
    Expect(LaiueFrameMonitorSpikeCount(monitor) == 1u &&
               LaiueFrameMonitorGetSpike(monitor, 0u, &spike) && spike.thresholdNanoseconds == 80u,
           "a zero median disables the relative threshold until the first positive median");
    LaiueFrameMonitorReset(monitor);
    LaiueFrameMonitorSubmitFrame(monitor, 10u, NULL, 0u);
    LaiueFrameMonitorSubmitFrame(monitor, 21u, NULL, 0u);
    Expect(LaiueFrameMonitorSpikeCount(monitor) == 1u &&
               LaiueFrameMonitorGetSpike(monitor, 0u, &spike) && spike.thresholdNanoseconds == 20u,
           "reset clears zero samples as well as the threshold");
    LaiueFrameMonitorReset(monitor);
    LaiueFrameMonitorSubmitFrame(monitor, UINT64_MAX, NULL, 0u);
    LaiueFrameMonitorSubmitFrame(monitor, UINT64_MAX, NULL, 0u);
    Expect(LaiueFrameMonitorSpikeCount(monitor) == 0u, "an unrepresentable threshold saturates");
    LaiueFrameMonitorSummary stats = Summary(monitor);
    Expect(stats.meanNanoseconds == UINT64_MAX && stats.framesPerSecondMilli == 0u,
           "the sum may overflow even though the mean is representable");
    LaiueFrameMonitorReset(monitor);
    LaiueFrameMonitorSubmitFrame(monitor, UINT64_MAX, NULL, 0u);
    LaiueFrameMonitorSubmitFrame(monitor, 2u, NULL, 0u);
    stats = Summary(monitor);
    Expect(stats.meanNanoseconds == (UINT64_C(1) << 63u) && stats.framesPerSecondMilli == 0u,
           "a wrapped sum must not manufacture a high frame rate");
    LaiueFrameMonitorDestroy(monitor);

    monitor = Create(512u, 0u, 0u);
    LaiueFrameMonitorSubmitFrame(monitor, UINT64_C(1) << 48u, NULL, 0u);
    for (uint32_t i = 1u; i < 512u; ++i)
        LaiueFrameMonitorSubmitFrame(monitor, 0u, NULL, 0u);
    stats = Summary(monitor);
    Expect(stats.meanNanoseconds == (UINT64_C(1) << 39u) && stats.framesPerSecondMilli == 1u,
           "one extreme value without overflow preserves a nonzero frame rate");
    LaiueFrameMonitorDestroy(monitor);

    monitor = Create(16u, 0u, 50u);
    const uint64_t median = UINT64_MAX - 2u;
    LaiueFrameMonitorSubmitFrame(monitor, median, NULL, 0u);
    LaiueFrameMonitorSubmitFrame(monitor, median / 2u, NULL, 0u);
    LaiueFrameMonitorSubmitFrame(monitor, median / 2u + 1u, NULL, 0u);
    Expect(LaiueFrameMonitorSpikeCount(monitor) == 1u &&
               LaiueFrameMonitorGetSpike(monitor, 0u, &spike) &&
               spike.thresholdNanoseconds == median / 2u,
           "the product can exceed 64 bits even when the threshold fits");
    LaiueFrameMonitorDestroy(monitor);
}

static void TestClock(void)
{
    LaiueFrameMonitor *monitor = Create(16u, 0u, 0u);
    const uint32_t outer = LaiueFrameMonitorRegisterZone(monitor, "outer");
    const uint32_t inner = LaiueFrameMonitorRegisterZone(monitor, "inner");
    LaiueFrameMonitorBeginFrame(monitor);
    LaiueFrameMonitorBeginZone(monitor, outer);
    LaiueFrameMonitorBeginZone(monitor, inner);
    PlatformSleepMilliseconds(5u);
    LaiueFrameMonitorEndZone(monitor, inner);
    LaiueFrameMonitorEndZone(monitor, outer);
    LaiueFrameMonitorBeginZone(monitor, inner); /* закроется концом кадра */
    LaiueFrameMonitorEndFrame(monitor);
    LaiueFrameMonitorSummary frame = Summary(monitor);
    LaiueFrameMonitorSummary outerSummary;
    LaiueFrameMonitorSummary innerSummary;
    memset(&outerSummary, 0, sizeof(outerSummary));
    memset(&innerSummary, 0, sizeof(innerSummary));
    outerSummary.structSize = sizeof(outerSummary);
    innerSummary.structSize = sizeof(innerSummary);
    Expect(LaiueFrameMonitorGetZoneSummary(monitor, outer, &outerSummary) &&
               LaiueFrameMonitorGetZoneSummary(monitor, inner, &innerSummary),
           "zone summaries");
    Expect(innerSummary.maximumNanoseconds >= 4000000u, "sleep is measured");
    Expect(outerSummary.maximumNanoseconds >= innerSummary.maximumNanoseconds - 1000000u &&
               frame.maximumNanoseconds >= outerSummary.maximumNanoseconds,
           "nested zones are contained in the frame");
    const uint64_t first = PlatformMonotonicNanoseconds();
    const uint64_t second = PlatformMonotonicNanoseconds();
    Expect(second >= first, "monotonic clock");
    LaiueFrameMonitorDestroy(monitor);
}

LAIUE_TEST_ENTRY(FrameMonitorTestEntryPoint)
{
#if !defined(LAIUE_DIAGNOSTICS)
    Expect(false, "the frame monitor target must define LAIUE_DIAGNOSTICS for its consumers");
#endif
    TestPercentiles();
    TestSpikes();
    TestPartialZones();
    TestGrowingZones(false);
    TestGrowingZones(true);
    TestSpikeThresholds();
    TestClock();
    LaiueTestRuntimeWrite("frame monitor: passed\n");
    LAIUE_TEST_SUCCESS();
}
