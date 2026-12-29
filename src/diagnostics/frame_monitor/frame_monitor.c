#include "frame_monitor/frame_monitor.h"

#include "math/sample_statistics.h"
#include "platform/system.h"

#include <string.h>

_Static_assert(LAIUE_FRAME_MONITOR_MAXIMUM_HISTORY <= SAMPLE_STATISTICS_LIMIT,
               "frame history too large");

#define ZONE_NAME_CAPACITY 32u
#define ZONE_STACK_DEPTH 16u
#define ZONE_GROUPS 3u

static const uint32_t zoneBase[ZONE_GROUPS + 1u] = {0u, 4u, 16u, LAIUE_FRAME_MONITOR_MAXIMUM_ZONES};

struct LaiueFrameMonitor
{
    LaiueFrameMonitorDesc desc;
    char zoneNames[LAIUE_FRAME_MONITOR_MAXIMUM_ZONES][ZONE_NAME_CAPACITY];
    uint32_t zoneCount;

    /* Кольцо истории: длительность кадра и время каждой зоны в нём. */
    uint64_t *frameNanoseconds;
    uint64_t *zoneNanoseconds[ZONE_GROUPS];
    uint32_t head; /* куда пишется следующий кадр */
    uint32_t filled;
    uint64_t totalFrames;
    uint64_t totalSpikes;

    /* Текущий кадр. */
    uint64_t frameStart;
    bool inFrame;
    uint64_t currentZones[LAIUE_FRAME_MONITOR_MAXIMUM_ZONES];
    uint32_t stackZone[ZONE_STACK_DEPTH];
    uint64_t stackStart[ZONE_STACK_DEPTH];
    uint32_t stackDepth;

    uint64_t spikeThreshold;
    uint32_t framesUntilMedian;
    uint32_t zeroFrames;

    LaiueFrameMonitorSpike *spikes;
    uint32_t spikeHead;
    uint32_t spikeFilled;

    uint64_t *scratch; /* historyFrames: копия для выбора перцентилей */
};

static uint64_t SpikeThreshold(const LaiueFrameMonitorDesc *desc, uint64_t median)
{
    const uint64_t budget = desc->budgetNanoseconds != 0u ? desc->budgetNanoseconds : UINT64_MAX;
    const uint32_t percent = desc->spikeMedianPercent;
    if (median == 0u || percent == 0u)
        return budget;

    /* Делим до умножения, сохраняя вклад остатка и ограничивая результат бюджетом. */
    const uint64_t whole = median / 100u;
    const uint64_t fraction = (median % 100u) * percent / 100u;
    if (fraction >= budget || whole > (budget - fraction) / percent)
        return budget;
    return whole * percent + fraction;
}

bool LaiueFrameMonitorCreate(const LaiueFrameMonitorDesc *desc, LaiueFrameMonitor **outMonitor)
{
    if (outMonitor != NULL)
        *outMonitor = NULL;
    if (desc == NULL || outMonitor == NULL || desc->structSize < sizeof(*desc) ||
        desc->historyFrames < 16u || desc->historyFrames > LAIUE_FRAME_MONITOR_MAXIMUM_HISTORY ||
        desc->spikeCapacity == 0u || desc->spikeCapacity > 4096u)
        return false;
    LaiueFrameMonitor *monitor = PlatformAllocate(sizeof(*monitor), true);
    if (monitor == NULL)
        return false;
    monitor->desc = *desc;
    monitor->desc.structSize = sizeof(monitor->desc);
    monitor->spikeThreshold = SpikeThreshold(desc, 0u);
    const size_t history = desc->historyFrames;
    monitor->frameNanoseconds = PlatformAllocate(history * sizeof(uint64_t), false);
    monitor->scratch = PlatformAllocate(history * sizeof(uint64_t), false);
    monitor->spikes = PlatformAllocate(desc->spikeCapacity * sizeof(LaiueFrameMonitorSpike), false);
    if (monitor->frameNanoseconds == NULL || monitor->scratch == NULL || monitor->spikes == NULL)
    {
        LaiueFrameMonitorDestroy(monitor);
        return false;
    }
    *outMonitor = monitor;
    return true;
}

void LaiueFrameMonitorDestroy(LaiueFrameMonitor *monitor)
{
    if (monitor == NULL)
        return;
    PlatformFree(monitor->frameNanoseconds);
    for (uint32_t group = 0u; group < ZONE_GROUPS; ++group)
        PlatformFree(monitor->zoneNanoseconds[group]);
    PlatformFree(monitor->scratch);
    PlatformFree(monitor->spikes);
    PlatformFree(monitor);
}

void LaiueFrameMonitorReset(LaiueFrameMonitor *monitor)
{
    if (monitor == NULL)
        return;
    monitor->head = 0u;
    monitor->filled = 0u;
    monitor->totalFrames = 0u;
    monitor->totalSpikes = 0u;
    monitor->inFrame = false;
    monitor->stackDepth = 0u;
    monitor->spikeThreshold = SpikeThreshold(&monitor->desc, 0u);
    monitor->framesUntilMedian = 0u;
    monitor->zeroFrames = 0u;
    monitor->spikeHead = 0u;
    monitor->spikeFilled = 0u;
}

static uint32_t ZoneGroup(uint32_t zone)
{
    return zone < zoneBase[1] ? 0u : (zone < zoneBase[2] ? 1u : 2u);
}

static bool EnsureZoneHistory(LaiueFrameMonitor *monitor, uint32_t count, bool clear)
{
    uint32_t first = 0u;
    while (first < ZONE_GROUPS && monitor->zoneNanoseconds[first])
        ++first;
    for (uint32_t group = first; group < ZONE_GROUPS && zoneBase[group] < count; ++group)
    {
        const size_t width = zoneBase[group + 1u] - zoneBase[group];
        uint64_t *block =
            PlatformAllocate(monitor->desc.historyFrames * width * sizeof(*block), clear);
        if (!block)
        {
            for (uint32_t i = first; i < group; ++i)
            {
                PlatformFree(monitor->zoneNanoseconds[i]);
                monitor->zoneNanoseconds[i] = NULL;
            }
            return false;
        }
        monitor->zoneNanoseconds[group] = block;
    }
    return true;
}

bool LaiueFrameMonitorReserveZones(LaiueFrameMonitor *monitor, uint32_t count)
{
    /* A reserved block may stay inactive while the history fills. */
    return monitor && count <= LAIUE_FRAME_MONITOR_MAXIMUM_ZONES &&
           EnsureZoneHistory(monitor, count, true);
}

uint32_t LaiueFrameMonitorRegisterZone(LaiueFrameMonitor *monitor, const char *name)
{
    if (monitor == NULL || name == NULL || name[0] == '\0')
        return LAIUE_FRAME_MONITOR_INVALID_ZONE;
    char copy[ZONE_NAME_CAPACITY] = {0};
    uint32_t length = 0u;
    while (name[length] != '\0' && length + 1u < ZONE_NAME_CAPACITY)
    {
        copy[length] = name[length];
        ++length;
    }
    for (uint32_t zone = 0u; zone < monitor->zoneCount; ++zone)
        if (memcmp(monitor->zoneNames[zone], copy, ZONE_NAME_CAPACITY) == 0)
            return zone;
    if (monitor->zoneCount == LAIUE_FRAME_MONITOR_MAXIMUM_ZONES)
        return LAIUE_FRAME_MONITOR_INVALID_ZONE;
    /* Only late registration needs zeroed historical rows. Future writes
     * clear unused columns, so no existing frames need to be moved. */
    const uint32_t zone = monitor->zoneCount;
    if (!monitor->zoneNanoseconds[ZoneGroup(zone)] &&
        !EnsureZoneHistory(monitor, zone + 1u, monitor->filled != 0u))
        return LAIUE_FRAME_MONITOR_INVALID_ZONE;
    ++monitor->zoneCount;
    monitor->currentZones[zone] = 0u;
    memcpy(monitor->zoneNames[zone], copy, ZONE_NAME_CAPACITY);
    return zone;
}

const char *LaiueFrameMonitorZoneName(const LaiueFrameMonitor *monitor, uint32_t zone)
{
    return monitor == NULL || zone >= monitor->zoneCount ? NULL : monitor->zoneNames[zone];
}

static void RecordSpike(LaiueFrameMonitor *monitor, uint64_t duration, uint64_t threshold,
                        const uint64_t *zones, uint32_t zoneCount)
{
    LaiueFrameMonitorSpike *spike = &monitor->spikes[monitor->spikeHead];
    memset(spike, 0, sizeof(*spike));
    spike->structSize = sizeof(*spike);
    spike->frameIndex = monitor->totalFrames;
    spike->durationNanoseconds = duration;
    spike->thresholdNanoseconds = threshold;
    for (uint32_t slot = 0u; slot < LAIUE_FRAME_MONITOR_SPIKE_ZONES; ++slot)
        spike->zone[slot] = LAIUE_FRAME_MONITOR_INVALID_ZONE;
    for (uint32_t zone = 0u; zone < zoneCount; ++zone)
    {
        uint64_t value = zones[zone];
        uint32_t id = zone;
        for (uint32_t slot = 0u; slot < LAIUE_FRAME_MONITOR_SPIKE_ZONES && value != 0u; ++slot)
            if (spike->zone[slot] == LAIUE_FRAME_MONITOR_INVALID_ZONE ||
                value > spike->zoneNanoseconds[slot])
            {
                const uint64_t movedValue = spike->zoneNanoseconds[slot];
                const uint32_t movedId = spike->zone[slot];
                spike->zoneNanoseconds[slot] = value;
                spike->zone[slot] = id;
                value = movedId == LAIUE_FRAME_MONITOR_INVALID_ZONE ? 0u : movedValue;
                id = movedId;
            }
    }
    monitor->spikeHead = (monitor->spikeHead + 1u) % monitor->desc.spikeCapacity;
    if (monitor->spikeFilled < monitor->desc.spikeCapacity)
        ++monitor->spikeFilled;
    ++monitor->totalSpikes;
}

static void CommitFrame(LaiueFrameMonitor *monitor, uint64_t duration, const uint64_t *zones,
                        uint32_t zoneCount)
{
    if (duration > monitor->spikeThreshold)
        RecordSpike(monitor, duration, monitor->spikeThreshold, zones, zoneCount);

    if (monitor->desc.spikeMedianPercent != 0u)
    {
        if (monitor->filled == monitor->desc.historyFrames &&
            monitor->frameNanoseconds[monitor->head] == 0u)
            --monitor->zeroFrames;
        if (duration == 0u)
            ++monitor->zeroFrames;
    }
    monitor->frameNanoseconds[monitor->head] = duration;
    if (++monitor->head == monitor->desc.historyFrames)
        monitor->head = 0u;
    if (monitor->filled < monitor->desc.historyFrames)
        ++monitor->filled;
    ++monitor->totalFrames;

    if (monitor->desc.spikeMedianPercent == 0u)
        return;
    /* Нулевую медиану может изменить только положительный замер. При
     * положительной медиане порог обновляется раз в четверть окна. */
    if (monitor->framesUntilMedian != 0u)
    {
        if (--monitor->framesUntilMedian != 0u)
            return;
    }
    else if (duration == 0u)
        return;
    /* A lower median covered by zeros needs no copy or partition. */
    const uint32_t rank = (monitor->filled - 1u) / 2u;
    uint64_t median = 0u;
    if (monitor->zeroFrames <= rank)
    {
        memcpy(monitor->scratch, monitor->frameNanoseconds, monitor->filled * sizeof(uint64_t));
        median = SampleSelect(monitor->scratch, monitor->filled, rank);
    }
    monitor->spikeThreshold = SpikeThreshold(&monitor->desc, median);
    monitor->framesUntilMedian = median == 0u ? 0u : monitor->desc.historyFrames / 4u;
}

void LaiueFrameMonitorBeginFrame(LaiueFrameMonitor *monitor)
{
    if (monitor == NULL)
        return;
    /* Clear whole blocks for fixed-width stores in EndFrame. A new zone
     * registered mid-frame starts at zero as well. */
    if (monitor->zoneCount > zoneBase[2])
        memset(monitor->currentZones, 0, sizeof(monitor->currentZones));
    else
        memset(monitor->currentZones, 0, zoneBase[2] * sizeof(uint64_t));
    monitor->stackDepth = 0u;
    monitor->inFrame = true;
    monitor->frameStart = PlatformMonotonicNanoseconds();
}

/* Fixed-width copies for the fully initialized internal row. */
static inline void StoreMeasuredGroup(LaiueFrameMonitor *monitor, uint32_t group)
{
    const uint32_t start = zoneBase[group];
    if (monitor->zoneCount > start)
    {
        const size_t width = zoneBase[group + 1u] - start;
        memcpy(monitor->zoneNanoseconds[group] + monitor->head * width,
               monitor->currentZones + start, width * sizeof(uint64_t));
    }
}

void LaiueFrameMonitorEndFrame(LaiueFrameMonitor *monitor)
{
    if (monitor == NULL || !monitor->inFrame)
        return;
    const uint64_t now = PlatformMonotonicNanoseconds();
    /* Незакрытые зоны закрываются концом кадра. */
    while (monitor->stackDepth != 0u)
    {
        --monitor->stackDepth;
        monitor->currentZones[monitor->stackZone[monitor->stackDepth]] +=
            now - monitor->stackStart[monitor->stackDepth];
    }
    monitor->inFrame = false;
    StoreMeasuredGroup(monitor, 0u);
    StoreMeasuredGroup(monitor, 1u);
    StoreMeasuredGroup(monitor, 2u);
    CommitFrame(monitor, now - monitor->frameStart, monitor->currentZones, monitor->zoneCount);
}

void LaiueFrameMonitorBeginZone(LaiueFrameMonitor *monitor, uint32_t zone)
{
    if (monitor == NULL || !monitor->inFrame || zone >= monitor->zoneCount ||
        monitor->stackDepth == ZONE_STACK_DEPTH)
        return;
    monitor->stackZone[monitor->stackDepth] = zone;
    monitor->stackStart[monitor->stackDepth] = PlatformMonotonicNanoseconds();
    ++monitor->stackDepth;
}

void LaiueFrameMonitorEndZone(LaiueFrameMonitor *monitor, uint32_t zone)
{
    if (monitor == NULL || monitor->stackDepth == 0u ||
        monitor->stackZone[monitor->stackDepth - 1u] != zone)
        return;
    --monitor->stackDepth;
    monitor->currentZones[zone] +=
        PlatformMonotonicNanoseconds() - monitor->stackStart[monitor->stackDepth];
}

void LaiueFrameMonitorSubmitFrame(LaiueFrameMonitor *monitor, uint64_t durationNanoseconds,
                                  const uint64_t *zoneNanoseconds, uint32_t zoneCount)
{
    if (monitor == NULL || monitor->inFrame || (zoneNanoseconds == NULL && zoneCount != 0u))
        return;
    if (zoneCount > monitor->zoneCount)
        zoneCount = monitor->zoneCount;
    for (uint32_t group = 0u; zoneBase[group] < monitor->zoneCount; ++group)
    {
        const uint32_t start = zoneBase[group];
        const uint32_t end = zoneBase[group + 1u];
        const uint32_t used = end - start;
        const uint32_t copied =
            zoneCount <= start ? 0u : (zoneCount < end ? zoneCount : end) - start;
        uint64_t *row = monitor->zoneNanoseconds[group] + (size_t)monitor->head * used;
        if (copied)
            memcpy(row, zoneNanoseconds + start, copied * sizeof(*row));
        /* Once the ring is full, never-registered columns are already zero.
         * Missing registered samples must still clear the reused slot. */
        if (copied < used &&
            (monitor->filled != monitor->desc.historyFrames || zoneCount < monitor->zoneCount))
            memset(row + copied, 0, (used - copied) * sizeof(*row));
    }
    CommitFrame(monitor, durationNanoseconds, zoneNanoseconds, zoneCount);
}

static bool Summarize(const LaiueFrameMonitor *monitor, int64_t zone,
                      LaiueFrameMonitorSummary *outSummary)
{
    if (monitor == NULL || outSummary == NULL || outSummary->structSize < sizeof(*outSummary))
        return false;
    const uint32_t structSize = outSummary->structSize;
    memset(outSummary, 0, sizeof(*outSummary));
    outSummary->structSize = structSize;
    outSummary->totalFrames = monitor->totalFrames;
    outSummary->totalSpikes = monitor->totalSpikes;
    const uint32_t count = monitor->filled;
    outSummary->frames = count;
    if (count == 0u)
        return true;
    uint64_t *values = monitor->scratch;
    uint64_t sum = 0u;
    uint64_t maximum = 0u;
    const uint64_t *source = monitor->frameNanoseconds;
    size_t stride = 1u;
    if (zone >= 0)
    {
        const uint32_t group = ZoneGroup((uint32_t)zone);
        source = monitor->zoneNanoseconds[group] + ((uint32_t)zone - zoneBase[group]);
        stride = zoneBase[group + 1u] - zoneBase[group];
    }
    for (uint32_t index = 0u; index < count; ++index)
    {
        const uint64_t value = source[index * stride];
        values[index] = value;
        sum += value;
        if (value > maximum)
            maximum = value;
    }
    outSummary->maximumNanoseconds = maximum;
    outSummary->meanNanoseconds = SampleMean(values, count, sum, maximum);
    /* If the sum wrapped, the true value exceeds count * 10^12 and
     * the correct rate in thousandths of a frame per second is zero. */
    if (zone < 0 && sum != 0u && outSummary->meanNanoseconds == sum / count)
        outSummary->framesPerSecondMilli = (uint64_t)count * UINT64_C(1000000000000) / sum;
    uint32_t first = 0u;
    outSummary->p50Nanoseconds = SamplePercentile(values, count, 500u, &first, maximum);
    outSummary->p90Nanoseconds = SamplePercentile(values, count, 900u, &first, maximum);
    outSummary->p99Nanoseconds = SamplePercentile(values, count, 990u, &first, maximum);
    outSummary->p999Nanoseconds = SamplePercentile(values, count, 999u, &first, maximum);
    return true;
}

bool LaiueFrameMonitorGetSummary(const LaiueFrameMonitor *monitor,
                                 LaiueFrameMonitorSummary *outSummary)
{
    return Summarize(monitor, -1, outSummary);
}

bool LaiueFrameMonitorGetZoneSummary(const LaiueFrameMonitor *monitor, uint32_t zone,
                                     LaiueFrameMonitorSummary *outSummary)
{
    if (monitor == NULL || zone >= monitor->zoneCount)
        return false;
    return Summarize(monitor, (int64_t)zone, outSummary);
}

uint32_t LaiueFrameMonitorSpikeCount(const LaiueFrameMonitor *monitor)
{
    return monitor == NULL ? 0u : monitor->spikeFilled;
}

bool LaiueFrameMonitorGetSpike(const LaiueFrameMonitor *monitor, uint32_t index,
                               LaiueFrameMonitorSpike *outSpike)
{
    if (monitor == NULL || outSpike == NULL || outSpike->structSize < sizeof(*outSpike) ||
        index >= monitor->spikeFilled)
        return false;
    const uint32_t capacity = monitor->desc.spikeCapacity;
    const uint32_t slot = (monitor->spikeHead + capacity - 1u - index) % capacity;
    const uint32_t structSize = outSpike->structSize;
    *outSpike = monitor->spikes[slot];
    outSpike->structSize = structSize;
    return true;
}
