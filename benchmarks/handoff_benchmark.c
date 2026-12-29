#include "benchmark_csv.h"
#include "channel/channel.h"
#include "platform/system.h"
#include "snapshot/snapshot.h"

#include <string.h>

#define CAPACITY 256u
#define TOTAL_BYTES (8u * 1024u * 1024u)
#define MAX_WIDTH 1024u

static unsigned char source[TOTAL_BYTES];
static unsigned char received[TOTAL_BYTES];
static unsigned char ring[CAPACITY * MAX_WIDTH];

typedef struct Run
{
    LaiueChannel *channel;
    PlatformMutex mutex;
    uint32_t head;
    uint32_t tail;
    uint32_t width;
    uint32_t batch;
    uint32_t count;
    volatile uint32_t ready;
    volatile uint32_t start;
} Run;

/* Same two ring copies and partial-batch semantics as channel. */
static uint32_t Locked(Run *run, bool write, unsigned char *data, uint32_t count)
{
    PlatformMutexLock(&run->mutex);
    const uint32_t used = run->tail - run->head;
    const uint32_t available = write ? CAPACITY - used : used;
    if (count > available)
        count = available;

    uint32_t *position = write ? &run->tail : &run->head;
    uint32_t left = count;
    while (left)
    {
        const uint32_t offset = *position & (CAPACITY - 1u);
        const uint32_t part = left < CAPACITY - offset ? left : CAPACITY - offset;
        unsigned char *slot = ring + offset * run->width;
        const size_t bytes = (size_t)part * run->width;
        if (write)
            memcpy(slot, data, bytes);
        else
            memcpy(data, slot, bytes);
        *position += part;
        data += bytes;
        left -= part;
    }
    PlatformMutexUnlock(&run->mutex);
    return count;
}

static void Pump(Run *run, bool write)
{
    const uint64_t deadline = PlatformMonotonicMilliseconds() + 10000u;
    uint32_t spins = 0u;
    for (uint32_t i = 0; i < run->count;)
    {
        unsigned char *data = (write ? source : received) + i * run->width;
        const uint32_t count = run->batch < run->count - i ? run->batch : run->count - i;
        uint32_t done;
        if (!run->channel)
            done = Locked(run, write, data, count);
        else if (write)
            done = LaiueChannelWrite(run->channel, data, count);
        else
            done = LaiueChannelRead(run->channel, data, count);
        if (!done)
        {
            if (!(++spins & 1023u) && PlatformMonotonicMilliseconds() > deadline)
                LaiueTestRuntimeExit(1);
            PlatformCpuRelax();
        }
        i += done;
    }
}

static uint32_t Producer(void *context)
{
    Run *run = context;
    PlatformAtomicStoreU32Release(&run->ready, 1u);
    while (!PlatformAtomicLoadU32Acquire(&run->start))
        PlatformCpuRelax();
    Pump(run, true);
    return 0u;
}

static uint64_t Queue(uint32_t width, uint32_t batch, uint32_t count, bool module)
{
    Run run = {.width = width, .batch = batch, .count = count};
    if (module)
    {
        run.channel = LaiueChannelCreate(CAPACITY, width);
        if (!run.channel)
            LaiueTestRuntimeExit(1);
    }
    else if (!PlatformMutexInitialize(&run.mutex))
        LaiueTestRuntimeExit(1);

    const size_t bytes = (size_t)count * width;
    /* Touch both queues before timing, including newly allocated pages. */
    if (module)
    {
        if (LaiueChannelWrite(run.channel, source, CAPACITY) != CAPACITY ||
            LaiueChannelRead(run.channel, received, CAPACITY) != CAPACITY)
            LaiueTestRuntimeExit(1);
    }
    else
    {
        if (Locked(&run, true, source, CAPACITY) != CAPACITY ||
            Locked(&run, false, received, CAPACITY) != CAPACITY)
            LaiueTestRuntimeExit(1);
    }
    memset(received, 0, bytes);
    PlatformThread thread;
    if (!PlatformThreadStart(&thread, Producer, &run))
        LaiueTestRuntimeExit(1);
    while (!PlatformAtomicLoadU32Acquire(&run.ready))
        PlatformCpuRelax();
    const uint64_t start = PlatformMonotonicNanoseconds();
    PlatformAtomicStoreU32Release(&run.start, 1u);
    Pump(&run, false);
    const uint64_t elapsed = PlatformMonotonicNanoseconds() - start;
    PlatformThreadJoin(&thread);
    if (memcmp(received, source, bytes))
        LaiueTestRuntimeExit(1);
    if (module)
        LaiueChannelDestroy(run.channel);
    else
        PlatformMutexDestroy(&run.mutex);
    return elapsed;
}

/* Deterministic writer/reader ratios on one thread. The mutex reader takes
 * a private copy only on change so it can retain the result after unlocking.
 * A zero ratio polls the same already acquired state. */
static uint64_t Frames(uint32_t width, uint32_t batch, uint32_t count, bool module)
{
    PlatformMutex mutex;
    LaiueSnapshot *snapshot = NULL;
    if (module)
    {
        snapshot = LaiueSnapshotCreate(width);
        if (!snapshot)
            LaiueTestRuntimeExit(1);
    }
    else if (!PlatformMutexInitialize(&mutex))
        LaiueTestRuntimeExit(1);
    uint64_t start = 0u;
    uint32_t sequence = 0u;
    bool changed = false;
    for (uint32_t i = 0; i < count + 3u; ++i)
    {
        if (i == 3u)
            start = PlatformMonotonicNanoseconds();
        const uint32_t writes = i < 3u ? 1u : batch;
        for (uint32_t j = 0; j < writes; ++j)
        {
            if (!module)
                PlatformMutexLock(&mutex);
            unsigned char *dst = module ? LaiueSnapshotBeginWrite(snapshot) : source;
            if (!dst)
                LaiueTestRuntimeExit(1);
            ++sequence;
            memset(dst, (int)(sequence & 255u), width);
            if (module)
            {
                if (!LaiueSnapshotPublish(snapshot))
                    LaiueTestRuntimeExit(1);
            }
            else
            {
                changed = true;
                PlatformMutexUnlock(&mutex);
            }
        }
        const unsigned char *frame = received;
        uint32_t updated;
        if (module)
            frame = LaiueSnapshotRead(snapshot, &updated);
        else
        {
            PlatformMutexLock(&mutex);
            updated = changed;
            if (changed)
                memcpy(received, source, width);
            changed = false;
            PlatformMutexUnlock(&mutex);
        }
        if (!frame || updated != (writes ? 1u : 0u) || frame[0] != (uint8_t)sequence ||
            frame[width - 1u] != (uint8_t)sequence)
            LaiueTestRuntimeExit(1);
    }
    const uint64_t elapsed = PlatformMonotonicNanoseconds() - start;
    if (module)
        LaiueSnapshotDestroy(snapshot);
    else
        PlatformMutexDestroy(&mutex);
    return elapsed;
}

static void Measure(bool fifo, uint32_t width, uint32_t batch, uint32_t count)
{
    uint64_t totals[2] = {0};
    for (uint32_t pass = 0u; pass < 3u; ++pass)
    {
        for (uint32_t side = 0u; side < 2u; ++side)
        {
            const uint32_t module = (pass == 2u) ? 1u - side : side;
            const uint64_t ns = fifo ? Queue(width, batch, count, module != 0u)
                                     : Frames(width, batch, count, module != 0u);
            if (pass)
                totals[module] += ns;
        }
    }
    LaiueTestRuntimeWrite(fifo ? "fifo" : "latest");
    BenchmarkColumn(width);
    BenchmarkColumn(batch);
    BenchmarkColumn(2u * count);
    BenchmarkColumn(totals[0]);
    BenchmarkColumn(totals[1]);
    LaiueTestRuntimeWrite("\n");
}

LAIUE_TEST_ENTRY(HandoffBenchmarkEntryPoint)
{
    for (uint32_t i = 0u; i < TOTAL_BYTES; ++i)
        source[i] = (uint8_t)((i * 2654435761u) >> 24u);
    LaiueTestRuntimeWrite("scenario,width,batch,operations,mutex_ns,module_ns\n");
    const uint32_t widths[] = {8u, 64u, MAX_WIDTH};
    for (uint32_t i = 0u; i < sizeof(widths) / sizeof(*widths); ++i)
    {
        const uint32_t width = widths[i];
        const uint32_t count = width <= 64u ? 65536u : TOTAL_BYTES / width;
        Measure(true, width, 1u, count);
        Measure(true, width, 16u, count);
    }
    Measure(false, 64u, 0u, 524288u);
    for (uint32_t width = 64u; width <= 65536u; width *= 32u)
    {
        const uint32_t writes = width == 64u ? 131072u : (64u * 1024u * 1024u) / width;
        Measure(false, width, 1u, writes);
        Measure(false, width, 16u, writes / 16u);
    }
    LAIUE_TEST_SUCCESS();
}
