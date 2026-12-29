/* Identical lifetimes and writes. The arena pays for a single backing
 * allocation per run. Both paths release all objects after each batch. */
#include "arena/arena.h"
#include "benchmark_csv.h"
#include "platform/system.h"

#include <string.h>

#define MAX_OBJECTS 128u

static uint32_t sizes[MAX_OBJECTS];
static unsigned char *objects[MAX_OBJECTS];

static uint64_t Run(uint32_t count, uint32_t iterations, LaiueArenaV1 *arena)
{
    uint64_t checksum = 0u;
    for (uint32_t batch = 0u; batch < iterations; ++batch)
    {
        for (uint32_t i = 0u; i < count; ++i)
        {
            objects[i] =
                arena ? LaiueArenaTake(arena, sizes[i], 1u, 8u) : PlatformAllocate(sizes[i], false);
            if (!objects[i])
                LaiueTestRuntimeExit(1);
            memset(objects[i], (int)((batch + i) & 255u), sizes[i]);
        }
        for (uint32_t i = count; i != 0u;)
        {
            --i;
            checksum += objects[i][sizes[i] - 1u];
            if (!arena)
                PlatformFree(objects[i]);
        }
        if (arena && !LaiueArenaRewind(arena, 0u))
            LaiueTestRuntimeExit(2);
    }
    return checksum;
}

static void Measure(const char *name, uint32_t count, uint32_t bytes, uint32_t iterations)
{
    uint32_t payload = 0u;
    uint32_t capacity = 0u;
    for (uint32_t i = 0u; i < count; ++i)
    {
        sizes[i] = bytes ? bytes : 1u + i * 73u % 257u;
        payload += sizes[i];
        capacity = ((capacity + 7u) & ~7u) + sizes[i];
    }
    for (uint32_t sample = 0u; sample < 2u; ++sample)
    {
        uint64_t elapsed[2], checksums[2];
        for (uint32_t pass = 0u; pass < 2u; ++pass)
        {
            const uint32_t pooled = pass ^ sample;
            const uint64_t start = PlatformMonotonicNanoseconds();
            LaiueArenaV1 arena;
            if (pooled && !LaiueArenaInit(&arena, PlatformAllocate(capacity, false), capacity))
                LaiueTestRuntimeExit(3);
            checksums[pooled] = Run(count, iterations, pooled ? &arena : NULL);
            if (pooled)
            {
                if (arena.highWater != capacity)
                    LaiueTestRuntimeExit(4);
                PlatformFree(arena.data);
            }
            elapsed[pooled] = PlatformMonotonicNanoseconds() - start;
        }
        if (checksums[0] != checksums[1] || !checksums[0])
            LaiueTestRuntimeExit(5);
        LaiueTestRuntimeWrite(name);
        BenchmarkColumn(sample);
        BenchmarkColumn(iterations);
        BenchmarkColumn(payload);
        BenchmarkColumn(capacity);
        BenchmarkColumn(elapsed[0]);
        BenchmarkColumn(elapsed[1]);
        BenchmarkColumn(checksums[0]);
        LaiueTestRuntimeWrite("\n");
    }
}

LAIUE_TEST_ENTRY(ArenaBenchmarkEntryPoint)
{
    LaiueTestRuntimeWrite("scenario,sample,batches,payload,high_water,heap_ns,arena_ns,checksum\n");
    Measure("single", 1u, 64u, 400000u);
    Measure("small", 64u, 48u, 10000u);
    Measure("mixed", MAX_OBJECTS, 0u, 5000u);
    Measure("pages", 8u, 4096u, 25000u);
    LAIUE_TEST_SUCCESS();
}
