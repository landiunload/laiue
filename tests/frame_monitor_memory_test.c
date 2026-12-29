#include "platform/system.h"
#include "test_runtime.h"

#include <string.h>

static uint32_t attempts;
static uint32_t failAt;
static uint32_t live;

static void *TestAllocate(size_t size, bool zero)
{
    if (++attempts >= failAt)
        return NULL;
    void *block = PlatformAllocate(size, zero);
    if (block)
    {
        if (!zero)
            memset(block, 0xa5, size);
        ++live;
    }
    return block;
}

static void TestFree(void *block)
{
    if (block)
        --live;
    PlatformFree(block);
}

/* Exercise real failure paths without hooks in the module's public ABI. */
#define PlatformAllocate TestAllocate
#define PlatformFree TestFree
#include "frame_monitor/frame_monitor.c"

static void Check(bool ok, const char *reason)
{
    if (!ok)
    {
        LaiueTestRuntimeWrite(reason);
        LaiueTestRuntimeExit(1);
    }
}

LAIUE_TEST_ENTRY(FrameMonitorMemoryEntry)
{
    const LaiueFrameMonitorDesc desc = {
        .structSize = sizeof(desc), .historyFrames = 16u, .spikeCapacity = 1u};
    LaiueFrameMonitor *monitor = NULL;
    failAt = UINT32_MAX;
    Check(LaiueFrameMonitorCreate(&desc, &monitor), "monitor creation");
    const uint32_t initial = live;
    failAt = attempts + 3u;
    Check(!LaiueFrameMonitorReserveZones(monitor, 64u) && live == initial,
          "failed reservation rolls back all new blocks");
    Check(LaiueFrameMonitorRegisterZone(monitor, "first") == LAIUE_FRAME_MONITOR_INVALID_ZONE,
          "failed registration does not consume an id");
    failAt = UINT32_MAX;
    Check(LaiueFrameMonitorRegisterZone(monitor, "first") == 0u, "retry registration");
    const uint64_t value = 42u;
    for (uint32_t i = 0u; i < 32u; ++i)
        LaiueFrameMonitorSubmitFrame(monitor, value, &value, 1u);
    failAt = attempts + 2u;
    Check(!LaiueFrameMonitorReserveZones(monitor, 64u) && live == initial + 1u,
          "failed growth retains previous storage");
    LaiueFrameMonitorSummary result = {.structSize = sizeof(result)};
    Check(LaiueFrameMonitorGetZoneSummary(monitor, 0u, &result) && result.meanNanoseconds == value,
          "failed growth preserves history");
    failAt = UINT32_MAX;
    Check(LaiueFrameMonitorReserveZones(monitor, 64u), "retry reservation");
    const uint32_t before = attempts;
    failAt = before + 1u;
    Check(LaiueFrameMonitorRegisterZone(monitor, "second") == 1u &&
              LaiueFrameMonitorGetZoneSummary(monitor, 1u, &result) &&
              result.maximumNanoseconds == 0u,
          "never-registered columns stay zero after wrap");
    LaiueFrameMonitorReset(monitor);
    for (uint32_t i = 2u; i < LAIUE_FRAME_MONITOR_MAXIMUM_ZONES; ++i)
    {
        const char name[] = {'z', (char)('0' + i / 10u), (char)('0' + i % 10u), 0};
        Check(LaiueFrameMonitorRegisterZone(monitor, name) == i, "register reserved zone");
        LaiueFrameMonitorSubmitFrame(monitor, value, &value, 1u);
    }
    Check(attempts == before, "no allocation within reserved capacity");
    LaiueFrameMonitorDestroy(monitor);
    Check(live == 0u, "all blocks released");
    LAIUE_TEST_SUCCESS();
}
