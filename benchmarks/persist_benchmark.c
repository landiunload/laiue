// Ручной benchmark сохранений: в ALL не входит, в CTest не регистрируется.
//
// «Город» на 256 МиБ: 1024 региона по 256 КиБ, половина данных хорошо
// сжимается (как сетки зданий и дорог), половина — шум. Меряется то, что
// важно для кадра: сколько главный поток тратит на сбор документа (здесь
// borrowed-секции, то есть почти ноль), и отдельно — сколько длится фоновая
// запись и чтение. Запись включает fsync, поэтому зависит от диска.

#include "benchmark_csv.h"
#include "persist/persist.h"
#include "platform/system.h"
#include "task/task_pool.h"

#include <stddef.h>
#include <string.h>

#define REGIONS 1024u
#define REGION_BYTES (256u * 1024u)

static void WriteUnsigned(uint64_t value)
{
    char digits[21];
    uint32_t length = 0u;
    do
    {
        digits[length++] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value != 0u);
    char text[22];
    for (uint32_t index = 0u; index < length; ++index)
        text[index] = digits[length - 1u - index];
    text[length] = '\0';
    LaiueTestRuntimeWrite(text);
}

static void Report(const char *label, double seconds, uint64_t bytes)
{
    LaiueTestRuntimeWrite(label);
    LaiueTestRuntimeWrite(": ");
    WriteUnsigned((uint64_t)(seconds * 1000.0));
    LaiueTestRuntimeWrite(" ms");
    if (bytes != 0u && seconds > 0.0)
    {
        LaiueTestRuntimeWrite(", ");
        WriteUnsigned((uint64_t)((double)bytes / seconds / (1024.0 * 1024.0)));
        LaiueTestRuntimeWrite(" MiB/s");
    }
    LaiueTestRuntimeWrite("\n");
}

static const char *ioPath;
static const char *ioSource;

static bool DeleteIoFiles(void)
{
    const bool target = !ioPath || PlatformFileDeleteUtf8(ioPath);
    const bool source = !ioSource || PlatformFileDeleteUtf8(ioSource);
    return target && source;
}

static void Fail(const char *message, LaiuePersistStatus status)
{
    (void)DeleteIoFiles();
    LaiueTestRuntimeWrite(message);
    LaiueTestRuntimeWrite(": ");
    LaiueTestRuntimeWrite(LaiuePersistStatusName(status));
    LaiueTestRuntimeWrite("\n");
    LaiueTestRuntimeExit(1);
}

static void RegionName(uint32_t index, char name[32])
{
    static const char prefix[] = "region/";
    memcpy(name, prefix, sizeof(prefix) - 1u);
    uint32_t length = sizeof(prefix) - 1u;
    char digits[10];
    uint32_t count = 0u;
    do
    {
        digits[count++] = (char)('0' + index % 10u);
        index /= 10u;
    } while (index != 0u);
    while (count != 0u)
        name[length++] = digits[--count];
    name[length] = '\0';
}

static LaiueTaskExecutor poolExecutor;
static uint32_t dispatches;
static uint32_t dispatchedBlocks;

static void CountDispatch(void *context, uint32_t count, uint32_t grain,
                          LaiueTaskRangeFunction function, void *job)
{
    ++dispatches;
    dispatchedBlocks += count;
    poolExecutor.run(context, count, grain, function, job);
}

static uint32_t loaded;

static bool CheckRegion(void *context, const LaiuePersistSectionInfo *info, const uint8_t *bytes,
                        uint64_t size)
{
    const uint8_t *data = context;
    ++loaded;
    return info->tag < REGIONS && size == REGION_BYTES &&
           memcmp(bytes, data + info->tag * REGION_BYTES, REGION_BYTES) == 0;
}

static uint32_t SectionBytes(uint32_t width, uint32_t index)
{
    static const uint32_t mixed[] = {0u, 1u, 63u, 1023u, 1024u, 1025u, 4095u, 4096u, 4097u, 16384u};
    return width ? width : mixed[index % (sizeof(mixed) / sizeof(*mixed))];
}

static LaiuePersistDocument *BuildDocument(const uint8_t *data, uint32_t count, uint32_t width)
{
    const LaiuePersistDocumentDesc desc = {sizeof(desc), 1u, 1u};
    LaiuePersistDocument *document = NULL;
    LaiuePersistStatus status = LaiuePersistDocumentCreate(&desc, &document);
    size_t offset = 0u;
    for (uint32_t i = 0u; i < count && status == LAIUE_PERSIST_OK; ++i)
    {
        char name[32];
        RegionName(i, name);
        const LaiuePersistSectionDesc section = {sizeof(section), name, 1u, 0u, i};
        const uint32_t size = SectionBytes(width, i);
        status = LaiuePersistDocumentAddBorrowed(document, &section, data + offset, size);
        offset += size;
    }
    if (status != LAIUE_PERSIST_OK)
        Fail("document", status);
    return document;
}

static uint64_t VerifyIo(LaiuePersistReader *reader, LaiuePersistReader *source,
                         const uint8_t *data, uint8_t *buffer, uint32_t count, uint32_t width)
{
    uint64_t checksum = 0u;
    for (uint32_t i = 0u; i < count; ++i)
    {
        char name[32];
        RegionName(i, name);
        uint32_t index = 0u;
        const uint32_t size = SectionBytes(width, i);
        LaiuePersistSectionInfo section = {.structSize = sizeof(section)};
        if (LaiuePersistReaderFind(reader, name, &index) != LAIUE_PERSIST_OK ||
            !LaiuePersistReaderGetSection(reader, index, &section) || section.tag != i ||
            section.rawSize != size ||
            LaiuePersistReaderRead(reader, index, buffer, size) != LAIUE_PERSIST_OK ||
            memcmp(buffer, data, size) != 0)
            Fail("verify section", LAIUE_PERSIST_CORRUPT);
        if (source)
        {
            LaiuePersistSectionInfo original = {.structSize = sizeof(original)};
            if (!LaiuePersistReaderGetSection(source, index, &original) ||
                original.tag != section.tag || original.codec != section.codec ||
                original.storedSize != section.storedSize)
                Fail("verify copy", LAIUE_PERSIST_CORRUPT);
        }
        checksum = checksum * 31u + size + (size ? buffer[size - 1u] : 0u);
        data += size;
    }
    return checksum;
}

/* LAIUE_PERSIST_IO=1 measures borrowed data, 2 copies stored sections.
 * The file cache is warm. Source creation, assembly and checks are untimed. */
static void MeasureIo(const char *scenario, uint32_t count, uint32_t width)
{
    size_t total = 0u;
    uint32_t largest = 0u;
    for (uint32_t i = 0u; i < count; ++i)
    {
        const uint32_t size = SectionBytes(width, i);
        total += size;
        if (size > largest)
            largest = size;
    }
    uint8_t *data = PlatformAllocate(total + largest, false);
    if (!data)
        Fail("allocation", LAIUE_PERSIST_OUT_OF_MEMORY);
    for (size_t i = 0u; i < total; ++i)
        data[i] = (uint8_t)(i * 37u + (i >> 7u) + (i >> 16u));
    LaiuePersistDocument *document = BuildDocument(data, count, width);

    for (uint32_t codec = LAIUE_PERSIST_CODEC_NONE; codec <= LAIUE_PERSIST_CODEC_LZ; ++codec)
    {
        LaiuePersistSaveDesc save = {.structSize = sizeof(save), .path = ioPath, .codec = codec};
        LaiuePersistDocument *measured = document;
        LaiuePersistReader *source = NULL;
        if (ioSource)
        {
            const LaiuePersistSaveDesc seed = {
                .structSize = sizeof(seed), .path = ioSource, .codec = codec};
            const LaiuePersistOpenDesc open = {.structSize = sizeof(open), .path = ioSource};
            LaiuePersistStatus status = LaiuePersistSave(document, &seed);
            if (status == LAIUE_PERSIST_OK)
                status = LaiuePersistOpen(&open, &source, NULL);
            if (status != LAIUE_PERSIST_OK)
                Fail("copy source", status);
            measured = BuildDocument(data, 0u, width);
            status = LaiuePersistDocumentCopyRemaining(measured, source);
            if (status != LAIUE_PERSIST_OK)
                Fail("copy sections", status);
            /* The source codec must survive a different destination preference. */
            save.codec = codec == LAIUE_PERSIST_CODEC_NONE ? LAIUE_PERSIST_CODEC_LZ
                                                           : LAIUE_PERSIST_CODEC_NONE;
        }
        LaiuePersistStatus status = LaiuePersistSave(measured, &save);
        if (status != LAIUE_PERSIST_OK)
            Fail("warm save", status);
        for (uint32_t sample = 0u; sample < 6u; ++sample)
        {
            const uint64_t start = PlatformMonotonicNanoseconds();
            status = LaiuePersistSave(measured, &save);
            const uint64_t saved = PlatformMonotonicNanoseconds() - start;
            if (status != LAIUE_PERSIST_OK)
                Fail("save", status);
            uint64_t elapsed[2] = {0};
            LaiuePersistReader *reader = NULL;
            for (uint32_t pass = 0u; pass < 2u; ++pass)
            {
                const uint32_t mode = (sample + pass) % 2u;
                const LaiuePersistOpenDesc open = {
                    .structSize = sizeof(open), .path = ioPath, .verify = mode};
                const uint64_t begin = PlatformMonotonicNanoseconds();
                status = LaiuePersistOpen(&open, &reader, NULL);
                elapsed[mode] = PlatformMonotonicNanoseconds() - begin;
                if (status != LAIUE_PERSIST_OK)
                    Fail("open", status);
                if (pass == 0u)
                    LaiuePersistClose(reader);
            }
            LaiuePersistFileInfo file = {.structSize = sizeof(file)};
            if (!LaiuePersistReaderGetInfo(reader, &file) || file.sectionCount != count)
                Fail("section count", LAIUE_PERSIST_CORRUPT);
            const uint64_t checksum = VerifyIo(reader, source, data, data + total, count, width);
            LaiuePersistClose(reader);
            if (source)
                LaiueTestRuntimeWrite("copy_");
            LaiueTestRuntimeWrite(scenario);
            BenchmarkColumn(codec);
            BenchmarkColumn(sample);
            BenchmarkColumn(count);
            BenchmarkColumn(total);
            BenchmarkColumn(file.fileSize);
            BenchmarkColumn(saved);
            BenchmarkColumn(elapsed[LAIUE_PERSIST_VERIFY_STRUCTURE]);
            BenchmarkColumn(elapsed[LAIUE_PERSIST_VERIFY_FULL]);
            BenchmarkColumn(checksum);
            LaiueTestRuntimeWrite("\n");
        }
        if (source)
        {
            LaiuePersistDocumentDestroy(measured);
            LaiuePersistClose(source);
        }
    }
    LaiuePersistDocumentDestroy(document);
    PlatformFree(data);
}

LAIUE_TEST_ENTRY(PersistBenchmarkEntryPoint)
{
    static char path[1000];
    wchar_t executable[512];
    if (!PlatformExecutableDirectory(executable, 512u) ||
        !PlatformWideToUtf8(executable, path, 900u, NULL))
        Fail("executable directory", 0u);
    size_t length = 0u;
    while (path[length] != '\0')
        ++length;
    char option[2] = {0};
    if (PlatformGetEnvironmentUtf8("LAIUE_PERSIST_IO", option, sizeof(option)) == 1u &&
        (option[0] == '1' || option[0] == '2'))
    {
        uint8_t salt[16];
        if (!PlatformRandomBytes(salt, sizeof(salt)))
            Fail("temporary name", LAIUE_PERSIST_IO_ERROR);
        memcpy(path + length, "/persist-io-", sizeof("/persist-io-") - 1u);
        length += sizeof("/persist-io-") - 1u;
        for (uint32_t i = 0u; i < sizeof(salt); ++i)
            path[length++] = "0123456789abcdef"[salt[i] & 15u];
        memcpy(path + length, ".sav", sizeof(".sav"));
        ioPath = path;
        if (option[0] == '2')
        {
            static char source[sizeof(path)];
            memcpy(source, path, length);
            memcpy(source + length, ".src", sizeof(".src"));
            ioSource = source;
        }
        LaiueTestRuntimeWrite("scenario,codec,sample,sections,raw_bytes,file_bytes,save_ns,"
                              "structure_ns,full_ns,checksum\n");
        MeasureIo("small", REGIONS, 64u);
        MeasureIo("mixed", 256u, 0u);
        MeasureIo("large", 1u, 1024u * 1024u + 1u);
        if (!DeleteIoFiles())
            Fail("delete", LAIUE_PERSIST_IO_ERROR);
        LAIUE_TEST_SUCCESS();
    }
    memcpy(path + length, "/persist_benchmark.sav", sizeof("/persist_benchmark.sav"));

    uint8_t *data = PlatformAllocate((size_t)REGIONS * REGION_BYTES, false);
    if (data == NULL)
        Fail("allocation", LAIUE_PERSIST_OUT_OF_MEMORY);
    uint32_t state = 1u;
    for (uint64_t index = 0u; index < (uint64_t)REGIONS * REGION_BYTES; ++index)
    {
        if ((index / REGION_BYTES) % 2u == 0u)
            data[index] = (uint8_t)((index / 13u) % 17u);
        else
        {
            state = state * 1664525u + 1013904223u;
            data[index] = (uint8_t)(state >> 24u);
        }
    }
    const uint64_t total = (uint64_t)REGIONS * REGION_BYTES;

    const uint32_t threads =
        LaiueTaskLogicalProcessorCount() > 64u ? 64u : LaiueTaskLogicalProcessorCount();
    LaiueTaskPool *pool = LaiueTaskPoolCreate(threads);
    poolExecutor.structSize = sizeof(poolExecutor);
    if (pool == NULL || !LaiueTaskPoolGetExecutor(pool, &poolExecutor))
        Fail("pool", 0u);
    const LaiueTaskExecutor executor = {sizeof(executor), poolExecutor.context, CountDispatch};

    static const LaiuePersistCodec codecs[] = {LAIUE_PERSIST_CODEC_NONE, LAIUE_PERSIST_CODEC_LZ,
                                               LAIUE_PERSIST_CODEC_LZ};
    static const char *const names[] = {"save raw", "save LZ serial", "save LZ pool"};
    for (uint32_t variant = 0u; variant < 3u; ++variant)
    {
        double begin = PlatformMonotonicSeconds();
        LaiuePersistDocument *document = BuildDocument(data, REGIONS, REGION_BYTES);
        Report("  main thread: build document", PlatformMonotonicSeconds() - begin, 0u);
        LaiuePersistSaveDesc save;
        memset(&save, 0, sizeof(save));
        save.structSize = sizeof(save);
        save.path = path;
        save.codec = codecs[variant];
        save.executor = variant == 2u ? &executor : NULL;
        LaiuePersistJob *job = NULL;
        begin = PlatformMonotonicSeconds();
        LaiuePersistStatus status = LaiuePersistSaveStart(document, &save, &job);
        const double startCost = PlatformMonotonicSeconds() - begin;
        if (status != LAIUE_PERSIST_OK)
            Fail("save start", status);
        status = LaiuePersistJobWait(job);
        const double elapsed = PlatformMonotonicSeconds() - begin;
        LaiuePersistJobDestroy(job);
        if (status != LAIUE_PERSIST_OK)
            Fail("save", status);
        Report("  main thread: start job", startCost, 0u);
        Report(names[variant], elapsed, total);
        if (save.executor != NULL)
        {
            LaiueTestRuntimeWrite("  dispatches ");
            WriteUnsigned(dispatches);
            LaiueTestRuntimeWrite(", blocks ");
            WriteUnsigned(dispatchedBlocks);
            LaiueTestRuntimeWrite("\n");
        }

        LaiuePersistOpenDesc open;
        memset(&open, 0, sizeof(open));
        open.structSize = sizeof(open);
        open.path = path;
        LaiuePersistReader *reader = NULL;
        begin = PlatformMonotonicSeconds();
        status = LaiuePersistOpen(&open, &reader, NULL);
        if (status != LAIUE_PERSIST_OK)
            Fail("open", status);
        LaiuePersistFileInfo info;
        memset(&info, 0, sizeof(info));
        info.structSize = sizeof(info);
        if (!LaiuePersistReaderGetInfo(reader, &info) || info.sectionCount != REGIONS)
            Fail("section count", LAIUE_PERSIST_CORRUPT);
        uint8_t *buffer = PlatformAllocate(REGION_BYTES, false);
        uint64_t checksum = 0u;
        for (uint32_t region = 0u; region < info.sectionCount; ++region)
        {
            status = LaiuePersistReaderRead(reader, region, buffer, REGION_BYTES);
            if (status != LAIUE_PERSIST_OK)
                Fail("read", status);
            checksum += buffer[region % REGION_BYTES];
        }
        const double readTime = PlatformMonotonicSeconds() - begin;
        LaiuePersistClose(reader);
        PlatformFree(buffer);
        Report("  load", readTime, total);
        LaiueTestRuntimeWrite("  file size ");
        WriteUnsigned(info.fileSize / (1024u * 1024u));
        LaiueTestRuntimeWrite(" MiB, checksum ");
        WriteUnsigned(checksum);
        LaiueTestRuntimeWrite("\n");
        if (save.executor != NULL)
        {
            LaiuePersistLoadDesc load = {0};
            load.structSize = sizeof(load);
            load.open = open;
            load.consumer = CheckRegion;
            load.context = data;
            begin = PlatformMonotonicSeconds();
            status = LaiuePersistLoadStart(&load, &job);
            if (status != LAIUE_PERSIST_OK)
                Fail("load start", status);
            status = LaiuePersistJobWait(job);
            LaiuePersistJobDestroy(job);
            if (status != LAIUE_PERSIST_OK || loaded != REGIONS)
                Fail("region verification", status);
            Report("  async load and compare", PlatformMonotonicSeconds() - begin, total);
        }
    }
    (void)PlatformFileDeleteUtf8(path);
    LaiueTaskPoolDestroy(pool);
    PlatformFree(data);
    LAIUE_TEST_SUCCESS();
}
