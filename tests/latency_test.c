#include "latency/latency_service.h"
#include "test_runtime.h"

#include <stdbool.h>
#include <string.h>

static uint64_t samples[LAIUE_LATENCY_MAXIMUM_SAMPLES];
static uint64_t scratch[LAIUE_LATENCY_MAXIMUM_SAMPLES];

static void Expect(bool condition, const char *message)
{
    if (!condition)
    {
        LaiueTestRuntimeWrite(message);
        LaiueTestRuntimeWrite("\n");
        LaiueTestRuntimeExit(1);
    }
}

static LaiueModuleStatus LAIUE_MODULE_CALL RefusePublication(void *context,
                                                             const LaiueModuleServiceV1 *service)
{
    uint32_t *calls = context;
    ++*calls;
    Expect(service->table == LaiueLatencyGetStaticServiceV1() &&
               service->tableSize == sizeof(LaiueLatencyServiceV1),
           "publish the static table");
    return LAIUE_MODULE_DUPLICATE_SERVICE;
}

static void TestService(void)
{
    const LaiueModuleApiV1 *module = LaiueLatencyGetStaticModuleApiV1();
    const LaiueLatencyServiceV1 *service = LaiueLatencyGetStaticServiceV1();
    Expect(module && module->abiVersion == LAIUE_MODULE_ABI_VERSION_1 &&
               module->descriptor.requiresCount == 0u && module->descriptor.providesCount == 1u &&
               module->descriptor.providesServices && module->descriptor.providesServices[0] &&
               memcmp(module->descriptor.providesServices[0], LAIUE_LATENCY_SERVICE_NAME,
                      sizeof(LAIUE_LATENCY_SERVICE_NAME)) == 0,
           "standalone latency provider");
    Expect(service && service->structSize >= sizeof(*service) &&
               service->abiVersion == LAIUE_LATENCY_SERVICE_ABI_VERSION_1 && service->init &&
               service->submit && service->summarize,
           "complete latency service");

    uint32_t calls = 0u;
    LaiueModuleHostV1 host = {.structSize = offsetof(LaiueModuleHostV1, publishService),
                              .abiVersion = LAIUE_MODULE_ABI_VERSION_1,
                              .context = &calls,
                              .publishService = RefusePublication};
    void *context = &host;
    Expect(!module->create(&host, &context) && !context && calls == 0u, "short host table");
    host.structSize = sizeof(host);
    host.abiVersion = 0u;
    Expect(!module->create(&host, &context) && calls == 0u, "unsupported host ABI");
    host.abiVersion = LAIUE_MODULE_ABI_VERSION_1;
    Expect(!module->create(&host, &context) && !context && calls == 1u, "publication refused");

    LaiueLatencyWindowV1 window = {.structSize = sizeof(window)};
    LaiueLatencySummaryV1 result = {.structSize = sizeof(result)};
    Expect(service->init(&window, samples, 2u) && service->submit(&window, UINT64_MAX) &&
               service->submit(&window, 2u) &&
               service->summarize(&window, 2u, scratch, 2u, &result) &&
               result.meanNanoseconds == (UINT64_C(1) << 63u) && result.p50Nanoseconds == 2u &&
               result.p95Nanoseconds == UINT64_MAX && result.overBudget == 1u,
           "overflowing sum, lower median and strict budget");
    Expect(service->submit(&window, UINT64_MAX) && service->submit(&window, UINT64_MAX) &&
               service->summarize(&window, 0u, scratch, 2u, &result) &&
               result.meanNanoseconds == UINT64_MAX && result.overBudget == 0u,
           "maximum mean and disabled budget");
    Expect(service->init(&window, samples, 1u) &&
               service->summarize(&window, 1u, NULL, 0u, &result) && result.count == 0u &&
               result.overBudget == 0u && result.meanNanoseconds == 0u &&
               result.p50Nanoseconds == 0u && result.p90Nanoseconds == 0u &&
               result.p95Nanoseconds == 0u && result.p99Nanoseconds == 0u &&
               result.p999Nanoseconds == 0u && result.maximumNanoseconds == 0u,
           "reinitialization clears the window and empty summary");
}

static uint64_t Sample(uint32_t index)
{
    return (index * 47u + index / 5u) % 103u;
}

static void TestWindow(uint32_t count)
{
    static uint64_t sorted[1001];
    LaiueLatencyWindowV1 window = {.structSize = sizeof(window)};
    Expect(LaiueLatencyInit(&window, samples, count) == 1u, "initialize ring");
    const uint32_t skip = count + 3u;
    for (uint32_t i = 0u; i < skip + count; ++i)
        Expect(LaiueLatencySubmit(&window, Sample(i)) == 1u, "submit across wraparound");

    /* Independently regenerate and insertion-sort only the surviving samples. */
    uint64_t sum = 0u;
    uint32_t over = 0u;
    for (uint32_t i = 0u; i < count; ++i)
    {
        const uint64_t value = Sample(skip + i);
        sum += value;
        if (value > 51u)
            ++over;
        uint32_t slot = i;
        while (slot && sorted[slot - 1u] > value)
        {
            sorted[slot] = sorted[slot - 1u];
            --slot;
        }
        sorted[slot] = value;
    }
    for (uint32_t pass = 0u; pass < 2u; ++pass)
    {
        LaiueLatencySummaryV1 result = {.structSize = sizeof(result)};
        Expect(LaiueLatencySummarize(&window, 51u, scratch, count, &result) == 1u &&
                   result.count == count && result.overBudget == over &&
                   result.meanNanoseconds == sum / count &&
                   result.p50Nanoseconds == sorted[count - 1u - count / 2u] &&
                   result.p90Nanoseconds == sorted[count - 1u - count / 10u] &&
                   result.p95Nanoseconds == sorted[count - 1u - count / 20u] &&
                   result.p99Nanoseconds == sorted[count - 1u - count / 100u] &&
                   result.p999Nanoseconds == sorted[count - 1u - count / 1000u] &&
                   result.maximumNanoseconds == sorted[count - 1u],
               "nearest ranks match sorted reference");
    }
    for (uint32_t i = 0u; i < count; ++i)
        Expect(samples[(skip + i) % count] == Sample(skip + i), "summary preserves ring order");
}

static void TestMaximumWindow(void)
{
    LaiueLatencyWindowV1 window = {.structSize = sizeof(window)};
    LaiueLatencySummaryV1 result = {.structSize = sizeof(result)};
    Expect(LaiueLatencyInit(&window, samples, 65536u) == 1u, "maximum capacity");
    for (uint32_t i = 65536u; i > 0u; --i)
        Expect(LaiueLatencySubmit(&window, i) == 1u, "descending sample");
    Expect(LaiueLatencySummarize(&window, 65535u, scratch, 65536u, &result) &&
               result.count == 65536u && result.overBudget == 1u &&
               result.meanNanoseconds == 32768u && result.p50Nanoseconds == 32768u &&
               result.p90Nanoseconds == 58983u && result.p95Nanoseconds == 62260u &&
               result.p99Nanoseconds == 64881u && result.p999Nanoseconds == 65471u &&
               result.maximumNanoseconds == 65536u,
           "maximum history with distinct tail ranks");
}

static void TestSkewedPartitions(void)
{
    /* Reverse the swaps a middle-pivot selection would make if every
     * successive pivot were the minimum. The ranks are known exactly. */
    const uint32_t n = 8192u;
    LaiueLatencyWindowV1 window = {.structSize = sizeof(window)};
    LaiueLatencySummaryV1 result = {.structSize = sizeof(result)};
    Expect(LaiueLatencyInit(&window, samples, n), "skewed window");
    for (uint32_t i = 0u; i < n; ++i)
        Expect(LaiueLatencySubmit(&window, i), "skewed sample");
    for (uint32_t i = n; i > 0u; --i)
    {
        const uint32_t mid = i - 1u + (n - i) / 2u;
        const uint64_t swap = samples[i - 1u];
        samples[i - 1u] = samples[mid];
        samples[mid] = swap;
    }
    Expect(LaiueLatencySummarize(&window, 0u, scratch, n, &result) &&
               result.p50Nanoseconds == 4095u && result.p90Nanoseconds == 7372u &&
               result.p95Nanoseconds == 7782u && result.p99Nanoseconds == 8110u &&
               result.p999Nanoseconds == 8183u,
           "skewed partitions retain exact nearest ranks");
}

static void TestFailures(void)
{
    union
    {
        LaiueLatencyWindowV1 window;
        uint64_t words[4];
    } state = {.window = {.structSize = sizeof(LaiueLatencyWindowV1)}};
    LaiueLatencyWindowV1 *window = &state.window;
    LaiueLatencySummaryV1 result = {.structSize = sizeof(result), .count = 42u};
    Expect(LaiueLatencyInit(window, samples, 4u) && LaiueLatencySubmit(window, 0u) &&
               LaiueLatencySubmit(window, 3u),
           "partial window");
    unsigned char before[sizeof(*window)];
    unsigned char sentinel[sizeof(result)];
    memcpy(before, window, sizeof(before));
    memcpy(sentinel, &result, sizeof(sentinel));
    Expect(!LaiueLatencyInit(NULL, samples, 4u) && !LaiueLatencyInit(window, NULL, 4u) &&
               !LaiueLatencyInit(window, samples, 0u) &&
               !LaiueLatencyInit(window, samples, LAIUE_LATENCY_MAXIMUM_SAMPLES + 1u) &&
               !LaiueLatencyInit(window, state.words, 4u) && !LaiueLatencySubmit(NULL, 1u),
           "invalid initialization and submission");
    Expect(!LaiueLatencySummarize(NULL, 1u, scratch, 2u, &result) &&
               !LaiueLatencySummarize(window, 1u, scratch, 2u, NULL) &&
               !LaiueLatencySummarize(window, 1u, NULL, 2u, &result) &&
               !LaiueLatencySummarize(window, 1u, scratch, 1u, &result) &&
               !LaiueLatencySummarize(window, 1u, samples + 3u, 2u, &result) &&
               !LaiueLatencySummarize(window, 1u, state.words, 2u, &result) &&
               !LaiueLatencySummarize(window, 1u, &result.meanNanoseconds, 2u, &result),
           "invalid or overlapping summary storage");
    --result.structSize;
    Expect(!LaiueLatencySummarize(window, 1u, scratch, 2u, &result), "short summary");
    ++result.structSize;
    --window->structSize;
    Expect(!LaiueLatencyInit(window, samples, 4u) && !LaiueLatencySubmit(window, 7u) &&
               !LaiueLatencySummarize(window, 1u, scratch, 2u, &result),
           "short window");
    ++window->structSize;
    window->count = 5u;
    Expect(!LaiueLatencySubmit(window, 7u) &&
               !LaiueLatencySummarize(window, 1u, scratch, 5u, &result),
           "count exceeds capacity");
    window->count = 2u;
    window->next = 4u;
    Expect(!LaiueLatencySubmit(window, 7u), "cursor outside ring");
    window->next = 2u;
    Expect(memcmp(before, window, sizeof(before)) == 0 &&
               memcmp(sentinel, &result, sizeof(sentinel)) == 0 && samples[0] == 0u &&
               samples[1] == 3u,
           "failure preserves window, samples and output");
    Expect(LaiueLatencySummarize(window, 1u, samples + 4u, 2u, &result) && result.count == 2u &&
               result.meanNanoseconds == 1u && result.p50Nanoseconds == 0u &&
               result.overBudget == 1u,
           "adjacent scratch need only fit the current sample count");

    union
    {
        LaiueLatencySummaryV1 summary;
        uint64_t ring[4];
    } shared = {.summary = {.structSize = sizeof(result)}};
    Expect(LaiueLatencyInit(window, shared.ring, 4u) &&
               !LaiueLatencySummarize(window, 0u, NULL, 0u, &shared.summary),
           "an empty summary cannot overwrite the ring");
}

LAIUE_TEST_ENTRY(LatencyTestEntryPoint)
{
    static const uint32_t counts[] = {1u,  2u,   3u,   19u,  20u,   21u,
                                      99u, 100u, 101u, 999u, 1000u, 1001u};
    TestService();
    for (size_t i = 0u; i < sizeof(counts) / sizeof(counts[0]); ++i)
        TestWindow(counts[i]);
    TestMaximumWindow();
    TestSkewedPartitions();
    TestFailures();
    LAIUE_TEST_SUCCESS();
}
