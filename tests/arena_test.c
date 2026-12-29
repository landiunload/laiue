#include "arena/arena.h"
#include "test_runtime.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

static void Check(bool condition, const char *message)
{
    if (!condition)
    {
        LaiueTestRuntimeWrite(message);
        LaiueTestRuntimeExit(1);
    }
}

#define CHECK(expr) Check((expr), "Arena line " LAIUE_TEST_STRINGIFY(__LINE__) ": " #expr "\n")

static void Failures(void)
{
    struct Storage
    {
        unsigned char before[16];
        LaiueArenaV1 arena;
        unsigned char after[32];
    } storage;
    LaiueArenaV1 *a = &storage.arena;
    unsigned char *base = (unsigned char *)&storage + offsetof(struct Storage, arena);
    unsigned char saved[sizeof(storage.after)];
    memset(storage.after, 0x5a, sizeof(storage.after));
    memcpy(saved, storage.after, sizeof(saved));
    CHECK(LaiueArenaInit(a, storage.after, sizeof(storage.after)));
    CHECK(LaiueArenaTake(a, 7u, 1u, 1u) == storage.after);
    CHECK(LaiueArenaRewind(a, 3u));

    CHECK(!LaiueArenaInit(NULL, storage.after, 1u));
    CHECK(!LaiueArenaInit(a, NULL, 1u));
    CHECK(!LaiueArenaInit(a, storage.after, 0u));
    CHECK(!LaiueArenaInit(a, (void *)(UINTPTR_MAX - 3u), 8u));
    CHECK(!LaiueArenaInit(a, a, sizeof(*a)));
    CHECK(!LaiueArenaInit(a, base - 1u, 2u));
    CHECK(!LaiueArenaInit(a, base + sizeof(*a) - 1u, 2u));
    CHECK(!LaiueArenaRewind(NULL, 0u));
    CHECK(!LaiueArenaRewind(a, 4u));
    CHECK(!LaiueArenaRewind(a, SIZE_MAX));
    CHECK(!LaiueArenaTake(NULL, 1u, 1u, 1u));
    CHECK(!LaiueArenaTake(a, 0u, 1u, 1u));
    CHECK(!LaiueArenaTake(a, 1u, 0u, 1u));
    CHECK(!LaiueArenaTake(a, 1u, 1u, 0u));
    CHECK(!LaiueArenaTake(a, 1u, 1u, 3u));
    CHECK(!LaiueArenaTake(a, SIZE_MAX / 2u + 2u, 2u, 1u));
    CHECK(!LaiueArenaTake(a, SIZE_MAX, 1u, 1u));
    CHECK(a->data == storage.after && a->capacity == sizeof(storage.after));
    CHECK(a->used == 3u && a->highWater == 7u);
    CHECK(memcmp(saved, storage.after, sizeof(saved)) == 0);
}

static void Nested(void)
{
    unsigned char bytes[64];
    LaiueArenaV1 a;
    CHECK(LaiueArenaInit(&a, bytes, sizeof(bytes)));
    CHECK(LaiueArenaTake(&a, 3u, 2u, 1u) == bytes);
    memcpy(bytes, "outer", 6u);
    const size_t outer = a.used;
    unsigned char *middle = LaiueArenaTake(&a, 2u, 4u, 8u);
    CHECK(middle != NULL);
    memcpy(middle, "middle!", 8u);
    const size_t inner = a.used;
    CHECK(LaiueArenaTake(&a, 1u, sizeof(bytes) - inner, 1u) == bytes + inner);
    CHECK(!LaiueArenaTake(&a, 1u, 1u, 1u));
    CHECK(a.used == sizeof(bytes) && a.highWater == sizeof(bytes));
    CHECK(LaiueArenaRewind(&a, inner) && LaiueArenaRewind(&a, inner));
    CHECK(memcmp(middle, "middle!", 8u) == 0);
    CHECK(LaiueArenaRewind(&a, outer));
    CHECK(LaiueArenaTake(&a, 2u, 4u, 8u) == middle);
    CHECK(memcmp(bytes, "outer", 6u) == 0);
    CHECK(LaiueArenaRewind(&a, 0u) && a.used == 0u && a.highWater == sizeof(bytes));
    CHECK(LaiueArenaInit(&a, bytes, sizeof(bytes)) && a.used == 0u && a.highWater == 0u);
}

static void Alignment(void)
{
    unsigned char bytes[96];
    for (size_t shift = 0u; shift < 32u; ++shift)
        for (size_t alignment = 1u; alignment <= 64u; alignment *= 2u)
            for (size_t capacity = 1u; capacity <= 64u; ++capacity)
            {
                unsigned char *data = bytes + shift;
                LaiueArenaV1 a;
                CHECK(LaiueArenaInit(&a, data, capacity));
                CHECK(LaiueArenaTake(&a, 1u, 1u, 1u) == data);
                /* Find the first aligned byte without rounding the address. */
                size_t start = 1u;
                while (start < capacity && (uintptr_t)(data + start) % alignment != 0u)
                    ++start;
                const bool fits = start + 6u <= capacity;
                void *result = LaiueArenaTake(&a, 2u, 3u, alignment);
                CHECK(result == (fits ? data + start : NULL));
                CHECK(a.used == (fits ? start + 6u : 1u) && a.highWater == a.used);
            }
}

LAIUE_TEST_ENTRY(ArenaTestEntryPoint)
{
    Failures();
    Nested();
    Alignment();
    LAIUE_TEST_SUCCESS();
}
