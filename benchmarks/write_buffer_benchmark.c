/* Compare the same file sink directly and through two buffer sizes.
 * The timer includes the final buffer drain but excludes open, close and
 * byte-for-byte verification. Neither path requests durable storage. */
#include "benchmark_csv.h"
#include "platform/system.h"
#include "write_buffer/write_buffer.h"

static uint8_t input[4u * 1024u * 1024u];
static uint8_t storage[16384];
static uint8_t readback[65536];
static char path[] = "laiue-write-00000000000000000000000000000000.tmp";

typedef struct FileSink
{
    PlatformWriteFile file;
    uint32_t calls;
} FileSink;

static bool Store(void *context, const void *bytes, size_t size)
{
    FileSink *sink = context;
    ++sink->calls;
    return size <= UINT32_MAX && PlatformFileWrite(&sink->file, bytes, (uint32_t)size);
}

static bool Verify(uint32_t total, uint64_t *checksum)
{
    PlatformReadFile file = {0};
    uint64_t size = 0u;
    if (!PlatformFileOpenRead(path, &file, &size))
        return false;
    bool ok = size == total;
    uint64_t sum = 0u;
    for (uint32_t offset = 0u; ok && offset < total;)
    {
        const uint32_t left = total - offset;
        const uint32_t count = left < sizeof(readback) ? left : (uint32_t)sizeof(readback);
        uint32_t read = 0u;
        ok = PlatformFileReadAt(&file, offset, readback, count, &read) && read == count &&
             !memcmp(input + offset, readback, count);
        if (ok)
            sum = sum * 31u + readback[0] + readback[count - 1u];
        offset += count;
    }
    PlatformFileClose(&file);
    *checksum = sum;
    return ok;
}

static void Measure(const char *scenario, uint32_t total, uint32_t width, bool drainEach)
{
    static const uint32_t capacities[] = {0u, 4096u, sizeof(storage)};
    static const uint32_t mixed[] = {1u, 17u, 4095u, 3u, 8192u, 32u, 16384u, 65536u};
    for (uint32_t pass = 0u; pass < 6u; ++pass)
    {
        const uint32_t capacity = capacities[pass < 3u ? pass : 5u - pass];
        FileSink sink = {0};
        LaiueWriteBuffer buffer = {0};
        LaiueWriteSinkFn write = capacity ? LaiueWriteBufferWrite : Store;
        void *context = capacity ? (void *)&buffer : (void *)&sink;
        PlatformPathInformation info;
        if (!LaiueWriteBufferInit(&buffer, storage, capacity, Store, &sink) ||
            !PlatformGetPathInformationUtf8(path, &info) || info.exists ||
            !PlatformFileCreateWrite(path, &sink.file))
            LaiueTestRuntimeExit(2);
        uint32_t requests = 0u;
        bool ok = true;
        const uint64_t start = PlatformMonotonicNanoseconds();
        for (uint32_t offset = 0u; ok && offset < total;)
        {
            uint32_t count = width ? width : mixed[requests % (sizeof(mixed) / sizeof(*mixed))];
            if (count > total - offset)
                count = total - offset;
            ok = write(context, input + offset, count) &&
                 (!drainEach || !capacity || LaiueWriteBufferFlush(&buffer));
            offset += count;
            ++requests;
        }
        ok = ok && (!capacity || LaiueWriteBufferFlush(&buffer));
        const uint64_t elapsed = PlatformMonotonicNanoseconds() - start;
        PlatformFileCloseWrite(&sink.file);
        uint64_t checksum = 0u;
        ok = ok && Verify(total, &checksum);
        if (!PlatformFileDeleteUtf8(path) || !ok)
            LaiueTestRuntimeExit(3);

        LaiueTestRuntimeWrite(scenario);
        BenchmarkColumn(pass / 3u);
        BenchmarkColumn(capacity);
        BenchmarkColumn(total);
        BenchmarkColumn(requests);
        BenchmarkColumn(sink.calls);
        BenchmarkColumn(elapsed);
        BenchmarkColumn(checksum);
        LaiueTestRuntimeWrite("\n");
    }
}

LAIUE_TEST_ENTRY(WriteBufferBenchmarkEntryPoint)
{
    static const char digits[] = "0123456789abcdef";
    uint8_t random[16];
    if (!PlatformRandomBytes(random, sizeof(random)))
        LaiueTestRuntimeExit(1);
    const size_t base = sizeof("laiue-write-") - 1u;
    for (size_t i = 0u; i < sizeof(random); ++i)
    {
        path[base + 2u * i] = digits[random[i] >> 4u];
        path[base + 2u * i + 1u] = digits[random[i] & 15u];
    }
    for (uint32_t i = 0u; i < sizeof(input); ++i)
        input[i] = (uint8_t)(i * 37u + (i >> 7u) + (i >> 16u));
    LaiueTestRuntimeWrite(
        "scenario,order,capacity,input_bytes,input_calls,sink_calls,total_ns,checksum\n");
    Measure("tokens", 131071u, 8u, false);
    Measure("rows", 524287u, 97u, false);
    Measure("mixed", 1048573u, 0u, false);
    Measure("flush_each", 131071u, 97u, true);
    Measure("bulk", sizeof(input), 65536u, false);
    LAIUE_TEST_SUCCESS();
}
