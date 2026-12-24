/* Отказы памяти в транспорте. Через эти обёртки выделяют память только
 * скопированные исходники конечной точки; симулятор сети, тест и платформа
 * пользуются обычным аллокатором.
 *
 * Сценарий — соединение, обмен надёжными сообщениями по сети с потерями и
 * перестановками, ненадёжные сообщения, закрытие с доставкой очереди —
 * повторяется, и в каждом прогоне отказывает очередное выделение: одно
 * (отказ временный) или все начиная с него (память кончилась). Ни один
 * отказ не роняет процесс и не теряет память, а соединение либо доставляет
 * всё по порядку, либо закрывается с понятной причиной. Серия идёт и с
 * CUBIC, и с BBR: соединению BBR память нужна и под модель пути. */

#include "net/net_internal.h"
#include "platform/system.h"
#include "test_runtime.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define PROTOCOL UINT64_C(0x6C61697565666C74)
#define TICK UINT64_C(1000)
#define CHANNELS 2u
#define SCENARIO_MICROSECONDS UINT64_C(20000000)
#define FAILURE_LIMIT 4000u

static uint32_t allocateCalls, failAllocateCall, liveAllocations, reallocateCalls;
static size_t largestReallocation;
static bool failPersistently;
static uint8_t scratch[80000];

static const uint32_t sizes[] = {0u, 3u, 700u, 3000u, 70000u, 1u, 1500u};
#define MESSAGE_COUNT ((uint32_t)(sizeof(sizes) / sizeof(sizes[0])))

static void Expect(bool condition, const char *message)
{
    if (condition)
        return;
    LaiueTestRuntimeWrite("Net failure check failed: ");
    LaiueTestRuntimeWrite(message);
    LaiueTestRuntimeWrite("\n");
    LaiueTestRuntimeExit(1);
}

static bool Fails(void)
{
    ++allocateCalls;
    return failAllocateCall != 0u && (allocateCalls == failAllocateCall ||
                                      (failPersistently && allocateCalls > failAllocateCall));
}

void *NetTestAllocate(size_t size, bool zero)
{
    if (Fails())
        return NULL;
    void *memory = PlatformAllocate(size, zero);
    if (memory != NULL)
        ++liveAllocations;
    return memory;
}

void *NetTestReallocate(void *memory, size_t size, bool zeroNew)
{
    ++reallocateCalls;
    if (size > largestReallocation)
        largestReallocation = size;
    if (Fails())
        return NULL;
    void *grown = PlatformReallocate(memory, size, zeroNew);
    if (memory == NULL && grown != NULL)
        ++liveAllocations;
    return grown;
}

void NetTestFree(void *memory)
{
    if (memory != NULL)
        --liveAllocations;
    PlatformFree(memory);
}

typedef struct Side
{
    LaiueNetEndpoint *endpoint;
    LaiueNetDriverV1 driver;
    LaiueNetAddress address;
    uint64_t randomState;
    LaiueNetPeer peer;
    bool announced;
    uint32_t connected;
    uint32_t disconnected;
    uint32_t reason;
    uint32_t received[CHANNELS];
    uint32_t sent[CHANNELS];
} Side;

static uint8_t Pattern(uint32_t direction, uint32_t channel, uint32_t index, uint32_t position)
{
    return (uint8_t)(direction * 59u + channel * 31u + index * 7u + position * 11u +
                     (position >> 8u));
}

static bool TestRandom(void *context, void *output, uint32_t size)
{
    uint64_t *state = context;
    uint8_t *bytes = output;
    for (uint32_t index = 0u; index < size; ++index)
    {
        *state ^= *state << 13u;
        *state ^= *state >> 7u;
        *state ^= *state << 17u;
        bytes[index] = (uint8_t)(*state >> 24u);
    }
    return true;
}

static void Handle(Side *side, uint32_t direction, const LaiueNetEvent *event)
{
    if (event->type == LAIUE_NET_EVENT_CONNECTED)
    {
        Expect(side->connected == 0u, "a peer connects once");
        ++side->connected;
        side->announced = true;
        side->peer = event->peer;
        return;
    }
    if (event->type == LAIUE_NET_EVENT_DISCONNECTED)
    {
        Expect(side->announced && event->peer == side->peer && side->disconnected == 0u,
               "every announced peer is closed exactly once");
        ++side->disconnected;
        side->announced = false;
        side->reason = event->reason;
        return;
    }
    Expect(event->type == LAIUE_NET_EVENT_MESSAGE && event->peer == side->peer, "message event");
    if (event->delivery != LAIUE_NET_RELIABLE)
        return;
    /* Надёжные сообщения не теряются и не переставляются, даже когда память
     * отказывает: либо следующее по порядку, либо соединение закрыто. */
    const uint32_t channel = event->channel;
    Expect(channel < CHANNELS && side->received[channel] < MESSAGE_COUNT, "known channel");
    const uint32_t index = side->received[channel];
    Expect(event->size == sizes[index], "reliable messages arrive whole and in order");
    const uint8_t *bytes = event->data;
    for (uint32_t position = 0u; position < event->size; ++position)
    {
        if (bytes[position] != Pattern(direction, channel, index, position))
            Expect(false, "reliable message bytes are intact");
    }
    ++side->received[channel];
}

static void Poll(Side *side, uint32_t direction)
{
    LaiueNetEvent event = {.structSize = sizeof(event)};
    while (LaiueNetPollEvent(side->endpoint, &event))
        Handle(side, direction, &event);
}

/* Докладывает очередные сообщения; отказ памяти в очереди — тоже ответ. */
static void Feed(Side *side, uint32_t direction)
{
    if (side->connected == 0u || side->disconnected != 0u)
        return;
    for (uint32_t channel = 0u; channel < CHANNELS; ++channel)
    {
        while (side->sent[channel] < MESSAGE_COUNT)
        {
            const uint32_t index = side->sent[channel];
            for (uint32_t position = 0u; position < sizes[index]; ++position)
                scratch[position] = Pattern(direction, channel, index, position);
            const LaiueNetStatus status = LaiueNetSend(side->endpoint, side->peer, channel,
                                                       LAIUE_NET_RELIABLE, scratch, sizes[index]);
            Expect(status == LAIUE_NET_OK || status == LAIUE_NET_OUT_OF_MEMORY ||
                       status == LAIUE_NET_WOULD_BLOCK || status == LAIUE_NET_NOT_CONNECTED,
                   "a send either queues or reports why not");
            if (status != LAIUE_NET_OK)
                break;
            ++side->sent[channel];
        }
    }
    memset(scratch, 0x5A, 64u);
    const LaiueNetStatus status =
        LaiueNetSend(side->endpoint, side->peer, 1u, LAIUE_NET_SEQUENCED, scratch, 64u);
    Expect(status == LAIUE_NET_OK || status == LAIUE_NET_OUT_OF_MEMORY ||
               status == LAIUE_NET_NOT_CONNECTED,
           "an unreliable send either queues or reports why not");
}

static bool Delivered(const Side *receiver)
{
    for (uint32_t channel = 0u; channel < CHANNELS; ++channel)
    {
        if (receiver->received[channel] != MESSAGE_COUNT)
            return false;
    }
    return true;
}

/* Один прогон с управлением перегрузкой control. true — отказ так и не
 * наступил: сценарий выделяет меньше. */
static bool RunScenario(uint32_t control, uint32_t failAt, bool persistent)
{
    LaiueNetSimulator *simulator = NULL;
    const LaiueNetSimulatorDesc simulatorDesc = {.structSize = sizeof(simulatorDesc), .seed = 3u};
    const LaiueNetSimulatorConditions conditions = {
        .structSize = sizeof(conditions),
        .latencyMicroseconds = 5000u,
        .jitterMicroseconds = 5000u,
        .lossPerMillion = 50000u,
    };
    Side sides[2];
    Side *server = &sides[0];
    Side *client = &sides[1];
    memset(sides, 0, sizeof(sides));
    Expect(LaiueNetSimulatorCreate(&simulatorDesc, &simulator) == LAIUE_NET_OK &&
               LaiueNetSimulatorSetConditions(simulator, &conditions) == LAIUE_NET_OK,
           "simulator");
    allocateCalls = 0u;
    failAllocateCall = failAt;
    failPersistently = persistent;

    for (uint32_t index = 0u; index < 2u; ++index)
    {
        Side *side = &sides[index];
        LaiueNetEndpointDesc desc = {
            .structSize = sizeof(desc),
            .flags = index == 0u ? LAIUE_NET_ENDPOINT_ACCEPT : 0u,
            .driver = &side->driver,
            .protocolId = PROTOCOL,
            .channelCount = CHANNELS,
            .receiveWindowBytes = 16384u,
            .random = TestRandom,
            .randomContext = &side->randomState,
            .congestionControl = control,
        };
        side->randomState = UINT64_C(0x9E3779B97F4A7C15) * (index + 1u);
        Expect(LaiueNetAddressParse(index == 0u ? "10.0.0.1:4000" : "10.0.0.2:5000",
                                    &side->address) == LAIUE_NET_OK &&
                   LaiueNetSimulatorOpen(simulator, &side->address, &side->driver) == LAIUE_NET_OK,
               "simulator port");
        const LaiueNetStatus status = LaiueNetEndpointCreate(&desc, &side->endpoint);
        Expect(status == LAIUE_NET_OK ||
                   (status == LAIUE_NET_OUT_OF_MEMORY && side->endpoint == NULL),
               "an endpoint is created or the failure is reported");
    }
    if (server->endpoint != NULL && client->endpoint != NULL)
    {
        LaiueNetConnectDesc connect = {.structSize = sizeof(connect), .address = server->address};
        const LaiueNetStatus status = LaiueNetConnect(client->endpoint, &connect, &client->peer);
        Expect(status == LAIUE_NET_OK || status == LAIUE_NET_OUT_OF_MEMORY,
               "a connection starts or the failure is reported");
        client->announced = status == LAIUE_NET_OK;
        bool flushing = false;
        const uint64_t duration = persistent ? SCENARIO_MICROSECONDS / 8u : SCENARIO_MICROSECONDS;
        for (uint64_t now = TICK; now <= duration; now += TICK)
        {
            Expect(LaiueNetSimulatorAdvance(simulator, now) == LAIUE_NET_OK, "advance");
            for (uint32_t index = 0u; index < 2u; ++index)
            {
                Expect(LaiueNetUpdate(sides[index].endpoint, now) == LAIUE_NET_OK,
                       "an update survives any allocation failure");
                Poll(&sides[index], index);
            }
            Feed(client, 0u);
            Feed(server, 1u);
            const bool done = Delivered(server) && Delivered(client);
            if (done && !flushing && client->announced)
            {
                Expect(LaiueNetDisconnect(client->endpoint, client->peer, 3u,
                                          LAIUE_NET_DISCONNECT_FLUSH) == LAIUE_NET_OK,
                       "flushing disconnect");
                flushing = true;
            }
            if (!client->announced && !server->announced && (flushing || client->disconnected))
                break;
            /* Без соединения сценарию дальше делать нечего. */
            if (status != LAIUE_NET_OK)
                break;
        }
        if (!persistent && status == LAIUE_NET_OK)
        {
            /* Временный отказ кончает соединение только нехваткой памяти одной из
             * сторон; иначе оно доставляет всё и закрывается обычным порядком. */
            Expect(client->disconnected != 0u, "the connection ends in time");
            const bool normal = flushing && client->reason == LAIUE_NET_REASON_LOCAL &&
                                server->reason == LAIUE_NET_REASON_REMOTE;
            Expect(normal || client->reason == LAIUE_NET_REASON_RESOURCE ||
                       server->reason == LAIUE_NET_REASON_RESOURCE,
                   "a connection ends normally or for lack of memory");
            Expect(!normal || (Delivered(server) && Delivered(client)),
                   "a normal close follows full delivery");
            Expect(!server->announced, "the server learns about the end");
        }
    }
    const bool reached = failAt != 0u && allocateCalls >= failAt;
    failAllocateCall = 0u;
    LaiueNetEndpointDestroy(client->endpoint);
    LaiueNetEndpointDestroy(server->endpoint);
    LaiueNetSimulatorDestroy(simulator);
    Expect(liveAllocations == 0u, "endpoints free everything they allocated");
    return !reached;
}

static int32_t DiscardSend(void *context, const LaiueNetAddress *to, const void *bytes, uint32_t size)
{
    (void)context;
    (void)to;
    (void)bytes;
    (void)size;
    return 0;
}

static int32_t EmptyReceive(void *context, LaiueNetAddress *from, void *bytes, uint32_t capacity)
{
    (void)context;
    (void)from;
    (void)bytes;
    (void)capacity;
    return 0;
}

static void WriteCount(size_t value)
{
    char text[24];
    size_t index = sizeof(text) - 1u;
    text[index] = '\0';
    do
    {
        text[--index] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value);
    LaiueTestRuntimeWrite(text + index);
}

/* The application consumes one event at a time but always leaves a small
 * backlog. Its event table must not grow with the lifetime of the endpoint. */
static void TestPartialEventDrain(void)
{
    enum { backlog = 16, rounds = 1024 };
    uint64_t random = UINT64_C(0x9E3779B97F4A7C15);
    const LaiueNetDriverV1 driver = {
        .structSize = sizeof(driver),
        .send = DiscardSend,
        .receive = EmptyReceive,
    };
    const LaiueNetEndpointDesc desc = {
        .structSize = sizeof(desc),
        .driver = &driver,
        .protocolId = PROTOCOL,
        .maxPeers = 2u,
        .random = TestRandom,
        .randomContext = &random,
    };
    LaiueNetEndpoint *endpoint = NULL;
    LaiueNetConnectDesc connectDesc = {.structSize = sizeof(connectDesc)};
    LaiueNetPeer held = 0u, ring[backlog];
    uint32_t warm = 0u;
    size_t warmBytes = 0u;
    failAllocateCall = 0u;
    reallocateCalls = 0u;
    largestReallocation = 0u;
    Expect(LaiueNetEndpointCreate(&desc, &endpoint) == LAIUE_NET_OK &&
               LaiueNetAddressParse("10.0.0.2:5000", &connectDesc.address) == LAIUE_NET_OK &&
               LaiueNetConnect(endpoint, &connectDesc, &held) == LAIUE_NET_OK,
           "a live connecting peer has a reserved terminal event");
    for (uint32_t i = 0u; i < rounds; ++i)
    {
        LaiueNetPeer peer = 0u;
        Expect(LaiueNetConnect(endpoint, &connectDesc, &peer) == LAIUE_NET_OK &&
                   LaiueNetDisconnect(endpoint, peer, i, 0u) == LAIUE_NET_OK,
               "another connection starts and ends");
        if (i >= backlog)
        {
            LaiueNetEvent event = {.structSize = sizeof(event)};
            Expect(LaiueNetPollEvent(endpoint, &event) && event.type == LAIUE_NET_EVENT_DISCONNECTED &&
                       event.reason == LAIUE_NET_REASON_LOCAL && event.code == i - backlog &&
                       event.peer == ring[i % backlog], "partial event consumption preserves order");
        }
        ring[i % backlog] = peer;
        Expect(LaiueNetUpdate(endpoint, (uint64_t)(i + 1u) * TICK) == LAIUE_NET_OK,
               "update with a nonempty backlog");
        if (i + 1u == backlog)
        {
            warm = reallocateCalls;
            warmBytes = largestReallocation;
        }
    }
    Expect(LaiueNetDisconnect(endpoint, held, rounds, 0u) == LAIUE_NET_OK,
           "reserved terminal event survives compaction");
    for (uint32_t i = rounds - backlog; i <= rounds; ++i)
    {
        LaiueNetEvent event = {.structSize = sizeof(event)};
        Expect(LaiueNetPollEvent(endpoint, &event) && event.type == LAIUE_NET_EVENT_DISCONNECTED &&
                   event.reason == LAIUE_NET_REASON_LOCAL && event.code == i &&
                   event.peer == (i == rounds ? held : ring[i % backlog]),
               "drain remaining events in order");
    }
    LaiueNetEvent event = {.structSize = sizeof(event)};
    Expect(!LaiueNetPollEvent(endpoint, &event), "no lost or extra events");
    LaiueTestRuntimeWrite("Partial event drain: reallocations ");
    WriteCount(warm);
    LaiueTestRuntimeWrite(" -> ");
    WriteCount(reallocateCalls);
    LaiueTestRuntimeWrite(", largest allocation ");
    WriteCount(warmBytes);
    LaiueTestRuntimeWrite(" -> ");
    WriteCount(largestReallocation);
    LaiueTestRuntimeWrite(" bytes.\n");
    Expect(reallocateCalls == warm, "no event table growth under a steady small backlog");
    LaiueNetEndpointDestroy(endpoint);
    Expect(liveAllocations == 0u, "all allocations are freed");
}

/* Two messages remain queued throughout a long, otherwise healthy exchange.
 * Waiting for the reliable queue to be acknowledged before polling prevents
 * the simulation from silently falling into the fully-drained case. */
static void StepPair(LaiueNetSimulator *simulator, Side *sides, uint64_t *now)
{
    *now += TICK;
    Expect(LaiueNetSimulatorAdvance(simulator, *now) == LAIUE_NET_OK, "advance payload test");
    for (uint32_t index = 0u; index < 2u; ++index)
        Expect(LaiueNetUpdate(sides[index].endpoint, *now) == LAIUE_NET_OK, "update payload test");
}

static void CheckPayloadEvent(const LaiueNetEvent *event, LaiueNetPeer peer, uint32_t sequence,
                              uint32_t size)
{
    Expect(event->type == LAIUE_NET_EVENT_MESSAGE && event->peer == peer &&
               event->delivery == LAIUE_NET_RELIABLE && event->channel == 0u &&
               event->size == size && event->data != NULL, "ordered payload event");
    const uint8_t *bytes = event->data;
    for (uint32_t index = 0u; index < size; ++index)
        Expect(bytes[index] == Pattern(0u, 0u, sequence, index), "payload remains intact");
}

static uint32_t PayloadSize(uint32_t sequence, bool small)
{
    if (small)
        return 512u;
    /* Interleave small, empty and larger-than-arena-chunk messages. */
    return sequence % 19u == 0u ? 70000u : (sequence % 13u == 0u ? 0u : 4096u);
}

static void TestPartialPayloadDrain(bool small)
{
    const uint32_t messages = small ? 256u : 128u;
    LaiueNetSimulator *simulator = NULL;
    const LaiueNetSimulatorDesc simDesc = {.structSize = sizeof(simDesc), .seed = 13u};
    Side sides[2] = {0};
    uint64_t now = 0u;
    size_t maxArenaCapacity = 0u;
    failAllocateCall = 0u;
    Expect(LaiueNetSimulatorCreate(&simDesc, &simulator) == LAIUE_NET_OK, "payload simulator");
    for (uint32_t index = 0u; index < 2u; ++index)
    {
        Side *side = &sides[index];
        const LaiueNetEndpointDesc desc = {
            .structSize = sizeof(desc), .driver = &side->driver, .protocolId = PROTOCOL,
            .flags = index == 0u ? LAIUE_NET_ENDPOINT_ACCEPT : 0u,
            .eventBacklogBytes = small ? 4096u : 256u * 1024u, .random = TestRandom,
            .randomContext = &side->randomState,
        };
        side->randomState = UINT64_C(0x9E3779B97F4A7C15) * (index + 1u);
        Expect(LaiueNetAddressParse(index == 0u ? "10.0.0.1:4000" : "10.0.0.2:5000",
                                    &side->address) == LAIUE_NET_OK &&
                   LaiueNetSimulatorOpen(simulator, &side->address, &side->driver) == LAIUE_NET_OK &&
                   LaiueNetEndpointCreate(&desc, &side->endpoint) == LAIUE_NET_OK, "payload port");
    }
    LaiueNetConnectDesc connect = {.structSize = sizeof(connect), .address = sides[0].address};
    Expect(LaiueNetConnect(sides[1].endpoint, &connect, &sides[1].peer) == LAIUE_NET_OK, "connect payload test");
    for (uint32_t tick = 0u; tick < 2000u && (!sides[0].connected || !sides[1].connected); ++tick)
    {
        StepPair(simulator, sides, &now);
        Poll(&sides[0], 0u);
        Poll(&sides[1], 1u);
    }
    Expect(sides[0].connected && sides[1].connected, "payload test connected");
    for (uint32_t sequence = 0u; sequence < messages; ++sequence)
    {
        const uint32_t size = PayloadSize(sequence, small);
        for (uint32_t index = 0u; index < size; ++index)
            scratch[index] = Pattern(0u, 0u, sequence, index);
        Expect(LaiueNetSend(sides[1].endpoint, sides[1].peer, 0u, LAIUE_NET_RELIABLE,
                           scratch, size) == LAIUE_NET_OK, "enqueue next payload");
        LaiueNetPeerInfo info = {.structSize = sizeof(info)};
        for (uint32_t tick = 0u; tick < 2000u; ++tick)
        {
            StepPair(simulator, sides, &now);
            Expect(LaiueNetPeerGetInfo(sides[1].endpoint, sides[1].peer, &info) == LAIUE_NET_OK &&
                       info.state == LAIUE_NET_PEER_CONNECTED, "connection remains healthy");
            if (info.queuedReliableBytes == 0u)
                break;
        }
        if (info.queuedReliableBytes != 0u)
        {
            LaiueTestRuntimeWrite("Partial payload drain stalled at message ");
            WriteCount(sequence);
            LaiueTestRuntimeWrite(".\n");
        }
        Expect(info.queuedReliableBytes == 0u, "new message delivered with two unread events");
        size_t capacity = 0u;
        for (const NetArenaChunk *chunk = sides[0].endpoint->arenaFirst;
             chunk != NULL; chunk = chunk->next)
            capacity += chunk->capacity;
        if (capacity > maxArenaCapacity)
            maxArenaCapacity = capacity;
        Expect(capacity <= (small ? 2u * NET_ARENA_CHUNK : 4u * 70000u),
               "payload chunks remain bounded under partial drain");
        if (sequence >= 2u)
        {
            LaiueNetEvent event = {.structSize = sizeof(event)};
            const uint32_t expected = sequence - 2u;
            Expect(LaiueNetPollEvent(sides[0].endpoint, &event), "poll previously delivered payload");
            if (PayloadSize(expected, small) == 0u)
                Expect(event.type == LAIUE_NET_EVENT_MESSAGE && event.size == 0u &&
                           event.peer == sides[0].peer && event.delivery == LAIUE_NET_RELIABLE &&
                           event.channel == 0u, "empty message remains ordered");
            else
                CheckPayloadEvent(&event, sides[0].peer, expected, PayloadSize(expected, small));
        }
    }
    /* The final two borrowed pointers both survive more polls in this frame. */
    LaiueNetEvent first = {.structSize = sizeof(first)}, second = {.structSize = sizeof(second)};
    Expect(LaiueNetPollEvent(sides[0].endpoint, &first) &&
               LaiueNetPollEvent(sides[0].endpoint, &second), "drain final payloads");
    CheckPayloadEvent(&first, sides[0].peer, messages - 2u, PayloadSize(messages - 2u, small));
    CheckPayloadEvent(&second, sides[0].peer, messages - 1u, PayloadSize(messages - 1u, small));
    LaiueNetEvent none = {.structSize = sizeof(none)};
    Expect(!LaiueNetPollEvent(sides[0].endpoint, &none), "no extra payloads");
    StepPair(simulator, sides, &now);
    Expect(sides[0].endpoint->arenaBytes == 0u && sides[0].endpoint->arenaConsumed == 0u &&
               sides[0].endpoint->arenaFirst == sides[0].endpoint->arenaCurrent,
           "fully drained arena is reset on update");
    LaiueNetEndpointDestroy(sides[0].endpoint);
    LaiueNetEndpointDestroy(sides[1].endpoint);
    LaiueNetSimulatorDestroy(simulator);
    Expect(liveAllocations == 0u, "payload allocations freed");
    LaiueTestRuntimeWrite("Partial payload drain: ");
    WriteCount(messages);
    LaiueTestRuntimeWrite(" messages delivered in order, peak arena capacity ");
    WriteCount(maxArenaCapacity);
    LaiueTestRuntimeWrite(" bytes.\n");
}

static void TestUnreliableGrowthFailure(void)
{
    /* Keep the large fixture off the stack in the Windows no-CRT build. */
    static LaiueNetEndpoint endpoint;
    static NetPeer peer;
    static NetChannel channel;
    memset(&endpoint, 0, sizeof(endpoint));
    memset(&peer, 0, sizeof(peer));
    memset(&channel, 0, sizeof(channel));
    peer.channels = &channel;
    peer.channelCount = 1u;
    peer.pmtu.base = NET_DATAGRAM_BASE;
    endpoint.unreliableLifetime = 1000u;
    allocateCalls = failAllocateCall = 0u;
    failPersistently = false;
    Expect(liveAllocations == 0u, "queue test begins without allocations");
    uint8_t frame[NET_DATAGRAM_BASE];
    Expect(NetPeerQueueUnreliable(&endpoint, &peer, 0u, false, scratch, 0u) == LAIUE_NET_OK &&
               NetPeerWriteUnreliable(&peer, frame, sizeof(frame)) != 0u,
           "initial queue allocation");
    peer.unreliableHead = peer.unreliableTail = UINT32_MAX - 10u;
    static const uint32_t lengths[] = {1100u, 800u, 1100u};
    for (uint32_t i = 0u; i < 2u; ++i)
    {
        memset(scratch, (int)(i + 1u), lengths[i]);
        Expect(NetPeerQueueUnreliable(&endpoint, &peer, 0u, true, scratch, lengths[i]) ==
                   LAIUE_NET_OK,
               "wrapped messages queue before growth");
    }
    const uint32_t head = peer.unreliableHead, tail = peer.unreliableTail;
    const uint32_t capacity = peer.unreliableCapacity;
    uint8_t *const storage = peer.unreliable;
    const uint64_t sequence = channel.sequenceNext;
    memset(scratch, 3, lengths[2]);
    failAllocateCall = allocateCalls + 1u;
    Expect(NetPeerQueueUnreliable(&endpoint, &peer, 0u, true, scratch, lengths[2]) ==
               LAIUE_NET_OUT_OF_MEMORY,
           "wrapped queue growth reports memory failure");
    Expect(peer.unreliable == storage && peer.unreliableHead == head &&
               peer.unreliableTail == tail && peer.unreliableCapacity == capacity &&
               channel.sequenceNext == sequence && peer.unreliableDropped == 0u,
           "failed growth changes neither queue nor sequence");
    failAllocateCall = 0u;
    Expect(NetPeerQueueUnreliable(&endpoint, &peer, 0u, true, scratch, lengths[2]) == LAIUE_NET_OK,
           "queue recovers after transient allocation failure");
    for (uint32_t i = 0u; i < 3u; ++i)
    {
        const uint32_t used = NetPeerWriteUnreliable(&peer, frame, sizeof(frame));
        Expect(used >= 4u && frame[0] == NET_FRAME_SEQUENCED && frame[1] == 0u,
               "recovered queue emits the expected frame");
        const uint8_t *cursor = frame + 2u, *end = frame + used;
        uint64_t seq = 0u, size = 0u;
        Expect(NetVarintRead(&cursor, end, &seq) && seq == i + 1u &&
                   NetVarintRead(&cursor, end, &size) && size == lengths[i] &&
                   (uint64_t)(end - cursor) == size,
               "recovered queue preserves sequence and length");
        for (uint32_t j = 0u; j < lengths[i]; ++j)
            Expect(cursor[j] == i + 1u, "recovered queue preserves payload");
    }
    Expect(NetPeerQueuedUnreliable(&peer) == 0u, "recovered queue drains");
    NetTestFree(peer.unreliable);
    Expect(liveAllocations == 0u, "growth failure test frees all storage");
}

LAIUE_TEST_ENTRY(NetFailureTestEntryPoint)
{
    TestUnreliableGrowthFailure();
    TestPartialEventDrain();
    TestPartialPayloadDrain(false);
    TestPartialPayloadDrain(true);
    for (uint32_t control = LAIUE_NET_CONGESTION_CUBIC; control <= LAIUE_NET_CONGESTION_BBR;
         ++control)
    {
        /* Без отказов сценарий доставляет всё и закрывается обычным порядком. */
        Expect(RunScenario(control, 0u, false), "the scenario runs without failures");
        uint32_t transient = 0u;
        bool completed = false;
        for (uint32_t failAt = 1u; failAt <= FAILURE_LIMIT && !completed; ++failAt)
        {
            completed = RunScenario(control, failAt, false);
            if (!completed)
                ++transient;
        }
        Expect(completed, "the scenario allocates a bounded number of times");
        Expect(transient > 20u, "the scenario allocates, so failures were injected");
        /* Память кончилась насовсем: конечные точки живут дальше и всё отдают. */
        for (uint32_t failAt = 1u; failAt <= transient; failAt += 1u + failAt / 8u)
            (void)RunScenario(control, failAt, true);
    }
    LaiueTestRuntimeWrite("net failure: passed\n");
    LAIUE_TEST_SUCCESS();
}
