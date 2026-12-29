/* Same input for one-shot and chunked parsing. No file I/O in the timer. */
#include "benchmark_csv.h"
#include "csv/csv.h"
#include "platform/system.h"

#include <string.h>

typedef struct Result
{
    uint64_t checksum;
    uint32_t rows;
} Result;

static bool Accept(void *context, const LaiueCsvFieldV1 *fields, uint32_t count)
{
    Result *result = context;
    if (count != 4u)
        return false;
    uint64_t sum = 0u;
    for (uint32_t i = 0u; i < count; ++i)
    {
        const uint32_t n = fields[i].size;
        sum = sum * 257u + n;
        if (n)
            sum += (uint8_t)fields[i].data[0] + (uint8_t)fields[i].data[n - 1u];
    }
    result->checksum += sum;
    ++result->rows;
    return true;
}

static uint64_t Measure(const char *scenario, const char *input, size_t size, uint32_t rows,
                        size_t chunk, uint32_t repeats)
{
    LaiueCsvParserV1 parser = {.structSize = sizeof(parser)};
    char row[256];
    LaiueCsvFieldV1 fields[4];
    Result result = {0};
    const uint64_t start = PlatformMonotonicNanoseconds();
    for (uint32_t i = 0; i < repeats; ++i)
    {
        if (LaiueCsvInit(&parser, ',', row, sizeof(row), fields, 4u, Accept, &result))
            LaiueTestRuntimeExit(1);
        for (size_t offset = 0u; offset < size;)
        {
            const size_t n = size - offset < chunk ? size - offset : chunk;
            if (LaiueCsvFeed(&parser, input + offset, n))
                LaiueTestRuntimeExit(2);
            offset += n;
        }
        if (LaiueCsvFinish(&parser) || parser.offset != size)
            LaiueTestRuntimeExit(3);
    }
    const uint64_t elapsed = PlatformMonotonicNanoseconds() - start;
    if (result.rows != rows * repeats || !result.checksum)
        LaiueTestRuntimeExit(4);
    LaiueTestRuntimeWrite(scenario);
    BenchmarkColumn(size);
    BenchmarkColumn(chunk);
    BenchmarkColumn(repeats);
    BenchmarkColumn(sizeof(parser) + sizeof(row) + sizeof(fields));
    BenchmarkColumn(elapsed);
    BenchmarkColumn(result.checksum);
    LaiueTestRuntimeWrite("\n");
    return result.checksum;
}

static void Run(const char *name, const char *record, size_t length)
{
    static char input[512u * 1024u];
    const uint32_t rows = (uint32_t)(sizeof(input) / length);
    for (uint32_t i = 0; i < rows; ++i)
    {
        memcpy(input + length * i, record, length);
        input[length * i] = (char)('0' + i % 10u);
    }
    const size_t size = length * rows;
    const uint64_t sum = Measure(name, input, size, rows, size, 8u);
    if (sum != Measure(name, input, size, rows, 4096u, 8u) ||
        sum != Measure(name, input, size, rows, 13u, 8u))
        LaiueTestRuntimeExit(5);
}

LAIUE_TEST_ENTRY(CsvBenchmarkEntryPoint)
{
    static const char small[] = "1,2,,3\n";
    static const char plain[] = "1234,steel,125.70,inventory-2026\r\n";
    static const char quoted[] = "1234,\"Open, then \"\"Save\"\"\",\"line 1\r\nline 2\",en\n";
    static const char longText[] =
        "1234,ui.start,\"Select a device to continue. Changes to this setting will take "
        "effect the next time the application starts. Return to this menu to restore "
        "the previous settings.\",en\r\n";
    LaiueTestRuntimeWrite("scenario,input_bytes,chunk,repeats,parser_and_buffers,ns,checksum\n");
    Run("short", small, sizeof(small) - 1u);
    Run("plain", plain, sizeof(plain) - 1u);
    Run("quoted", quoted, sizeof(quoted) - 1u);
    Run("localization", longText, sizeof(longText) - 1u);
    LAIUE_TEST_SUCCESS();
}
