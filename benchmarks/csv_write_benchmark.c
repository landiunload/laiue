/* Compare memory and regular file sinks. Include the final buffer drain
 * but exclude open/close, durability and byte-for-byte verification. */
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
            if (memcmp(output + offset, encoded, length))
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

#define FIELD(s) {s, sizeof(s) - 1u}
#define RUN(name, fields, row)                                                                     \
    Measure(name, fields, sizeof(fields) / sizeof(fields[0]), row, sizeof(row) - 1u, NULL)

LAIUE_TEST_ENTRY(CsvWriteBenchmarkEntryPoint)
{
    static const LaiueCsvFieldV1 small[] = {FIELD("1"), FIELD("2"), FIELD(""), FIELD("3")};
    static const LaiueCsvFieldV1 plain[] = {FIELD("1234"), FIELD("steel"), FIELD("125.70"),
                                            FIELD("inventory-2026")};
    static const LaiueCsvFieldV1 quoted[] = {FIELD("1234"), FIELD("Open, then \"Save\""),
                                             FIELD("line 1\r\nline 2"), FIELD("en")};
    static char large[8192u + 2u];
    static const LaiueCsvFieldV1 bulk[] = {{large, sizeof(large) - 2u}};
    memset(large, 'x', sizeof(large) - 2u);
    memcpy(large + sizeof(large) - 2u, "\r\n", 2u);
    LaiueTestRuntimeWrite(
        "scenario,order,capacity,rows,output_bytes,sink_calls,total_ns,checksum\n");
    RUN("short", small, "1,2,,3\r\n");
    RUN("plain", plain, "1234,steel,125.70,inventory-2026\r\n");
    static const char row[] = "1234,\"Open, then \"\"Save\"\"\",\"line 1\r\nline 2\",en\r\n";
    RUN("quoted", quoted, row);
    Measure("bulk", bulk, 1u, large, sizeof(large), NULL);
    static char escaped[2u * 8192u + 4u];
    memset(large, '"', 8192u);
    memset(escaped, '"', sizeof(escaped) - 2u);
    memcpy(escaped + sizeof(escaped) - 2u, "\r\n", 2u);
    Measure("quotes", bulk, 1u, escaped, sizeof(escaped), NULL);
    char path[] = "csv-0000000000000000.tmp";
    uint8_t salt[16];
    if (!PlatformRandomBytes(salt, sizeof(salt)))
        LaiueTestRuntimeExit(7);
    for (size_t i = 0u; i < sizeof(salt); ++i)
        path[i + 4u] = (char)('a' + salt[i] % 26u);
    Measure("file", quoted, 4u, row, sizeof(row) - 1u, path);
    LAIUE_TEST_SUCCESS();
}
