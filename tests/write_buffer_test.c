#include "write_buffer/write_buffer.h"
#include "test_runtime.h"

static void Check(bool condition, const char *message)
{
    if (!condition)
    {
        LaiueTestRuntimeWrite(message);
        LaiueTestRuntimeExit(1);
    }
}

#define CHECK(expr) Check((expr), "Output line " LAIUE_TEST_STRINGIFY(__LINE__) ": " #expr "\n")

typedef struct Output
{
    uint8_t bytes[256];
    size_t written, calls, failAt;
    const void *last;
    LaiueWriteBuffer *reenter;
} Output;

static bool Capture(void *context, const void *bytes, size_t size)
{
    Output *out = context;
    CHECK(bytes && size && size <= sizeof(out->bytes) - out->written);
    if (out->reenter)
    {
        LaiueWriteBuffer *buffer = out->reenter;
        out->reenter = NULL;
        CHECK(!LaiueWriteBufferWrite(buffer, "x", 1u));
        CHECK(!LaiueWriteBufferFlush(buffer));
        CHECK(!LaiueWriteBufferInit(buffer, NULL, 0u, Capture, context));
    }
    out->last = bytes;
    if (++out->calls == out->failAt)
    {
        /* An error may arrive after an unknown prefix has reached the sink. */
        out->bytes[out->written++] = *(const uint8_t *)bytes;
        return false;
    }
    memcpy(out->bytes + out->written, bytes, size);
    out->written += size;
    return true;
}

static void Order(void)
{
    LaiueWriteBuffer buffer = {0};
    uint8_t storage[8];
    Output out = {.reenter = &buffer};
    static const char block[] = "ABCDEFGHI";
    LaiueWriteSinkFn write = LaiueWriteBufferWrite;
    CHECK(LaiueWriteBufferInit(&buffer, storage, sizeof(storage), Capture, &out));
    CHECK(write(&buffer, "123", 3u) && write(&buffer, NULL, 0u) && !out.calls);
    CHECK(write(&buffer, "456789", 6u));
    CHECK(out.calls == 1u && out.written == 8u && out.last == storage && !out.reenter);
    CHECK(write(&buffer, block, 9u));
    CHECK(out.calls == 3u && out.written == 18u && out.last == block);
    out.reenter = &buffer;
    CHECK(write(&buffer, block, sizeof(storage)));
    CHECK(out.calls == 4u && out.last == block && !out.reenter);
    CHECK(write(&buffer, "!", 1u) && out.calls == 4u);
    CHECK(LaiueWriteBufferFlush(&buffer) && LaiueWriteBufferFlush(&buffer));
    CHECK(out.calls == 5u && out.written == 27u);
    CHECK(!memcmp(out.bytes, "123456789ABCDEFGHIABCDEFGH!", out.written));
}

static void Boundaries(void)
{
    LaiueWriteBuffer buffer = {0};
    Output out = {0};
    uint8_t bytes[10] = {0};
    void *overflow = (void *)(UINTPTR_MAX - 1u);
    CHECK(!LaiueWriteBufferInit(NULL, NULL, 0u, Capture, &out));
    CHECK(!LaiueWriteBufferFlush(NULL) && !LaiueWriteBufferFlush(&buffer));
    CHECK(!LaiueWriteBufferWrite(NULL, NULL, 0u));
    CHECK(!LaiueWriteBufferWrite(&buffer, "x", 1u));
    CHECK(LaiueWriteBufferInit(&buffer, bytes + 1u, 8u, Capture, &out));
    CHECK(LaiueWriteBufferWrite(&buffer, "ok", 2u));
    CHECK(!LaiueWriteBufferInit(&buffer, bytes, 8u, NULL, &out));
    CHECK(!LaiueWriteBufferInit(&buffer, NULL, 8u, Capture, &out));
    CHECK(!LaiueWriteBufferInit(&buffer, &buffer.used, 1u, Capture, &out));
    CHECK(!LaiueWriteBufferInit(&buffer, overflow, 2u, Capture, &out));
    CHECK(!LaiueWriteBufferWrite(&buffer, NULL, 1u));
    CHECK(!LaiueWriteBufferWrite(&buffer, overflow, 2u));
    CHECK(!LaiueWriteBufferWrite(&buffer, &buffer, sizeof(buffer)));
    CHECK(!LaiueWriteBufferWrite(&buffer, bytes, 2u));
    CHECK(!LaiueWriteBufferWrite(&buffer, bytes + 8u, 2u));
    CHECK(!out.calls && LaiueWriteBufferWrite(&buffer, bytes + 9u, 1u));
    CHECK(LaiueWriteBufferFlush(&buffer));
    CHECK(out.calls == 1u && out.written == 3u && !memcmp(out.bytes, "ok\0", 3u));
}

static void Failures(void)
{
    LaiueWriteBuffer buffer = {0};
    Output out = {.failAt = 1u};
    uint8_t storage[4];
    CHECK(LaiueWriteBufferInit(&buffer, storage, sizeof(storage), Capture, &out));
    CHECK(LaiueWriteBufferWrite(&buffer, "ab", 2u));
    CHECK(!LaiueWriteBufferWrite(&buffer, "large", 5u)); /* pending flush failed */
    CHECK(!LaiueWriteBufferFlush(&buffer) && !LaiueWriteBufferWrite(&buffer, NULL, 0u));
    CHECK(!LaiueWriteBufferWrite(&buffer, "large", 5u) && out.calls == 1u);
    out.failAt = 2u;
    CHECK(LaiueWriteBufferInit(&buffer, storage, sizeof(storage), Capture, &out));
    CHECK(LaiueWriteBufferWrite(&buffer, "bc", 2u));
    CHECK(!LaiueWriteBufferWrite(&buffer, "def", 3u)); /* full buffer failed */
    CHECK(!LaiueWriteBufferFlush(&buffer) && out.calls == 2u);
    out.failAt = 3u;
    CHECK(LaiueWriteBufferInit(&buffer, NULL, 0u, Capture, &out));
    CHECK(!LaiueWriteBufferWrite(&buffer, "cd", 2u)); /* direct write failed */
    CHECK(!LaiueWriteBufferWrite(&buffer, "cd", 2u) && out.calls == 3u);
    CHECK(LaiueWriteBufferInit(&buffer, storage, sizeof(storage), Capture, &out));
    CHECK(LaiueWriteBufferWrite(&buffer, "xxx", 3u));
    CHECK(LaiueWriteBufferInit(&buffer, NULL, 0u, Capture, &out)); /* discard */
    CHECK(LaiueWriteBufferWrite(&buffer, "d", 1u) && out.calls == 4u);
    CHECK(out.written == 4u && !memcmp(out.bytes, "abcd", 4u));
    out.failAt = 5u;
    CHECK(LaiueWriteBufferInit(&buffer, storage, sizeof(storage), Capture, &out));
    CHECK(LaiueWriteBufferWrite(&buffer, "ef", 2u));
    CHECK(!LaiueWriteBufferFlush(&buffer) && !LaiueWriteBufferFlush(&buffer));
    CHECK(!LaiueWriteBufferWrite(&buffer, "g", 1u) && out.calls == 5u);
}

static void Fragments(void)
{
    uint8_t input[251], storage[19];
    for (size_t i = 0u; i < sizeof(input); ++i)
        input[i] = (uint8_t)(i * 43u);
    for (size_t capacity = 1u; capacity <= sizeof(storage) - 2u; ++capacity)
        for (size_t step = 1u; step <= 20u; ++step)
        {
            LaiueWriteBuffer buffer = {0};
            Output out = {0};
            memset(storage, 0xA5, sizeof(storage));
            CHECK(LaiueWriteBufferInit(&buffer, storage + 1u, capacity, Capture, &out));
            for (size_t i = 0u; i < sizeof(input); i += step)
            {
                const size_t left = sizeof(input) - i;
                CHECK(LaiueWriteBufferWrite(&buffer, input + i, step < left ? step : left));
            }
            CHECK(LaiueWriteBufferFlush(&buffer));
            CHECK(out.written == sizeof(input) && !memcmp(input, out.bytes, out.written));
            CHECK(storage[0] == 0xA5 && storage[capacity + 1u] == 0xA5);
        }
}

LAIUE_TEST_ENTRY(WriteBufferTestEntryPoint)
{
    Order();
    Boundaries();
    Failures();
    Fragments();
    LAIUE_TEST_SUCCESS();
}
