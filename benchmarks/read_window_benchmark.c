/* Same regular file, same requested bytes and result, different read-ahead sizes.
 * Times include file calls but exclude open, setup and fixture generation. */
#include "benchmark_csv.h"
#include "platform/system.h"
#include "read_window/read_window.h"

enum
{
    FILE_BYTES = 4 * 1024 * 1024
};
static uint8_t block[65536];
static uint8_t cache[16384];

typedef struct Source
{
    PlatformReadFile file;
    uint64_t calls, bytes;
} Source;

static uint32_t Read(void *context, uint64_t offset, void *bytes, uint32_t count)
{
    Source *source = context;
    ++source->calls;
    source->bytes += count;
    uint32_t read = 0u;
    return PlatformFileReadAt(&source->file, offset, bytes, count, &read) && read == count;
}

static uint8_t Value(uint32_t offset)
{
    return (uint8_t)(offset * 31u + (offset >> 8u) + (offset >> 16u));
}

static void Measure(Source *source, const char *name, uint32_t count, uint32_t stride,
                    uint32_t iterations, bool reverse, bool view)
{
    const uint32_t sizes[] = {0u, 4096u, 8192u, sizeof(cache)};
    for (uint32_t pass = 0u; pass < 8u; ++pass)
    {
        const uint32_t capacity = sizes[pass < 4u ? pass : 7u - pass];
        LaiueReadWindowV1 window;
        if (!LaiueReadWindowInit(&window, source, Read, FILE_BYTES, cache, capacity))
            LaiueTestRuntimeExit(1);
        source->calls = 0u;
        source->bytes = 0u;
        uint64_t sum = 0u;
        const uint64_t start = PlatformMonotonicNanoseconds();
        for (uint32_t i = 0u; i < iterations; ++i)
        {
            const uint32_t offset = ((reverse ? iterations - 1u - i : i) * stride) % FILE_BYTES;
            const uint8_t *input = block;
            if (view && capacity)
                input = LaiueReadWindowViewAt(&window, offset, count);
            else if (!(capacity ? LaiueReadWindowReadAtEx(&window, offset, block, count, true)
                                : Read(source, offset, block, count)))
                LaiueTestRuntimeExit(2);
            if (!input || input[0] != Value(offset) ||
                input[count - 1u] != Value(offset + count - 1u))
                LaiueTestRuntimeExit(2);
            sum += input[0] + (uint64_t)input[count - 1u] + i;
        }
        const uint64_t elapsed = PlatformMonotonicNanoseconds() - start;
        LaiueTestRuntimeWrite(name);
        BenchmarkColumn(pass / 4u);
        BenchmarkColumn(capacity);
        BenchmarkColumn(count);
        BenchmarkColumn(iterations);
        BenchmarkColumn(source->calls);
        BenchmarkColumn(source->bytes);
        BenchmarkColumn(elapsed);
        BenchmarkColumn(sum);
        LaiueTestRuntimeWrite("\n");
    }
}

LAIUE_TEST_ENTRY(ReadWindowBenchmarkEntryPoint)
{
    const char *path = "laiue-read-window-benchmark.tmp";
    PlatformPathInformation info;
    PlatformWriteFile writer = {0};
    if (!PlatformGetPathInformationUtf8(path, &info) || info.exists ||
        !PlatformFileCreateWrite(path, &writer))
        LaiueTestRuntimeExit(3);
    for (uint32_t i = 0u; i < FILE_BYTES / sizeof(block); ++i)
    {
        for (uint32_t j = 0u; j < sizeof(block); ++j)
            block[j] = Value(i * (uint32_t)sizeof(block) + j);
        if (!PlatformFileWrite(&writer, block, sizeof(block)))
            LaiueTestRuntimeExit(4);
    }
    PlatformFileCloseWrite(&writer);
    Source source = {0};
    uint64_t size = 0u;
    if (!PlatformFileOpenRead(path, &source.file, &size) || size != FILE_BYTES)
        LaiueTestRuntimeExit(5);
    LaiueTestRuntimeWrite(
        "scenario,order,cache,request,iterations,calls,bytes,total_ns,checksum\n");
    Measure(&source, "sequential", 64u, 64u, 16384u, false, false);
    Measure(&source, "straddle", 2049u, 2049u, 1024u, false, false);
    Measure(&source, "near_window", 4095u, 4095u, 1024u, false, false);
    Measure(&source, "odd_frame", 6144u, 6144u, 512u, false, false);
    Measure(&source, "reverse", 4u, 4u, 16384u, true, false);
    Measure(&source, "headers", 4u, 417u, 8192u, false, false);
    Measure(&source, "sparse", 4u, 65537u, 4096u, false, false);
    Measure(&source, "bulk", sizeof(block), sizeof(block), 256u, false, false);
    Measure(&source, "packet", 4096u, 4096u, 2048u, false, false);
    Measure(&source, "packet_view", 4096u, 4096u, 2048u, false, true);
    Measure(&source, "reverse_view", 4u, 4u, 16384u, true, true);
    PlatformFileClose(&source.file);
    if (!PlatformFileDeleteUtf8(path))
        LaiueTestRuntimeExit(6);
    LAIUE_TEST_SUCCESS();
}
