#include "channel/channel.h"
#include "platform/system.h"

#include <string.h>

/* Keep the two frequently written cursors and the immutable geometry apart.
 * Each endpoint may reuse the last observed peer position until it needs
 * more space/data. Only the owner accesses its cached copy. */
typedef struct Cursor
{
    volatile uint32_t position;
    uint32_t peer;
    uint32_t padding[14];
} Cursor;

struct LaiueChannel
{
    Cursor writer;
    Cursor reader;
    uint32_t capacity;
    uint32_t width;
};

LaiueChannel *LaiueChannelCreate(uint32_t capacity, uint32_t elementBytes)
{
    if (!capacity || capacity > (1u << 20) || (capacity & (capacity - 1u)) || !elementBytes ||
        elementBytes > (256u * 1024u * 1024u) / capacity)
        return NULL;

    LaiueChannel *channel =
        PlatformAllocate(sizeof(*channel) + (size_t)capacity * elementBytes, false);
    if (channel)
        *channel = (LaiueChannel){.capacity = capacity, .width = elementBytes};
    return channel;
}

void LaiueChannelDestroy(LaiueChannel *channel)
{
    PlatformFree(channel);
}

/* Positions wrap modulo 2^32. The distance never exceeds capacity, which
 * divides 2^32, so both subtraction and ring indexing survive rollover. */
static uint32_t Transfer(LaiueChannel *channel, const void *input, void *output, uint32_t count)
{
    if (!channel || !count || (!input && !output))
        return 0u;

    const uint32_t capacity = channel->capacity;
    Cursor *own = input ? &channel->writer : &channel->reader;
    const Cursor *peer = input ? &channel->reader : &channel->writer;
    const uint32_t position = PlatformAtomicLoadU32Acquire(&own->position);
    uint32_t available = input ? capacity - (position - own->peer) : own->peer - position;
    if (available < count)
    {
        own->peer = PlatformAtomicLoadU32Acquire(&peer->position);
        available = input ? capacity - (position - own->peer) : own->peer - position;
        if (!available)
            return 0u;
        if (count > available)
            count = available;
    }

    const uint32_t start = position & (capacity - 1u);
    const uint32_t first = count < capacity - start ? count : capacity - start;
    const size_t width = channel->width;
    const size_t bytes = first * width;
    unsigned char *ring = (unsigned char *)(channel + 1);
    if (input)
    {
        memcpy(ring + start * width, input, bytes);
        if (first < count)
            memcpy(ring, (const unsigned char *)input + bytes, (count - first) * width);
    }
    else
    {
        memcpy(output, ring + start * width, bytes);
        if (first < count)
            memcpy((unsigned char *)output + bytes, ring, (count - first) * width);
    }
    /* Publish complete records, or return slots only after copying them out. */
    PlatformAtomicStoreU32Release(&own->position, position + count);
    return count;
}

uint32_t LaiueChannelWrite(LaiueChannel *channel, const void *items, uint32_t count)
{
    return Transfer(channel, items, NULL, count);
}

uint32_t LaiueChannelRead(LaiueChannel *channel, void *items, uint32_t count)
{
    return Transfer(channel, NULL, items, count);
}
