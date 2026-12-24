#include "profile/profile_service.h"
#include "test_runtime.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

static union
{
    uint64_t alignment;
    uint8_t bytes[2048];
} allocation;
static uint32_t allocationCount;
static uint32_t freeCount;
static uint32_t failureCount;
static bool failAllocation;

static void Expect(bool condition, const char *message)
{
    if (condition)
        return;
    ++failureCount;
    LaiueTestRuntimeWrite(message);
    LaiueTestRuntimeWrite("\n");
}

static void *LAIUE_MODULE_CALL TestAllocate(void *context, uint64_t size)
{
    (void)context;
    if (failAllocation || size > sizeof(allocation.bytes) || allocationCount != 0u)
        return NULL;
    ++allocationCount;
    return allocation.bytes;
}

static void LAIUE_MODULE_CALL TestFree(void *context, void *memory)
{
    (void)context;
    if (memory == allocation.bytes)
        ++freeCount;
}

static RendererGpuTimingV1 MakeTiming(uint64_t frameIndex, uint64_t nanoseconds)
{
    RendererGpuTimingV1 timing = {
        .structSize = sizeof(RendererGpuTimingV1),
        .flags = RENDERER_GPU_TIMING_SUPPORTED | RENDERER_GPU_TIMING_VALID,
        .frameIndex = frameIndex,
        .durationNanoseconds = nanoseconds,
    };
    return timing;
}

static uint64_t ReferenceDuration(uint32_t pattern, uint32_t frame, uint32_t *random)
{
    switch (pattern)
    {
    case 0u: return 1000u + frame;
    case 1u: return 1000u - frame;
    case 2u: return (frame & 1u) != 0u ? UINT64_MAX - frame : 1u + frame;
    case 3u: return 1u + frame % 4u;
    case 4u: return UINT64_MAX;
    case 6u: return 1000u + (frame + 59u) % 120u;
    case 7u:
    {
        const uint32_t position = frame % 120u;
        return 1u + (position < 60u ? position : 119u - position);
    }
    default:
        *random ^= *random << 13;
        *random ^= *random >> 17;
        *random ^= *random << 5;
        return 1u + (*random % 100000u);
    }
}

static void CheckRollingReference(const LaiueGraphicsProfileServiceV1 *service,
                                  LaiueGraphicsProfileHistory *history)
{
    uint64_t reference[LAIUE_GRAPHICS_PROFILE_HISTORY_CAPACITY];
    uint64_t sorted[LAIUE_GRAPHICS_PROFILE_HISTORY_CAPACITY];
    for (uint32_t pattern = 0u; pattern < 8u; ++pattern)
    {
        service->reset(history);
        uint32_t count = 0u;
        uint32_t random = 0x9322a57u;
        for (uint32_t frame = 0u; frame < 3u * LAIUE_GRAPHICS_PROFILE_HISTORY_CAPACITY + 17u;
             ++frame)
        {
            const uint64_t duration = ReferenceDuration(pattern, frame, &random);
            const RendererGpuTimingV1 timing = MakeTiming(frame, duration);
            Expect(service->submitTiming(history, &timing) == LAIUE_GRAPHICS_PROFILE_OK,
                   "reference sample accepted");
            if (count == LAIUE_GRAPHICS_PROFILE_HISTORY_CAPACITY)
            {
                memmove(reference, reference + 1u, (size_t)(count - 1u) * sizeof(*reference));
                --count;
            }
            reference[count++] = duration;
            memcpy(sorted, reference, (size_t)count * sizeof(*sorted));
            // Independent selection sort of the chronological reference window.
            for (uint32_t first = 0u; first < count; ++first)
            {
                uint32_t minimum = first;
                for (uint32_t other = first + 1u; other < count; ++other)
                    if (sorted[other] < sorted[minimum]) minimum = other;
                const uint64_t swap = sorted[first];
                sorted[first] = sorted[minimum];
                sorted[minimum] = swap;
            }
            const uint64_t upper = sorted[count / 2u];
            const uint64_t median = (count & 1u) != 0u ? upper :
                sorted[count / 2u - 1u] + (upper - sorted[count / 2u - 1u]) / 2u;
            LaiueGraphicsProfileSummaryV1 summary = {.structSize = sizeof(summary)};
            Expect(service->getSummary(history, &summary) == LAIUE_GRAPHICS_PROFILE_OK &&
                       summary.sampleCount == count && summary.latestFrameIndex == frame &&
                       summary.latestNanoseconds == duration &&
                       summary.minimumNanoseconds == sorted[0] &&
                       summary.maximumNanoseconds == sorted[count - 1u] &&
                       summary.medianNanoseconds == median &&
                       summary.p95Nanoseconds == sorted[(count * 95u + 99u) / 100u - 1u],
                   "rolling summary matches independently sorted chronology");
            LaiueGraphicsProfileSummaryV1 repeated = {.structSize = sizeof(repeated)};
            Expect(service->getSummary(history, &repeated) == LAIUE_GRAPHICS_PROFILE_OK &&
                       memcmp(&summary, &repeated, sizeof(summary)) == 0,
                   "summary reads leave the next summary unchanged");
            Expect(service->submitTiming(history, &timing) == LAIUE_GRAPHICS_PROFILE_OUT_OF_ORDER,
                   "rejected duplicate never changes the history");
        }
    }
}

LAIUE_TEST_ENTRY(GraphicsProfileTestEntryPoint)
{
    const LaiueGraphicsProfileServiceV1 *service =
        LaiueGraphicsProfileGetStaticServiceV1();
    LaiueModuleHostV1 host;
    memset(&host, 0, sizeof(host));
    host.structSize = sizeof(host);
    host.abiVersion = LAIUE_MODULE_ABI_VERSION_1;
    host.allocate = TestAllocate;
    host.free = TestFree;

    LaiueGraphicsProfileHistory *history = NULL;
    Expect(service != NULL && service->structSize == sizeof(*service),
           "profile service reports its ABI size");
    failAllocation = true;
    Expect(service->historyCreate(&host, &history) == LAIUE_GRAPHICS_PROFILE_OUT_OF_MEMORY &&
               history == NULL,
           "failed host allocation is reported without a partial history");
    failAllocation = false;
    Expect(service->historyCreate(&host, &history) == LAIUE_GRAPHICS_PROFILE_OK &&
               history != NULL && allocationCount == 1u,
           "history uses one host allocation");

    LaiueGraphicsProfileSummaryV1 summary = {
        .structSize = sizeof(summary),
    };
    Expect(service->getSummary(history, &summary) == LAIUE_GRAPHICS_PROFILE_EMPTY &&
               summary.structSize == sizeof(summary) && summary.sampleCount == 0u,
           "empty history is explicit");
    summary.structSize--;
    Expect(service->getSummary(history, &summary) == LAIUE_GRAPHICS_PROFILE_INVALID_ARGUMENT,
           "short output ABI is rejected");
    summary.structSize = sizeof(summary);

    RendererGpuTimingV1 timing = MakeTiming(0u, 10u);
    timing.flags = 0u;
    Expect(service->submitTiming(history, &timing) == LAIUE_GRAPHICS_PROFILE_UNSUPPORTED,
           "unsupported backend sample is rejected");
    timing.flags = RENDERER_GPU_TIMING_SUPPORTED;
    Expect(service->submitTiming(history, &timing) == LAIUE_GRAPHICS_PROFILE_INVALID_SAMPLE,
           "incomplete sample is rejected");
    timing = MakeTiming(0u, 0u);
    Expect(service->submitTiming(history, &timing) == LAIUE_GRAPHICS_PROFILE_INVALID_SAMPLE,
           "zero-duration sample is rejected");
    timing = MakeTiming(0u, 10u);
    timing.structSize--;
    Expect(service->submitTiming(history, &timing) == LAIUE_GRAPHICS_PROFILE_INVALID_SAMPLE,
           "short timing ABI is rejected");

    timing.structSize = sizeof(timing);
    for (uint64_t frame = 0u; frame < 4u; ++frame)
    {
        timing = MakeTiming(frame, (frame + 1u) * 10u);
        Expect(service->submitTiming(history, &timing) == LAIUE_GRAPHICS_PROFILE_OK,
               "valid frame timing is accepted");
    }
    Expect(service->submitTiming(history, &timing) == LAIUE_GRAPHICS_PROFILE_OUT_OF_ORDER,
           "duplicate frame timing is rejected");
    summary.structSize = sizeof(summary);
    Expect(service->getSummary(history, &summary) == LAIUE_GRAPHICS_PROFILE_OK &&
               summary.sampleCount == 4u && summary.latestFrameIndex == 3u &&
               summary.latestNanoseconds == 40u && summary.minimumNanoseconds == 10u &&
               summary.medianNanoseconds == 25u && summary.p95Nanoseconds == 40u &&
               summary.maximumNanoseconds == 40u,
           "median and nearest-rank p95 are correct for an even sample count");

    service->reset(history);
    for (uint64_t frame = 0u; frame < LAIUE_GRAPHICS_PROFILE_HISTORY_CAPACITY; ++frame)
    {
        timing = MakeTiming(frame, 100u + frame);
        Expect(service->submitTiming(history, &timing) == LAIUE_GRAPHICS_PROFILE_OK,
               "sample enters bounded rolling history");
    }
    Expect(allocationCount == 1u,
           "submitting samples performs no additional allocation");
    timing = MakeTiming(LAIUE_GRAPHICS_PROFILE_HISTORY_CAPACITY, 7u);
    Expect(service->submitTiming(history, &timing) == LAIUE_GRAPHICS_PROFILE_OK,
           "new sample replaces the oldest history entry");
    summary.structSize = sizeof(summary);
    Expect(service->getSummary(history, &summary) == LAIUE_GRAPHICS_PROFILE_OK &&
               summary.sampleCount == LAIUE_GRAPHICS_PROFILE_HISTORY_CAPACITY &&
               summary.latestFrameIndex == LAIUE_GRAPHICS_PROFILE_HISTORY_CAPACITY &&
               summary.minimumNanoseconds == 7u && summary.maximumNanoseconds == 219u &&
               summary.medianNanoseconds == 159u && summary.p95Nanoseconds == 213u,
           "rolling window evicts the oldest sample and sorts percentiles correctly");

    service->reset(history);
    timing = MakeTiming(0u, UINT64_MAX);
    Expect(service->submitTiming(history, &timing) == LAIUE_GRAPHICS_PROFILE_OK,
           "largest representable duration is accepted");
    summary.structSize = sizeof(summary);
    Expect(service->getSummary(history, &summary) == LAIUE_GRAPHICS_PROFILE_OK &&
               summary.minimumNanoseconds == UINT64_MAX &&
               summary.medianNanoseconds == UINT64_MAX &&
               summary.p95Nanoseconds == UINT64_MAX &&
               summary.maximumNanoseconds == UINT64_MAX,
           "single-sample statistics do not overflow");

    CheckRollingReference(service, history);
    Expect(allocationCount == 1u, "reference rolling updates and reads never allocate");
    service->historyDestroy(history);
    Expect(freeCount == 1u, "history releases its host allocation");
    if (failureCount != 0u)
        LaiueTestRuntimeExit(1);
    LAIUE_TEST_SUCCESS();
}
