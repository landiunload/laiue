#include "test_runtime.h"

/* Seed the private cursors of an empty FIFO without billions of transfers. */
#include "channel/channel.c"

static void Rollover(uint32_t start)
{
    LaiueChannel *channel = LaiueChannelCreate(4u, 1u);
    if (!channel)
        LaiueTestRuntimeExit(1);
    channel->writer.position = start;
    channel->reader.position = start;
    channel->writer.peer = start;
    channel->reader.peer = start;

    /* A partial write fills the ring while the reader still has two bytes
     * cached. Use those before refreshing the peer cursor on the next read. */
    const char input[] = "abcdefgh";
    char output[] = "--------";
    if (LaiueChannelWrite(channel, input, 3u) != 3u ||
        LaiueChannelRead(channel, output, 1u) != 1u ||
        LaiueChannelWrite(channel, input + 3, 3u) != 2u ||
        LaiueChannelWrite(channel, input + 5, 1u) != 0u ||
        LaiueChannelRead(channel, output + 1, 2u) != 2u ||
        LaiueChannelWrite(channel, input + 5, 3u) != 2u ||
        LaiueChannelRead(channel, output + 3, 5u) != 4u ||
        LaiueChannelRead(channel, output + 7, 1u) != 0u || memcmp(output, "abcdefg-", 8u) != 0)
    {
        LaiueTestRuntimeWrite("channel lost FIFO order or capacity across cursor rollover\n");
        LaiueTestRuntimeExit(1);
    }
    LaiueChannelDestroy(channel);
}

LAIUE_TEST_ENTRY(ChannelRolloverTestEntryPoint)
{
    for (uint32_t offset = 0u; offset < 4u; ++offset)
        Rollover(UINT32_MAX - offset);
    LAIUE_TEST_SUCCESS();
}
