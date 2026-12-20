#include "flow/flow.h"
#include "numeric/decimal_service.h"
#include "platform/system.h"
#include "test_runtime.h"

static void WriteNumber(uint64_t value)
{
    char digits[21];
    char *start = digits + sizeof(digits) - 1u;
    *start = '\0';
    do
    {
        *--start = (char)('0' + value % 10u);
        value /= 10u;
    } while (value != 0u);
    LaiueTestRuntimeWrite(start);
}

static void Report(const char *name, uint64_t start, uint64_t checksum)
{
    const uint64_t elapsed = PlatformMonotonicNanoseconds() - start;
    LaiueTestRuntimeWrite(name);
    WriteNumber(elapsed);
    LaiueTestRuntimeWrite(" ns, checksum ");
    WriteNumber(checksum);
    LaiueTestRuntimeWrite("\n");
}

static void MeasureMulDiv(uint64_t base, const char *name)
{
    uint64_t checksum = 0u;
    const uint64_t start = PlatformMonotonicNanoseconds();
    for (uint32_t i = 0u; i < 1000000u; ++i)
    {
        const uint64_t a = base + i;
        uint64_t result;
        if (!LaiueUInt64TryMulDivFloor(a, 997u, 1000u, &result) ||
            result != (a / 1000u) * 997u + ((a % 1000u) * 997u) / 1000u)
            LaiueTestRuntimeExit(5);
        checksum += result;
    }
    Report(name, start, checksum);
}

static void ParseAmounts(void)
{
    static const struct
    {
        const char *text;
        uint32_t length;
    } samples[] = {
        {"0", 1u},    {"12.34", 5u},     {"109.9", 5u}, {"100000", 6u}, {"999999999999.99", 15u},
        {"0.02", 4u}, {"235830.32", 9u}, {"65.15", 5u}};
    uint64_t checksum = 0u;
    const uint64_t start = PlatformMonotonicNanoseconds();
    for (uint32_t i = 0u; i < 2000000u; ++i)
    {
        const uint32_t index = i % (sizeof(samples) / sizeof(samples[0]));
        int64_t units = 0;
        if (!LaiueDecimalTryParseI64(samples[index].text, samples[index].length, 2u, &units))
            LaiueTestRuntimeExit(1);
        checksum += (uint64_t)units;
    }
    Report("decimal 2000000 amounts: ", start, checksum);
}

static uint64_t Transitions(const LaiueFlowV1 *graph, bool validateEachStep)
{
    uint32_t cursor = 0u;
    uint64_t checksum = 0u;
    const uint64_t start = PlatformMonotonicNanoseconds();
    if (!LaiueFlowValidate(graph))
        LaiueTestRuntimeExit(2);
    for (uint32_t i = 0u; i < 100000u; ++i)
    {
        if ((validateEachStep && !LaiueFlowValidate(graph)) || !LaiueFlowStep(graph, &cursor, 0u))
            LaiueTestRuntimeExit(3);
        checksum += cursor;
    }
    Report(validateEachStep ? "flow validate each: " : "flow validate once: ", start, checksum);
    return checksum;
}

LAIUE_TEST_ENTRY(ApplicationBenchmarkEntryPoint)
{
    ParseAmounts();
    MeasureMulDiv(0u, "muldiv narrow 1000000: ");
    MeasureMulDiv(UINT64_MAX - 999999u, "muldiv wide 1000000: ");
    enum
    {
        nodes = 512
    };
    static uint32_t offsets[nodes + 1];
    static uint32_t targets[nodes];
    for (uint32_t i = 0u; i < nodes; ++i)
    {
        offsets[i + 1u] = i + 1u;
        targets[i] = (i + 1u) % nodes;
    }
    const LaiueFlowV1 graph = {sizeof(graph), nodes, offsets, nodes, targets};
    const uint64_t baseline = Transitions(&graph, true);
    if (Transitions(&graph, false) != baseline)
        LaiueTestRuntimeExit(4);
    LAIUE_TEST_SUCCESS();
}
