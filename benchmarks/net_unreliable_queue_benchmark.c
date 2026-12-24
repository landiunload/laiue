/* A constant population of queued datagrams, with one dequeue and one enqueue
 * per iteration. No packets, sockets, encryption or simulator are involved. */
#include "net/net_internal.h"
#include "platform/system.h"
#include "test_runtime.h"

#include <string.h>

#define ITERATIONS 300000u
#define PAYLOAD_BYTES 1024u

bool NetEventPush(LaiueNetEndpoint *endpoint, const NetPeer *peer, LaiueNetEventType type,
                  uint32_t channel, LaiueNetDelivery delivery, const uint8_t *data, uint32_t size)
{
    (void)endpoint;
    (void)peer;
    (void)type;
    (void)channel;
    (void)delivery;
    (void)data;
    (void)size;
    LaiueTestRuntimeExit(1);
    return false;
}

uint32_t NetPeerMaxUnreliable(const NetPeer *peer)
{
    return peer->pmtu.base - NET_SHORT_OVERHEAD - 14u;
}

static void Check(bool condition)
{
    if (!condition)
        LaiueTestRuntimeExit(1);
}

static void WriteUnsigned(uint64_t value)
{
    char reversed[21], text[22];
    uint32_t length = 0u;
    do
    {
        reversed[length++] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value != 0u);
    for (uint32_t i = 0u; i < length; ++i)
        text[i] = reversed[length - i - 1u];
    text[length] = '\0';
    LaiueTestRuntimeWrite(text);
}

static void Push(LaiueNetEndpoint *endpoint, NetPeer *peer, uint8_t *payload, uint32_t index,
                 uint32_t size)
{
    NetStore32(payload, index);
    Check(NetPeerQueueUnreliable(endpoint, peer, 0u, (index & 1u) != 0u, payload, size) ==
          LAIUE_NET_OK);
}

static uint64_t Pop(NetPeer *peer, uint32_t index, uint32_t size)
{
    uint8_t frame[NET_DATAGRAM_BASE];
    const uint32_t used = NetPeerWriteUnreliable(peer, frame, sizeof(frame));
    const bool sequenced = (index & 1u) != 0u;
    Check(used > 2u && frame[0] == (sequenced ? NET_FRAME_SEQUENCED : NET_FRAME_DATAGRAM) &&
          frame[1] == 0u);
    const uint8_t *cursor = frame + 2u, *end = frame + used;
    uint64_t sequence = 0u, length = 0u;
    if (sequenced)
        Check(NetVarintRead(&cursor, end, &sequence) && sequence == (index + 1u) / 2u);
    Check(NetVarintRead(&cursor, end, &length) && length == size &&
          (uint64_t)(end - cursor) == size && NetLoad32(cursor) == index &&
          cursor[size - 1u] == 0x5Au);
    return (uint64_t)index + sequence + cursor[size - 1u];
}

static void Run(uint32_t population, uint32_t size)
{
    LaiueNetEndpoint endpoint = {0};
    NetPeer peer = {0};
    NetChannel channel = {0};
    uint8_t payload[PAYLOAD_BYTES];
    memset(payload, 0x5A, sizeof(payload));
    peer.channels = &channel;
    peer.channelCount = 1u;
    peer.pmtu.base = NET_DATAGRAM_BASE;
    endpoint.unreliableLifetime = UINT64_C(1000000);
    for (uint32_t i = 0u; i < population; ++i)
        Push(&endpoint, &peer, payload, i, size);
    const uint32_t bytes = NetPeerQueuedUnreliable(&peer);
    const uint32_t capacity = peer.unreliableCapacity;
    uint64_t checksum = 0u;
    const uint64_t start = PlatformMonotonicNanoseconds();
    for (uint32_t i = 0u; i < ITERATIONS; ++i)
    {
        checksum += Pop(&peer, i, size);
        Push(&endpoint, &peer, payload, i + population, size);
    }
    const uint64_t elapsed = PlatformMonotonicNanoseconds() - start;
    Check(NetPeerQueuedUnreliable(&peer) == bytes && peer.unreliableDropped == 0u &&
          peer.unreliableCapacity == capacity);
    for (uint32_t i = ITERATIONS; i < ITERATIONS + population; ++i)
        checksum += Pop(&peer, i, size);
    Check(NetPeerQueuedUnreliable(&peer) == 0u);
    PlatformFree(peer.unreliable);
    LaiueTestRuntimeWrite("population=");
    WriteUnsigned(population);
    LaiueTestRuntimeWrite(" payload=");
    WriteUnsigned(size);
    LaiueTestRuntimeWrite(" bytes=");
    WriteUnsigned(bytes);
    LaiueTestRuntimeWrite(" capacity=");
    WriteUnsigned(capacity);
    LaiueTestRuntimeWrite(" elapsed_ns=");
    WriteUnsigned(elapsed);
    LaiueTestRuntimeWrite(" checksum=");
    WriteUnsigned(checksum);
    LaiueTestRuntimeWrite("\n");
}

LAIUE_TEST_ENTRY(NetUnreliableQueueBenchmarkEntryPoint)
{
    Run(1u, 64u);
    Run(120u, 1024u);
    Run(1400u, 64u);
    LAIUE_TEST_SUCCESS();
}
