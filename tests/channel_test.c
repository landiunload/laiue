#include "channel/channel_service.h"
#include "platform/system.h"
#include "test_runtime.h"

#include <string.h>

#define CHECK(condition)                                                                           \
    do                                                                                             \
    {                                                                                              \
        if (!(condition))                                                                          \
        {                                                                                          \
            LaiueTestRuntimeWrite(                                                                 \
                "Channel check failed, line " LAIUE_TEST_STRINGIFY(__LINE__) " " #condition "\n"); \
            LaiueTestRuntimeExit(1);                                                               \
        }                                                                                          \
    } while (0)

static void Arguments(void)
{
    const LaiueChannelServiceV1 *api = LaiueChannelGetStaticServiceV1();
    CHECK(api && api->structSize >= sizeof(*api) && api->abiVersion == 1u);
    CHECK(api->create && api->destroy && api->write && api->read);
    CHECK(!api->create(0u, 1u));
    CHECK(!api->create(3u, 1u));
    CHECK(!api->create(1u, 0u));
    CHECK(!api->create(1u << 21, 1u));
    CHECK(!api->create(1u << 20, 257u));
    CHECK(!api->create(2u, UINT32_MAX));
    api->destroy(NULL);
    LaiueChannel *largest = api->create(1u << 20, 1u);
    CHECK(largest);
    api->destroy(largest);

    const uint32_t input[] = {17u, 24u};
    uint32_t output[] = {9u, 11u};
    LaiueChannel *channel = api->create(1u, sizeof(input[0]));
    CHECK(channel);
    CHECK(api->write(NULL, input, 1u) == 0u);
    CHECK(api->read(NULL, output, 1u) == 0u);
    CHECK(api->write(channel, NULL, 1u) == 0u);
    CHECK(api->write(channel, input, 0u) == 0u);
    CHECK(api->read(channel, output, 1u) == 0u && output[0] == 9u);
    CHECK(api->write(channel, input, 2u) == 1u);
    CHECK(api->write(channel, input + 1, 1u) == 0u);
    CHECK(api->read(channel, NULL, 1u) == 0u);
    CHECK(api->read(channel, output, 0u) == 0u && output[0] == 9u);
    CHECK(api->read(channel, output, 2u) == 1u && output[0] == 17u && output[1] == 11u);
    CHECK(api->write(channel, input + 1, 1u) == 1u);
    CHECK(api->read(channel, output, 1u) == 1u && output[0] == 24u);
    api->destroy(channel);
}

static void Wrap(void)
{
    const char input[] = "ABCDEFGHIJKLmnopqrstu";
    char output[] = "---------------";
    LaiueChannel *channel = LaiueChannelCreate(4u, 3u);
    CHECK(channel);
    CHECK(LaiueChannelWrite(channel, input, 3u) == 3u);
    CHECK(LaiueChannelRead(channel, output, 2u) == 2u);
    CHECK(memcmp(output, "ABCDEF---------", 15u) == 0);
    CHECK(LaiueChannelWrite(channel, input + 9, 4u) == 3u);
    CHECK(LaiueChannelWrite(channel, input, 1u) == 0u);
    CHECK(LaiueChannelRead(channel, output, 5u) == 4u);
    CHECK(memcmp(output, "GHIJKLmnopqr---", 15u) == 0);
    CHECK(LaiueChannelRead(channel, output, 5u) == 0u);
    CHECK(memcmp(output, "GHIJKLmnopqr---", 15u) == 0);
    LaiueChannelDestroy(channel);
}

enum
{
    MESSAGE_COUNT = 131071u
};

typedef struct Message
{
    uint32_t sequence;
    uint32_t inverse;
} Message;

static uint32_t Produce(void *context)
{
    const uint64_t deadline = PlatformMonotonicMilliseconds() + 10000u;
    uint32_t next = 0u;
    while (next < MESSAGE_COUNT)
    {
        Message batch[17];
        const uint32_t count = MESSAGE_COUNT - next < 17u ? MESSAGE_COUNT - next : 17u;
        for (uint32_t i = 0u; i < count; ++i)
        {
            batch[i].sequence = next + i;
            batch[i].inverse = ~(next + i);
        }
        const uint32_t written = LaiueChannelWrite(context, batch, count);
        CHECK(written <= count);
        if (!written)
        {
            CHECK(PlatformMonotonicMilliseconds() < deadline);
            PlatformCpuRelax();
        }
        next += written;
    }
    return 0u;
}

static void Concurrent(void)
{
    LaiueChannel *channel = LaiueChannelCreate(64u, sizeof(Message));
    CHECK(channel);
    PlatformThread producer;
    CHECK(PlatformThreadStart(&producer, Produce, channel));
    const uint64_t deadline = PlatformMonotonicMilliseconds() + 10000u;
    uint32_t next = 0u;
    Message batch[23];
    while (next < MESSAGE_COUNT)
    {
        const uint32_t count = LaiueChannelRead(channel, batch, 23u);
        CHECK(count <= 23u && count <= MESSAGE_COUNT - next);
        if (!count)
        {
            CHECK(PlatformMonotonicMilliseconds() < deadline);
            PlatformCpuRelax();
        }
        for (uint32_t i = 0u; i < count; ++i)
        {
            CHECK(batch[i].sequence == next && batch[i].inverse == ~next);
            ++next;
        }
    }
    PlatformThreadJoin(&producer);
    CHECK(LaiueChannelRead(channel, batch, 1u) == 0u);
    LaiueChannelDestroy(channel);
}

LAIUE_TEST_ENTRY(ChannelTestEntryPoint)
{
    Arguments();
    Wrap();
    Concurrent();
    LAIUE_TEST_SUCCESS();
}
