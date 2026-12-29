#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Single owner. Keep the control block and storage alive and disjoint.
 * Treat fields as read-only after init. Save used to mark a scope. */
typedef struct LaiueArenaV1
{
    unsigned char *data;
    size_t capacity;
    size_t used;
    size_t highWater;
} LaiueArenaV1;

static inline bool LaiueArenaInit(LaiueArenaV1 *arena, void *memory, size_t capacity)
{
    const uintptr_t base = (uintptr_t)memory;
    const uintptr_t control = (uintptr_t)arena;
    if (!arena || !memory || !capacity || capacity > UINTPTR_MAX - base ||
        (control < base ? base - control < sizeof(*arena) : control - base < capacity))
        return false;
    arena->data = (unsigned char *)memory;
    arena->capacity = capacity;
    arena->used = 0u;
    arena->highWater = 0u;
    return true;
}

/* Return uninitialized storage aligned to a power of two. A failed
 * request leaves both the cursor and the high-water mark unchanged. */
static inline void *LaiueArenaTake(LaiueArenaV1 *arena, size_t count, size_t elementSize,
                                   size_t alignment)
{
    if (!arena || !arena->data || arena->used > arena->capacity || !alignment ||
        (alignment & (alignment - 1u)) || !count || !elementSize || count > SIZE_MAX / elementSize)
        return NULL;
    const size_t bytes = count * elementSize;
    const size_t available = arena->capacity - arena->used;
    const uintptr_t cursor = (uintptr_t)arena->data + arena->used;
    const size_t mask = alignment - 1u;
    const size_t padding = (alignment - (cursor & mask)) & mask;
    if (padding > available || bytes > available - padding)
        return NULL;
    const size_t start = arena->used + padding;
    arena->used = start + bytes;
    if (arena->used > arena->highWater)
        arena->highWater = arena->used;
    return arena->data + start;
}

/* Keep the prefix [0, used). No clearing or destructors. Offsets carry
 * no ownership information. Never reuse marks from a discarded scope. */
static inline bool LaiueArenaRewind(LaiueArenaV1 *arena, size_t used)
{
    if (!arena || !arena->data || used > arena->used)
        return false;
    arena->used = used;
    return true;
}
