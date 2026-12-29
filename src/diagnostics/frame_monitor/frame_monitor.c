#include "frame_monitor/frame_monitor.h"

#include "math/sample_statistics.h"
#include "platform/system.h"

#include <string.h>

_Static_assert(LAIUE_FRAME_MONITOR_MAXIMUM_HISTORY <= SAMPLE_STATISTICS_LIMIT,
               "frame history too large");

#define ZONE_NAME_CAPACITY 32u
#define ZONE_STACK_DEPTH 16u

struct LaiueFrameMonitor
{
    LaiueFrameMonitorDesc desc;
    char zoneNames[LAIUE_FRAME_MONITOR_MAXIMUM_ZONES][ZONE_NAME_CAPACITY];
    uint32_t zoneCount;
    uint32_t zoneStride;

    /* Кольцо истории: длительность кадра и время каждой зоны в нём. */
    uint64_t *frameNanoseconds;
    uint64_t *zoneNanoseconds; /* historyFrames × zoneStride */
    uint32_t head;             /* куда пишется следующий кадр */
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
    PlatformFree(monitor->zoneNanoseconds);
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
    /* Copy only live rows. Reallocating the whole buffer can move many
     * megabytes of unwritten storage during initial zone registration. */
    const uint32_t stride = monitor->zoneStride;
    if (monitor->zoneCount == stride)
    {
        const uint32_t wider = stride ? 4u * stride : 4u;
        uint64_t *history =
            PlatformAllocate((size_t)monitor->desc.historyFrames * wider * sizeof(*history), false);
        if (!history)
            return LAIUE_FRAME_MONITOR_INVALID_ZONE;
        if (stride)
            for (size_t i = 0u; i < monitor->filled; ++i)
                memcpy(history + i * wider, monitor->zoneNanoseconds + i * stride,
                       stride * sizeof(*history));
        PlatformFree(monitor->zoneNanoseconds);
        monitor->zoneNanoseconds = history;
        monitor->zoneStride = wider;
    }
    const uint32_t zone = monitor->zoneCount++;
    monitor->currentZones[zone] = 0u;
    for (size_t i = 0u; i < monitor->filled; ++i)
        monitor->zoneNanoseconds[i * monitor->zoneStride + zone] = 0u;
    memcpy(monitor->zoneNames[zone], copy, ZONE_NAME_CAPACITY);
    return zone;
}

const char *LaiueFrameMonitorZoneName(const LaiueFrameMonitor *monitor, uint32_t zone)
{
    return monitor == NULL || zone >= monitor->zoneCount ? NULL : monitor->zoneNames[zone];
}

static void RecordSpike(LaiueFrameMonitor *monitor, uint64_t duration, uint64_t threshold,
                        const uint64_t *zones)
{
    LaiueFrameMonitorSpike *spike = &monitor->spikes[monitor->spikeHead];
    memset(spike, 0, sizeof(*spike));
    spike->structSize = sizeof(*spike);
    spike->frameIndex = monitor->totalFrames;
    spike->durationNanoseconds = duration;
    spike->thresholdNanoseconds = threshold;
    for (uint32_t slot = 0u; slot < LAIUE_FRAME_MONITOR_SPIKE_ZONES; ++slot)
        spike->zone[slot] = LAIUE_FRAME_MONITOR_INVALID_ZONE;
    for (uint32_t zone = 0u; zone < monitor->zoneCount; ++zone)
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
    uint64_t *row = NULL;
    if (monitor->zoneCount)
    {
        row = &monitor->zoneNanoseconds[(size_t)monitor->head * monitor->zoneStride];
        if (zoneCount)
            memcpy(row, zones, zoneCount * sizeof(*row));
        if (zoneCount < monitor->zoneCount)
            memset(row + zoneCount, 0, (monitor->zoneCount - zoneCount) * sizeof(*row));
    }
    if (duration > monitor->spikeThreshold)
        RecordSpike(monitor, duration, monitor->spikeThreshold, row);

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
    memset(monitor->currentZones, 0, monitor->zoneCount * sizeof(uint64_t));
    monitor->stackDepth = 0u;
    monitor->inFrame = true;
    monitor->frameStart = PlatformMonotonicNanoseconds();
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
    for (uint32_t index = 0u; index < count; ++index)
    {
        const uint64_t value =
            zone < 0 ? monitor->frameNanoseconds[index]
                     : monitor->zoneNanoseconds[(size_t)index * monitor->zoneStride + (size_t)zone];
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
