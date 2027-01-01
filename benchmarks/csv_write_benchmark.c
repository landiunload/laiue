/* Compare memory and regular file sinks. Include the final buffer drain
 * but exclude open/close, durability and byte-for-byte verification.
 * Set LAIUE_CSV_WRITE_MEMORY_ONLY=1 to skip the regular file. */
#include "benchmark_csv.h"
#include "csv/csv.h"
#include "platform/system.h"
#include "write_buffer/write_buffer.h"

#include <string.h>

static uint8_t output[1024u * 1024u];
static uint8_t storage[4096];

typedef struct Sink
{
    size_t used;
    uint32_t calls;
    PlatformWriteFile file;
} Sink;

static bool Store(void *context, const void *bytes, size_t size)
{
    Sink *sink = context;
    if (size > sizeof(output) - sink->used)
        return false;
    memcpy(output + sink->used, bytes, size);
    sink->used += size;
    ++sink->calls;
    return true;
}

static bool StoreFile(void *context, const void *bytes, size_t size)
{
    Sink *sink = context;
    ++sink->calls;
    sink->used += size;
    return size <= UINT32_MAX && PlatformFileWrite(&sink->file, bytes, (uint32_t)size);
}

static bool ReadBack(const char *path, size_t size)
{
    PlatformReadFile file = {0};
    uint64_t length;
    if (!PlatformFileOpenRead(path, &file, &length))
        return false;
    uint32_t read = 0u;
    bool ok = size == length && size <= sizeof(output) &&
              PlatformFileReadAt(&file, 0u, output, (uint32_t)size, &read) && read == size;
    PlatformFileClose(&file);
    return ok;
}

static void Measure(const char *scenario, const LaiueCsvFieldV1 *fields, uint32_t count,
                    const char *encoded, size_t length, const char *path)
{
    const size_t rows = path ? 2048u : sizeof(output) / length;
    LaiueCsvWriteFn store = path ? StoreFile : Store;
    for (uint32_t pass = 0u; pass < 4u; ++pass)
    {
        const bool buffered = pass == 1u || pass == 2u;
        Sink sink = {0};
        LaiueWriteBuffer buffer = {0};
        LaiueCsvWriteFn write = buffered ? LaiueWriteBufferWrite : store;
        void *context = buffered ? (void *)&buffer : (void *)&sink;
        if (buffered && !LaiueWriteBufferInit(&buffer, storage, sizeof(storage), store, &sink))
            LaiueTestRuntimeExit(1);
        PlatformPathInformation info;
        if (path && (!PlatformGetPathInformationUtf8(path, &info) || info.exists ||
                     !PlatformFileCreateWrite(path, &sink.file)))
            LaiueTestRuntimeExit(6);
        memset(output, 0xa5, sizeof(output));
        bool ok = true;
        const uint64_t start = PlatformMonotonicNanoseconds();
        for (size_t i = 0u; ok && i < rows; ++i)
            ok = LaiueCsvWriteRow(',', fields, count, write, context) == LAIUE_CSV_OK;
        ok = ok && (!buffered || LaiueWriteBufferFlush(&buffer));
        const uint64_t elapsed = PlatformMonotonicNanoseconds() - start;
        if (path)
        {
            PlatformFileCloseWrite(&sink.file);
            ok = ok && ReadBack(path, sink.used);
            ok = PlatformFileDeleteUtf8(path) && ok;
        }
        if (!ok || sink.used != rows * length)
            LaiueTestRuntimeExit(4);
        uint64_t checksum = 0u;
        for (size_t offset = 0u; offset < sink.used; offset += length)
        {
            if (memcmp(output + offset, encoded, length) != 0)
                LaiueTestRuntimeExit(5);
            checksum = checksum * 31u + output[offset] + output[offset + length - 1u];
        }
        LaiueTestRuntimeWrite(scenario);
        BenchmarkColumn(pass / 2u);
        BenchmarkColumn(buffered ? sizeof(storage) : 0u);
        BenchmarkColumn(rows);
        BenchmarkColumn(sink.used);
        BenchmarkColumn(sink.calls);
        BenchmarkColumn(elapsed);
        BenchmarkColumn(checksum);
        LaiueTestRuntimeWrite("\n");
    }
}

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define FIELD(s) {s, sizeof(s) - 1u}
#define RUN(name, fields, row) Measure(name, fields, COUNT(fields), row, sizeof(row) - 1u, NULL)

static void EndRow(char *end)
{
    end[0] = '\r';
    end[1] = '\n';
}

static void MeasureWide(void)
{
    /* Eight distinct 30-byte values, seven commas and CRLF. */
    char values[8][30];
    LaiueCsvFieldV1 fields[COUNT(values)];
    char row[sizeof(values) + COUNT(values) + 1u];
    size_t used = 0u;
    for (size_t i = 0u; i < COUNT(values); ++i)
    {
        if (i)
            row[used++] = ',';
        memset(values[i], 'a' + (int)i, sizeof(values[i]));
        fields[i] = (LaiueCsvFieldV1){values[i], sizeof(values[i])};
        memcpy(row + used, values[i], sizeof(values[i]));
        used += sizeof(values[i]);
    }
    EndRow(row + used);
    Measure("wide", fields, COUNT(fields), row, sizeof(row), NULL);
}

static void MeasureLarge(void)
{
    static char large[8192];
    static char row[2u * sizeof(large) + 4u];
    static const LaiueCsvFieldV1 bulk[] = {{large, sizeof(large)}};
    memset(large, 'x', sizeof(large));
    memcpy(row, large, sizeof(large));
    EndRow(row + sizeof(large));
    Measure("bulk", bulk, 1u, row, sizeof(large) + 2u, NULL);

    static const LaiueCsvFieldV1 mixed[] = {
        FIELD("12"),
        FIELD("item"),
        {large, sizeof(large)},
        FIELD("ok"),
    };
    static const char prefix[] = "12,item,\"";
    static const char suffix[] = "\"\"x\",ok\r\n";
    const size_t quote = sizeof(large) - 2u;
    large[quote] = '"';
    size_t used = sizeof(prefix) - 1u;
    memcpy(row, prefix, used);
    memset(row + used, 'x', quote);
    used += quote;
    memcpy(row + used, suffix, sizeof(suffix) - 1u);
    Measure("mixed", mixed, COUNT(mixed), row, used + sizeof(suffix) - 1u, NULL);

    memset(large, '"', sizeof(large));
    memset(row, '"', sizeof(row) - 2u);
    EndRow(row + sizeof(row) - 2u);
    Measure("quotes", bulk, 1u, row, sizeof(row), NULL);

    /* Isolated quotes trigger a separate escape run for every pair. */
    row[0] = '"';
    used = 1u;
    for (size_t i = 0u; i < sizeof(large); i += 2u)
    {
        row[used++] = large[i] = 'a';
        row[used++] = large[i + 1u] = '"';
        row[used++] = '"';
    }
    row[used++] = '"';
    EndRow(row + used);
    Measure("alternating", bulk, 1u, row, used + 2u, NULL);
}

LAIUE_TEST_ENTRY(CsvWriteBenchmarkEntryPoint)
{
    static const LaiueCsvFieldV1 single[] = {FIELD("x")};
    static const LaiueCsvFieldV1 empty[64] = {0};
    static const LaiueCsvFieldV1 small[] = {FIELD("1"), FIELD("2"), FIELD(""), FIELD("3")};
    static const LaiueCsvFieldV1 plain[] = {FIELD("1234"), FIELD("steel"), FIELD("125.70"),
                                            FIELD("inventory-2026")};
    static const LaiueCsvFieldV1 quoted[] = {FIELD("1234"), FIELD("Open, then \"Save\""),
                                             FIELD("line 1\r\nline 2"), FIELD("en")};
    LaiueTestRuntimeWrite(
        "scenario,order,capacity,rows,output_bytes,sink_calls,total_ns,checksum\n");
    RUN("single", single, "x\r\n");
    char emptyRow[COUNT(empty) + 1u];
    memset(emptyRow, ',', COUNT(empty) - 1u);
    EndRow(emptyRow + COUNT(empty) - 1u);
    Measure("empty", empty, COUNT(empty), emptyRow, sizeof(emptyRow), NULL);
    RUN("short", small, "1,2,,3\r\n");
    RUN("plain", plain, "1234,steel,125.70,inventory-2026\r\n");
    static const char row[] = "1234,\"Open, then \"\"Save\"\"\",\"line 1\r\nline 2\",en\r\n";
    RUN("quoted", quoted, row);
    MeasureWide();
    MeasureLarge();

    char option[2] = {0};
    if (PlatformGetEnvironmentUtf8("LAIUE_CSV_WRITE_MEMORY_ONLY", option, sizeof(option)) == 1u &&
        option[0] == '1')
        LAIUE_TEST_SUCCESS();

    char path[] = "csv-0000000000000000.tmp";
    uint8_t salt[16];
    if (!PlatformRandomBytes(salt, sizeof(salt)))
        LaiueTestRuntimeExit(7);
    for (size_t i = 0u; i < sizeof(salt); ++i)
        path[i + 4u] = (char)('a' + salt[i] % 26u);
    Measure("file", quoted, COUNT(quoted), row, sizeof(row) - 1u, path);
    LAIUE_TEST_SUCCESS();
}
