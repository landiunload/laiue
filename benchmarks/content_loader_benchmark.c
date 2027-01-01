/* Compare fetching each file synchronously with a burst of tickets.
 * Report submission time separately from the wall time to consume every
 * byte. The synchronous baseline knows each absolute or relative path up
 * front. Neither path retains data between bursts. */
#include "content/content_loader.h"
#include "platform/system.h"
#include "test_runtime.h"

#include <string.h>

#define BURST 8u
enum
{
    LARGE_BYTES = 256u * 1024u
};
#define ROOT L"content_loader_benchmark_data"
#define TEXTURES ROOT L"/textures"

static uint8_t expected[BURST][LARGE_BYTES];
static wchar_t names[BURST][8];
static wchar_t paths[BURST][128];

static void Require(bool ok, const char *reason)
{
    if (!ok)
    {
        LaiueTestRuntimeWrite(reason);
        LaiueTestRuntimeWrite("\n");
        LaiueTestRuntimeExit(1);
    }
}

static void Number(uint64_t value)
{
    char text[22];
    uint32_t i = sizeof(text) - 1u;
    text[i] = '\0';
    do
    {
        text[--i] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value);
    text[--i] = ',';
    LaiueTestRuntimeWrite(text + i);
}

static uint64_t Verify(const uint8_t *bytes, uint64_t size, uint32_t length, uint32_t index)
{
    Require(bytes && size == length && memcmp(bytes, expected[index], length) == 0,
            "wrong asset bytes");
    return size + bytes[0] + bytes[length - 1u];
}

static void Measure(LaiueContentLoader *loader, const char *label, uint32_t burst, uint32_t length,
                    uint32_t distinct, uint32_t rounds)
{
    uint64_t checksum = 0u;
    uint64_t submitted = 0u;
    uint64_t start = 0u;
    /* Round zero warms the file cache and reader before timing. */
    for (uint32_t r = 0u; r <= rounds; ++r)
    {
        static uint64_t tickets[LAIUE_CONTENT_LOADER_MAX_CAPACITY];
        if (r == 1u)
        {
            checksum = submitted = 0u;
            start = PlatformMonotonicNanoseconds();
        }
        if (loader)
        {
            const uint64_t begin = PlatformMonotonicNanoseconds();
            for (uint32_t i = 0u; i < burst; ++i)
                Require(LaiueContentLoaderRequest(loader, LAIUE_CONTENT_TEXTURE,
                                                  names[i % distinct], NULL, 0u,
                                                  &tickets[i]) == LAIUE_CONTENT_LOAD_OK,
                        "submit failed");
            submitted += PlatformMonotonicNanoseconds() - begin;
        }
        for (uint32_t i = 0u; i < burst; ++i)
        {
            const uint32_t index = i % distinct;
            uint64_t size = 0u;
            if (loader)
            {
                const uint8_t *bytes = NULL;
                uint32_t status;
                do
                {
                    status = LaiueContentLoaderPoll(loader, tickets[i], &bytes, &size);
                    if (status == LAIUE_CONTENT_LOAD_PENDING)
                        PlatformCpuRelax();
                } while (status == LAIUE_CONTENT_LOAD_PENDING);
                Require(status == LAIUE_CONTENT_LOAD_OK, "asynchronous read failed");
                checksum += Verify(bytes, size, length, index);
                Require(LaiueContentLoaderRelease(loader, tickets[i]) == LAIUE_CONTENT_LOAD_OK,
                        "release failed");
            }
            else
            {
                uint8_t *bytes = NULL;
                Require(PlatformReadEntireFile(paths[index], length, &bytes, &size),
                        "synchronous read failed");
                checksum += Verify(bytes, size, length, index);
                PlatformFree(bytes);
            }
        }
    }
    const uint64_t elapsed = PlatformMonotonicNanoseconds() - start;
    LaiueTestRuntimeWrite("content_loader,");
    LaiueTestRuntimeWrite(label);
    Number(length);
    Number(distinct);
    Number((uint64_t)rounds * burst);
    Number(elapsed);
    Number(submitted);
    Number(checksum);
    LaiueTestRuntimeWrite("\n");
}

LAIUE_TEST_ENTRY(ContentLoaderBenchmarkEntryPoint)
{
    Require(!PlatformPathExists(ROOT) && PlatformCreateDirectory(ROOT) &&
                PlatformCreateDirectory(TEXTURES),
            "need a fresh writable fixture directory");
    LaiueContentCatalog *catalog = LaiueContentCatalogCreate(ROOT);
    Require(catalog != NULL, "create catalog");
    const uint64_t budget = (uint64_t)BURST * LARGE_BYTES;
    LaiueContentLoader *loader = LaiueContentLoaderCreate(catalog, BURST, budget);
    LaiueContentLoader *wide =
        LaiueContentLoaderCreate(catalog, LAIUE_CONTENT_LOADER_MAX_CAPACITY, budget);
    Require(loader != NULL && wide != NULL, "create loaders");
    for (uint32_t i = 0u; i < BURST; ++i)
    {
        memcpy(names[i], L"a.lt", sizeof(L"a.lt"));
        names[i][0] = (wchar_t)(L'a' + i);
        Require(LaiueContentCatalogBuildPath(catalog, LAIUE_CONTENT_TEXTURE, names[i], NULL,
                                             paths[i], 128u),
                "build path");
        for (uint32_t j = 0u; j < LARGE_BYTES; ++j)
            expected[i][j] = (uint8_t)(i * 13u + j * 7u);
    }
    LaiueTestRuntimeWrite("benchmark,mode,bytes,distinct,requests,total_ns,submit_ns,checksum\n");
    for (uint32_t n = 0u; n < 2u; ++n)
    {
        const uint32_t length = n == 0u ? 256u : LARGE_BYTES;
        for (uint32_t i = 0u; i < BURST; ++i)
            Require(PlatformWriteEntireFile(paths[i], expected[i], length), "write asset");
        for (uint32_t distinct = 1u; distinct <= BURST; distinct *= BURST)
        {
            const uint32_t rounds = length == LARGE_BYTES ? 32u : 128u;
            Measure(NULL, "sync", BURST, length, distinct, rounds);
            Measure(loader, "async", BURST, length, distinct, rounds);
            Measure(wide, "async_spare", BURST, length, distinct, rounds);
            if (length != LARGE_BYTES)
                Measure(wide, "async_full", LAIUE_CONTENT_LOADER_MAX_CAPACITY, length, distinct,
                        32u);
        }
    }
    LaiueContentLoaderDestroy(wide);
    LaiueContentLoaderDestroy(loader);
    LaiueContentCatalogDestroy(catalog);
    for (uint32_t i = 0u; i < BURST; ++i)
        Require(PlatformDeleteFile(paths[i]), "remove asset");
    Require(PlatformRemoveDirectory(TEXTURES) && PlatformRemoveDirectory(ROOT),
            "remove fixture directory");
    LAIUE_TEST_SUCCESS();
}
