#include "read_window/read_window.h"
#include "test_runtime.h"

static void Check(bool condition, const char *message)
{
    if (!condition)
    {
        LaiueTestRuntimeWrite(message);
        LaiueTestRuntimeExit(1);
    }
}

#define CHECK(expr) Check((expr), "Window line " LAIUE_TEST_STRINGIFY(__LINE__) ": " #expr "\n")

typedef struct Source
{
    uint64_t size;
    uint32_t calls, bytes, failures;
} Source;

static uint8_t Value(uint64_t offset)
{
    return (uint8_t)(offset ^ (offset >> 56u));
}

static uint32_t ReadAt(void *context, uint64_t offset, void *bytes, uint32_t count)
{
    Source *source = context;
    CHECK(count && offset < source->size && count <= source->size - offset);
    ++source->calls;
    source->bytes += count;
    if (source->failures)
    {
        --source->failures;
        memset(bytes, 0xA5, count);
        return 0u;
    }
    for (uint32_t i = 0u; i < count; ++i)
        ((uint8_t *)bytes)[i] = Value(offset + i);
    return 1u;
}

/* Expected cumulative physical calls and bytes include failed attempts. */
static void Read(LaiueReadWindowV1 *window, uint64_t offset, uint32_t count, uint32_t calls,
                 uint32_t bytes)
{
    const Source *source = window->context;
    uint8_t output[18];
    memset(output, 0xA5, sizeof(output));
    CHECK(count <= sizeof(output) - 2u);
    CHECK(LaiueReadWindowReadAt(window, offset, output + 1u, count));
    CHECK(output[0] == 0xA5 && output[count + 1u] == 0xA5);
    for (uint32_t i = 0u; i < count; ++i)
        CHECK(output[i + 1u] == Value(offset + i));
    CHECK(source->calls == calls && source->bytes == bytes);
}

static void AccessPatterns(void)
{
    Source source = {.size = 50u};
    LaiueReadWindowV1 window;
    uint8_t cache[8];
    CHECK(LaiueReadWindowInit(&window, &source, ReadAt, source.size, cache, sizeof(cache)));
    Read(&window, 0u, 2u, 1u, 8u);
    Read(&window, 2u, 6u, 1u, 8u);
    Read(&window, 7u, 3u, 2u, 16u);  /* Straddles the cached range. */
    Read(&window, 8u, 8u, 3u, 24u);  /* Exact capacity bypasses the cache. */
    Read(&window, 8u, 5u, 3u, 24u);  /* Previous range still cached. */
    Read(&window, 21u, 1u, 4u, 25u); /* Isolated seek. */
    Read(&window, 22u, 1u, 5u, 33u);
    Read(&window, 23u, 16u, 6u, 49u);
    Read(&window, 45u, 2u, 7u, 54u); /* Clamp to EOF. */
    Read(&window, 49u, 1u, 7u, 54u);
    CHECK(LaiueReadWindowInit(&window, &source, ReadAt, source.size, NULL, 0u));
    Read(&window, 49u, 1u, 8u, 55u);
    Read(&window, 49u, 1u, 9u, 56u);
}

static void Reverse(void)
{
    Source source = {.size = UINT64_MAX};
    LaiueReadWindowV1 window;
    uint8_t cache[8];
    CHECK(LaiueReadWindowInit(&window, &source, ReadAt, source.size, cache, sizeof(cache)));
    Read(&window, UINT64_MAX - 2u, 2u, 1u, 2u);
    Read(&window, UINT64_MAX - 4u, 2u, 2u, 10u);
    Read(&window, UINT64_MAX - 6u, 2u, 2u, 10u);
    Read(&window, UINT64_MAX - 8u, 2u, 2u, 10u);
    Read(&window, UINT64_MAX - 10u, 2u, 3u, 18u);
    Read(&window, 6u, 2u, 4u, 20u);
    Read(&window, 4u, 2u, 5u, 28u);
    Read(&window, 0u, 2u, 5u, 28u);
    Read(&window, 16u, 2u, 6u, 30u);
    source.failures = 1u;
    Read(&window, 13u, 2u, 8u, 40u);
    Read(&window, 11u, 2u, 9u, 48u);
    Read(&window, 1u, 2u, 10u, 50u);
    Read(&window, 0u, 1u, 11u, 53u);
}

static void MixedRanges(void)
{
    Source source = {.size = 37u};
    LaiueReadWindowV1 window;
    uint8_t cache[11], output[16];
    for (uint32_t capacity = 0u; capacity <= sizeof(cache); ++capacity)
    {
        CHECK(LaiueReadWindowInit(&window, &source, ReadAt, source.size, cache, capacity));
        for (uint32_t i = 0u; i < 2048u; ++i)
        {
            const uint32_t count = 1u + (i % 16u);
            const uint32_t offset = (i * 13u) % (38u - count);
            CHECK(LaiueReadWindowReadAt(&window, offset, output, count));
            for (uint32_t j = 0u; j < count; ++j)
                CHECK(output[j] == Value(offset + j));
        }
    }
}

static void Failures(void)
{
    Source source = {.size = 16u};
    LaiueReadWindowV1 window;
    uint8_t cache[8], output[8];
    CHECK(LaiueReadWindowInit(&window, &source, ReadAt, source.size, cache, sizeof(cache)));
    Read(&window, 0u, 4u, 1u, 8u);
    source.failures = 1u;
    Read(&window, 7u, 2u, 3u, 18u); /* Failed fill, successful exact retry. */
    Read(&window, 2u, 2u, 4u, 26u); /* The failed fill overwrote the old range. */
    source.failures = 2u;
    CHECK(!LaiueReadWindowReadAt(&window, 10u, output, 1u));
    CHECK(source.calls == 6u && source.bytes == 33u);
    source.failures = 1u;
    CHECK(!LaiueReadWindowReadAt(&window, 14u, output, 2u)); /* Exact fill at EOF. */
    CHECK(source.calls == 7u && source.bytes == 35u);
    source.failures = 1u;
    CHECK(!LaiueReadWindowReadAt(&window, 0u, output, sizeof(output)));
    Read(&window, 0u, 2u, 9u, 45u);
}

static void Boundaries(void)
{
    Source source = {.size = UINT64_MAX};
    LaiueReadWindowV1 window = {0};
    uint8_t cache[9], output[2] = {1u, 2u};
    void *overflow = (void *)(UINTPTR_MAX - 1u);
    CHECK(!LaiueReadWindowReadAt(&window, 0u, output, 1u));
    CHECK(!LaiueReadWindowInit(&window, &source, NULL, source.size, cache, 8u));
    CHECK(!LaiueReadWindowInit(&window, &source, ReadAt, source.size, NULL, 8u));
    CHECK(!LaiueReadWindowInit(&window, &source, ReadAt, source.size, &window, 1u));
    CHECK(!LaiueReadWindowInit(&window, &source, ReadAt, source.size, overflow, 8u));
    CHECK(LaiueReadWindowInit(&window, &source, ReadAt, source.size, cache, 8u));
    CHECK(!LaiueReadWindowReadAt(&window, 0u, NULL, 1u));
    CHECK(!LaiueReadWindowReadAt(&window, 0u, overflow, 2u));
    CHECK(!LaiueReadWindowReadAt(&window, 0u, &window.valid, 1u));
    CHECK(!LaiueReadWindowReadAt(&window, 0u, cache + 7u, 2u));
    CHECK(LaiueReadWindowReadAt(&window, UINT64_MAX, NULL, 0u));
    CHECK(!LaiueReadWindowReadAt(&window, UINT64_MAX - 1u, output, 2u));
    CHECK(output[0] == 1u && output[1] == 2u && !source.calls);
    Read(&window, UINT64_MAX - 5u, 1u, 1u, 1u);
    Read(&window, UINT64_MAX - 4u, 2u, 2u, 5u);
    Read(&window, UINT64_MAX - 1u, 1u, 2u, 5u);
    CHECK(LaiueReadWindowReadAt(&window, UINT64_MAX - 1u, cache + 8u, 1u));
    CHECK(cache[8] == Value(UINT64_MAX - 1u));
    Read(&window, 0u, 1u, 3u, 6u);
    CHECK(LaiueReadWindowInit(&window, &source, ReadAt, 0u, cache, 8u));
    CHECK(LaiueReadWindowReadAt(&window, 0u, NULL, 0u));
    CHECK(!LaiueReadWindowReadAt(&window, 1u, NULL, 0u));
    CHECK(!LaiueReadWindowReadAt(&window, 0u, output, 1u));
    CHECK(source.calls == 3u && output[0] == 1u);
}

static void Views(void)
{
    Source source = {.size = UINT64_MAX};
    LaiueReadWindowV1 window;
    uint8_t cache[8];
    CHECK(LaiueReadWindowInit(&window, &source, ReadAt, source.size, cache, sizeof(cache)));
    CHECK(!LaiueReadWindowViewAt(NULL, 0u, 1u));
    CHECK(!LaiueReadWindowViewAt(&window, 0u, 0u));
    CHECK(!LaiueReadWindowViewAt(&window, 0u, 9u));
    CHECK(!LaiueReadWindowViewAt(&window, UINT64_MAX - 1u, 2u));
    CHECK(!source.calls);
    CHECK(LaiueReadWindowViewAt(&window, 3u, 1u) == cache && cache[0] == Value(3u));
    CHECK(LaiueReadWindowViewAt(&window, 6u, 5u) == cache + 3u);
    Read(&window, 4u, 3u, 1u, 8u);
    source.failures = 1u;
    CHECK(!LaiueReadWindowViewAt(&window, 19u, 8u) && !window.valid);
    CHECK(LaiueReadWindowViewAt(&window, 3u, 3u) == cache && cache[0] == Value(3u));
    CHECK(source.calls == 3u);
    source.failures = 1u;
    CHECK(LaiueReadWindowViewAt(&window, 20u, 3u) == cache && window.valid == 3u);
    CHECK(source.calls == 5u && cache[2] == Value(22u));
    CHECK(LaiueReadWindowViewAt(&window, UINT64_MAX - 1u, 1u) == cache &&
          cache[0] == Value(UINT64_MAX - 1u));
    source = (Source){.size = 64u};
    CHECK(LaiueReadWindowInit(&window, &source, ReadAt, source.size, cache, sizeof(cache)));
    for (uint32_t i = 64u; i > 0u; --i)
    {
        const uint8_t *view = LaiueReadWindowViewAt(&window, i - 1u, 1u);
        CHECK(view && *view == Value(i - 1u));
    }
    CHECK(source.calls == 10u && source.bytes == 73u);
    CHECK(LaiueReadWindowInit(&window, &source, ReadAt, source.size, NULL, 0u));
    CHECK(!LaiueReadWindowViewAt(&window, 0u, 1u));
}

LAIUE_TEST_ENTRY(ReadWindowTestEntryPoint)
{
    AccessPatterns();
    Reverse();
    MixedRanges();
    Failures();
    Boundaries();
    Views();
    LAIUE_TEST_SUCCESS();
}
