#include "world/world.h"
#include "numeric/infinite_coord.h"
#include "world/numeric_provider.h"
#include "platform/system.h"

#include <limits.h>
#include <string.h>

/* Тело чтения обязано инлайниться в WorldGetBlock: иначе каждый точечный
 * вызов платит лишний call/ret, а именно WorldGetBlock — самый горячий путь
 * физики и рейкаста. Это тот же эффект, из-за которого ранее отклоняли
 * правку WorldGetBlockState. */
#if defined(_MSC_VER)
#define WORLD_READ_INLINE __forceinline
#elif defined(__GNUC__) || defined(__clang__)
#define WORLD_READ_INLINE inline __attribute__((always_inline))
#else
#define WORLD_READ_INLINE inline
#endif

#define InfiniteCoordInit WorldNumericInit
#define InfiniteCoordDestroy WorldNumericDestroy
#define InfiniteCoordTryCopyAddInt64 WorldNumericTryCopyAddInt64
#define InfiniteCoordEqualsOffsets WorldNumericEqualsOffsets
#define InfiniteCoordSwap WorldNumericSwap
#define InfiniteCoordHashOffset WorldNumericHashOffset
#define InfiniteCoordFormatShortOffsetW WorldNumericFormatShortOffsetW

/* Разбор региона читает буфер сравнением с нулём. SSE2 входит в базовый набор
 * x64, AVX2 включается профилем сборки. Там, где векторного сравнения нет
 * (например, ARM64), остаётся переносимый 8-байтный цикл. */
#if defined(__AVX2__)
#include <immintrin.h>
#elif defined(__SSE2__) || (defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86)))
#include <emmintrin.h>
#endif

typedef struct LocalChunkCoordinate
{
    int64_t x;
    int64_t y;
    int64_t z;
} LocalChunkCoordinate;

typedef struct CoordinateFrame
{
    const LaiueNumericServiceV1* numeric;
    WorldAllocator allocator;
    InfiniteCoord chunkOrigin[3];
    uint32_t referenceCount;
} CoordinateFrame;

typedef struct GlobalChunkCoordinate
{
    uint64_t hash;
    CoordinateFrame* frame;
    LocalChunkCoordinate local;
} GlobalChunkCoordinate;

// 18 bits of block index followed by the application-owned material byte.
typedef uint32_t DeltaEntry;
#define DELTA_INDEX_BITS (CHUNK_SIZE_LOG2 * 3)
#define DELTA_INDEX_MASK ((1U << DELTA_INDEX_BITS) - 1U)

typedef struct Chunk
{
    uint32_t deltaCount;
    uint32_t deltaCapacity;
    DeltaEntry* deltas;
    WorldAllocator allocator;
} Chunk;

#define WORLD_INITIAL_CAPACITY 32U

struct World
{
    const LaiueNumericServiceV1* numeric;
    WorldAllocator allocator;
    PlatformRwLock tableLock;
    GlobalChunkCoordinate* keys;
    Chunk** chunks;
    bool* occupied;
    uint32_t count;
    uint32_t capacity;
    /* Ноль разрешает чтение базового слоя без tableLock. Счётчик
     * отражает только завершённые изменения, включая удаление последней
     * правки. Промежуточный ноль внутри пакета публиковать нельзя. */
    volatile uint32_t editedChunkCount;
    uint64_t revision;

    InfiniteCoord blockOrigin[3];
    InfiniteCoord chunkOrigin[3];
    CoordinateFrame* editFrame;
    WorldBaseProvider provider;
};

static WorldAllocator NormalizeAllocator(const WorldAllocator *allocator)
{
    if (allocator != NULL && allocator->allocate != NULL &&
        allocator->reallocate != NULL && allocator->free != NULL)
        return *allocator;
    return (WorldAllocator){0};
}

static bool WorldAllocatorIsComplete(const WorldAllocator *allocator)
{
    return allocator == NULL ||
           (allocator->allocate != NULL && allocator->reallocate != NULL &&
            allocator->free != NULL);
}

static void *WorldAllocateMemory(const WorldAllocator *allocator, size_t size, bool zero)
{
    void *memory = allocator != NULL && allocator->allocate != NULL
                       ? allocator->allocate(allocator->context, (uint64_t)size)
                       : PlatformAllocate(size, false);
    if (memory != NULL && zero)
        memset(memory, 0, size);
    return memory;
}

static void *WorldReallocateMemory(const WorldAllocator *allocator, void *memory,
                                   size_t size, bool zeroNewMemory)
{
    void *result = allocator != NULL && allocator->reallocate != NULL
                       ? allocator->reallocate(allocator->context, memory, (uint64_t)size)
                       : PlatformReallocate(memory, size, zeroNewMemory);
    if (result != NULL && zeroNewMemory && memory == NULL)
        memset(result, 0, size);
    return result;
}

static void WorldFreeMemory(const WorldAllocator *allocator, void *memory)
{
    if (memory == NULL)
        return;
    if (allocator != NULL && allocator->free != NULL)
        allocator->free(allocator->context, memory);
    else
        PlatformFree(memory);
}

static uint32_t PackLocalIndex(uint32_t x, uint32_t y, uint32_t z)
{
    return x * CHUNK_SIZE * CHUNK_SIZE + y * CHUNK_SIZE + z;
}

static DeltaEntry PackDelta(uint32_t localIndex, BlockType block)
{
    return (localIndex & DELTA_INDEX_MASK)
        | ((uint32_t)block << DELTA_INDEX_BITS);
}

static uint32_t DeltaLocalIndex(DeltaEntry entry)
{
    return entry & DELTA_INDEX_MASK;
}

static BlockType DeltaBlock(DeltaEntry entry)
{
    return (BlockType)(entry >> DELTA_INDEX_BITS);
}

static uint64_t HashRotateLeft64(uint64_t value, uint32_t amount)
{
    return (value << amount) | (value >> (64U - amount));
}

static uint64_t HashLocalChunkCoordinate(
    const World* world, LocalChunkCoordinate coordinate)
{
    uint64_t x = WorldNumericHashOffsetWithService(
        world->numeric, &world->chunkOrigin[0], coordinate.x);
    uint64_t y = WorldNumericHashOffsetWithService(
        world->numeric, &world->chunkOrigin[1], coordinate.y);
    uint64_t z = WorldNumericHashOffsetWithService(
        world->numeric, &world->chunkOrigin[2], coordinate.z);
    return x ^ HashRotateLeft64(y, 21U) ^ HashRotateLeft64(z, 42U);
}

static void CoordinateFrameRelease(CoordinateFrame* frame)
{
    if (frame == NULL || --frame->referenceCount != 0U)
    {
        return;
    }
    for (int32_t axis = 0; axis < 3; ++axis)
    {
        WorldNumericDestroyWithService(frame->numeric,
            &frame->chunkOrigin[axis]);
    }
    WorldFreeMemory(&frame->allocator, frame);
}

static CoordinateFrame* WorldGetEditFrame(World* world)
{
    if (world->editFrame != NULL)
    {
        return world->editFrame;
    }

    CoordinateFrame* frame =
        (CoordinateFrame *)WorldAllocateMemory(&world->allocator, sizeof(*frame), true);
    if (frame == NULL)
    {
        return NULL;
    }
    frame->referenceCount = 1U;
    frame->numeric = world->numeric;
    frame->allocator = world->allocator;
    for (int32_t axis = 0; axis < 3; ++axis)
    {
        WorldNumericInitWithService(frame->numeric, &frame->chunkOrigin[axis]);
        if (!WorldNumericTryCopyAddInt64WithService(
                frame->numeric,
                &frame->chunkOrigin[axis], &world->chunkOrigin[axis], 0))
        {
            CoordinateFrameRelease(frame);
            return NULL;
        }
    }
    world->editFrame = frame;
    return frame;
}

static bool GlobalChunkCoordinateMatchesLocal(
    const GlobalChunkCoordinate* global, const World* world,
    LocalChunkCoordinate local)
{
    if (global->frame == world->editFrame)
    {
        return global->local.x == local.x
            && global->local.y == local.y
            && global->local.z == local.z;
    }
    return WorldNumericEqualsOffsetsWithService(world->numeric,
            &global->frame->chunkOrigin[0], global->local.x,
            &world->chunkOrigin[0], local.x)
        && WorldNumericEqualsOffsetsWithService(world->numeric,
            &global->frame->chunkOrigin[1], global->local.y,
            &world->chunkOrigin[1], local.y)
        && WorldNumericEqualsOffsetsWithService(world->numeric,
            &global->frame->chunkOrigin[2], global->local.z,
            &world->chunkOrigin[2], local.z);
}

static void GlobalChunkCoordinateDestroy(GlobalChunkCoordinate* coordinate)
{
    CoordinateFrameRelease(coordinate->frame);
    coordinate->frame = NULL;
    coordinate->hash = 0U;
}

static bool GlobalChunkCoordinateTryCreateHashed(
    GlobalChunkCoordinate* out, World* world, LocalChunkCoordinate local,
    uint64_t hash)
{
    CoordinateFrame* frame = WorldGetEditFrame(world);
    if (frame == NULL || frame->referenceCount == UINT32_MAX)
    {
        return false;
    }
    ++frame->referenceCount;
    out->hash = hash;
    out->frame = frame;
    out->local = local;
    return true;
}

static bool GlobalChunkCoordinateTryCreate(
    GlobalChunkCoordinate* out, World* world, LocalChunkCoordinate local)
{
    return GlobalChunkCoordinateTryCreateHashed(out, world, local,
        HashLocalChunkCoordinate(world, local));
}

static void ChunkDestroy(Chunk* chunk)
{
    if (chunk == NULL)
    {
        return;
    }
    WorldFreeMemory(&chunk->allocator, chunk->deltas);
    WorldFreeMemory(&chunk->allocator, chunk);
}

static bool WorldGrow(World* world)
{
    if (world->capacity > UINT32_MAX / 2U)
    {
        return false;
    }
    uint32_t newCapacity = world->capacity * 2U;
    GlobalChunkCoordinate* newKeys = (GlobalChunkCoordinate *)WorldAllocateMemory(
        &world->allocator, (size_t)newCapacity * sizeof(*newKeys), true);
    Chunk** newChunks = (Chunk **)WorldAllocateMemory(
        &world->allocator, (size_t)newCapacity * sizeof(*newChunks), true);
    bool* newOccupied = (bool *)WorldAllocateMemory(
        &world->allocator, (size_t)newCapacity * sizeof(*newOccupied), true);
    if (newKeys == NULL || newChunks == NULL || newOccupied == NULL)
    {
        WorldFreeMemory(&world->allocator, newKeys);
        WorldFreeMemory(&world->allocator, (void *)newChunks);
        WorldFreeMemory(&world->allocator, newOccupied);
        return false;
    }

    for (uint32_t index = 0; index < world->capacity; ++index)
    {
        if (!world->occupied[index])
        {
            continue;
        }
        uint32_t slot = (uint32_t)(world->keys[index].hash
            ^ (world->keys[index].hash >> 32U)) & (newCapacity - 1U);
        while (newOccupied[slot])
        {
            slot = (slot + 1U) & (newCapacity - 1U);
        }
        newKeys[slot] = world->keys[index];
        newChunks[slot] = world->chunks[index];
        newOccupied[slot] = true;
    }

    WorldFreeMemory(&world->allocator, world->keys);
    WorldFreeMemory(&world->allocator, (void *)world->chunks);
    WorldFreeMemory(&world->allocator, world->occupied);
    world->keys = newKeys;
    world->chunks = newChunks;
    world->occupied = newOccupied;
    world->capacity = newCapacity;
    return true;
}

/* Хешированный поиск: вызывает сторона, которая уже посчитала хеш (например,
 * путь правки, где тот же хеш нужен и для вставки нового чанка). */
static Chunk** WorldFindEntryHashed(
    World* world, LocalChunkCoordinate key, uint64_t hash)
{
    uint32_t mask = world->capacity - 1U;
    uint32_t index = (uint32_t)(hash ^ (hash >> 32U)) & mask;
    for (uint32_t probe = 0; probe < world->capacity; ++probe)
    {
        if (!world->occupied[index])
        {
            return NULL;
        }
        if (world->keys[index].hash == hash
            && GlobalChunkCoordinateMatchesLocal(
                &world->keys[index], world, key))
        {
            return &world->chunks[index];
        }
        index = (index + 1U) & mask;
    }
    return NULL;
}

static Chunk** WorldFindEntry(World* world, LocalChunkCoordinate key)
{
    if (world->count == 0U)
    {
        return NULL;
    }
    return WorldFindEntryHashed(
        world, key, HashLocalChunkCoordinate(world, key));
}

/* Публикует факт появления чанка с правкой. Вызывается под исключительным
 * захватом; release-запись гарантирует, что читатель, увидевший ненулевой
 * счётчик, пойдёт медленным путём и увидит сам чанк. */
static void WorldPublishEditedChunkCount(World* world)
{
    PlatformAtomicStoreU32Release(&world->editedChunkCount, world->count);
}

/* Вставляет новый чанк, о котором вызывающий уже знает, что его нет. Поиск
 * не повторяется, а хеш координаты приходит готовым: путь правки посчитал
 * его для поиска и переиспользует для ключа. */
static Chunk* WorldInsertChunk(
    World* world, LocalChunkCoordinate coordinate, uint64_t hash)
{
    if (world->count * 2U >= world->capacity && !WorldGrow(world))
    {
        return NULL;
    }

    GlobalChunkCoordinate key;
    if (!GlobalChunkCoordinateTryCreateHashed(
            &key, world, coordinate, hash))
    {
        return NULL;
    }
    Chunk* chunk =
        (Chunk *)WorldAllocateMemory(&world->allocator, sizeof(*chunk), true);
    if (chunk == NULL)
    {
        GlobalChunkCoordinateDestroy(&key);
        return NULL;
    }
    chunk->allocator = world->allocator;

    uint32_t mask = world->capacity - 1U;
    uint32_t slot = (uint32_t)(hash ^ (hash >> 32U)) & mask;
    while (world->occupied[slot])
    {
        slot = (slot + 1U) & mask;
    }
    world->keys[slot] = key;
    world->chunks[slot] = chunk;
    world->occupied[slot] = true;
    ++world->count;
    WorldPublishEditedChunkCount(world);
    return chunk;
}

/* Убирает запись таблицы целиком, когда у чанка не осталось ни одной правки.
 * Без этого откат блока до базового значения оставлял бы в таблице пустой
 * чанк с буфером дельт на всю прежнюю пиковую ёмкость — навсегда, хотя
 * помнить там уже нечего. Удаление идёт сдвигом кластера (как EraseEntry в
 * стриминге), чтобы не заводить надгробий и не ломать чужие цепочки
 * пробирования. Вызывается под исключительным захватом. */
static void WorldEraseChunkAt(World* world, uint32_t index)
{
    ChunkDestroy(world->chunks[index]);
    GlobalChunkCoordinateDestroy(&world->keys[index]);

    const uint32_t mask = world->capacity - 1U;
    uint32_t hole = index;
    for (uint32_t scan = hole;;)
    {
        scan = (scan + 1U) & mask;
        if (!world->occupied[scan])
        {
            break;
        }

        const uint32_t home = (uint32_t)(world->keys[scan].hash
            ^ (world->keys[scan].hash >> 32U)) & mask;
        const uint32_t homeToHole = (hole - home) & mask;
        const uint32_t homeToScan = (scan - home) & mask;
        if (homeToHole <= homeToScan)
        {
            world->keys[hole] = world->keys[scan];
            world->chunks[hole] = world->chunks[scan];
            world->occupied[hole] = true;
            hole = scan;
        }
    }

    world->occupied[hole] = false;

    /* Копии ключей в освобождённых слотах — не отдельные ссылки на frame
     * (referenceCount не увеличивался при сдвиге), поэтому их не трогаем. */
    --world->count;
}

static uint32_t ChunkDeltaLowerBound(
    const Chunk* chunk, uint32_t localIndex)
{
    uint32_t low = 0U;
    uint32_t high = chunk->deltaCount;
    while (low < high)
    {
        uint32_t middle = low + (high - low) / 2U;
        if (DeltaLocalIndex(chunk->deltas[middle]) < localIndex)
        {
            low = middle + 1U;
        }
        else
        {
            high = middle;
        }
    }
    return low;
}

static bool ChunkGetDelta(
    const Chunk* chunk, uint32_t localIndex, BlockType* outBlock)
{
    uint32_t position = ChunkDeltaLowerBound(chunk, localIndex);
    if (position >= chunk->deltaCount
        || DeltaLocalIndex(chunk->deltas[position]) != localIndex)
    {
        return false;
    }
    *outBlock = DeltaBlock(chunk->deltas[position]);
    return true;
}

/* Сдвиг хвоста дельт на одну позицию вправо: [position, count) переезжает в
 * [position+1, count+1). Это горячая точка одиночной правки: на заселённом
 * чанке хвост — тысячи записей, и поэлементный цикл копирует одну запись за
 * итерацию. Копия идёт блоками от конца к началу: следующее чтение лежит
 * строго ниже уже записанного, поэтому перекрытие в одну запись безопасно.
 * Векторные ветки — тот же приём, что и в ClassifyRegion; там, где векторов
 * нет (например, ARM64), остаётся прежний переносимый цикл. */
static void ChunkShiftRight(
    DeltaEntry* deltas, uint32_t position, uint32_t count)
{
    uint32_t index = count;
#if defined(__AVX2__)
    while (index >= position + 8U)
    {
        __m256i tail = _mm256_loadu_si256(
            (const __m256i*)(const void*)(deltas + index - 8U));
        _mm256_storeu_si256((__m256i*)(void*)(deltas + index - 7U), tail);
        index -= 8U;
    }
#elif defined(__SSE2__) || (defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86)))
    while (index >= position + 4U)
    {
        __m128i tail = _mm_loadu_si128(
            (const __m128i*)(const void*)(deltas + index - 4U));
        _mm_storeu_si128((__m128i*)(void*)(deltas + index - 3U), tail);
        index -= 4U;
    }
#endif
    while (index > position)
    {
        deltas[index] = deltas[index - 1U];
        --index;
    }
}

/* Сдвиг хвоста на одну позицию влево: [position+1, count) переезжает в
 * [position, count-1). Идём от начала к концу: блок читается целиком до
 * записи, а следующий блок лежит выше уже записанного. */
static void ChunkShiftLeft(
    DeltaEntry* deltas, uint32_t position, uint32_t count)
{
    uint32_t index = position + 1U;
#if defined(__AVX2__)
    while (index + 8U <= count)
    {
        __m256i head = _mm256_loadu_si256(
            (const __m256i*)(const void*)(deltas + index));
        _mm256_storeu_si256((__m256i*)(void*)(deltas + index - 1U), head);
        index += 8U;
    }
#elif defined(__SSE2__) || (defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86)))
    while (index + 4U <= count)
    {
        __m128i head = _mm_loadu_si128(
            (const __m128i*)(const void*)(deltas + index));
        _mm_storeu_si128((__m128i*)(void*)(deltas + index - 1U), head);
        index += 4U;
    }
#endif
    while (index < count)
    {
        deltas[index - 1U] = deltas[index];
        ++index;
    }
}

static bool ChunkSetDelta(Chunk* chunk, uint32_t localIndex, BlockType block)
{
    uint32_t position = ChunkDeltaLowerBound(chunk, localIndex);
    if (position < chunk->deltaCount
        && DeltaLocalIndex(chunk->deltas[position]) == localIndex)
    {
        chunk->deltas[position] = PackDelta(localIndex, block);
        return true;
    }
    if (chunk->deltaCount == chunk->deltaCapacity)
    {
        uint32_t newCapacity = chunk->deltaCapacity < 4U
            ? 4U : chunk->deltaCapacity * 2U;
        if (newCapacity < chunk->deltaCapacity)
        {
            return false;
        }
        DeltaEntry* expanded = chunk->deltas == NULL
            ? (DeltaEntry *)WorldAllocateMemory(&chunk->allocator,
                (size_t)newCapacity * sizeof(*expanded), false)
            : (DeltaEntry *)WorldReallocateMemory(&chunk->allocator, chunk->deltas,
                (size_t)newCapacity * sizeof(*expanded), false);
        if (expanded == NULL)
        {
            return false;
        }
        chunk->deltas = expanded;
        chunk->deltaCapacity = newCapacity;
    }
    /* Сдвиг хвоста — единственная стоимость вставки на заселённом чанке,
     * поэтому копируется блоками, а не по одной записи. Порядок и
     * содержимое массива те же. */
    ChunkShiftRight(chunk->deltas, position, chunk->deltaCount);
    chunk->deltas[position] = PackDelta(localIndex, block);
    ++chunk->deltaCount;
    return true;
}

static BlockType WorldBaseBlock(
    const World* world, int64_t x, int64_t y, int64_t z)
{
    return world->provider.getBlock == NULL
        ? BLOCK_AIR
        : world->provider.getBlock(world->provider.context, x, y, z);
}

static uint64_t SaturatingAddRevision(uint64_t value, uint32_t amount)
{
    uint64_t remaining = UINT64_MAX - value;
    return remaining < (uint64_t)amount
        ? UINT64_MAX : value + (uint64_t)amount;
}

World* WorldCreate(const WorldBaseProvider* provider)
{
    return WorldCreateWithNumericService(provider, WorldGetNumericService());
}

World* WorldCreateWithNumericService(const WorldBaseProvider* provider,
    const LaiueNumericServiceV1* numeric)
{
    return WorldCreateWithNumericServiceAndAllocator(provider, numeric, NULL);
}

World* WorldCreateWithNumericServiceAndAllocator(const WorldBaseProvider* provider,
    const LaiueNumericServiceV1* numeric, const WorldAllocator* allocator)
{
    /* Do not mix a user heap with the platform heap on later growth paths. */
    if (!WorldAllocatorIsComplete(allocator))
    {
        return NULL;
    }
    if (provider != NULL && provider->getBlock == NULL)
    {
        return NULL;
    }
    WorldAllocator resolvedAllocator = NormalizeAllocator(allocator);
    World* world = (World *)WorldAllocateMemory(&resolvedAllocator, sizeof(*world), true);
    if (world == NULL)
    {
        return NULL;
    }
    if (!PlatformRwLockInitialize(&world->tableLock))
    {
        WorldFreeMemory(&resolvedAllocator, world);
        return NULL;
    }
    world->numeric = numeric;
    world->allocator = resolvedAllocator;
    for (int32_t axis = 0; axis < 3; ++axis)
    {
        WorldNumericInitWithService(world->numeric, &world->blockOrigin[axis]);
        WorldNumericInitWithService(world->numeric, &world->chunkOrigin[axis]);
    }

    world->capacity = WORLD_INITIAL_CAPACITY;
    world->keys = (GlobalChunkCoordinate *)WorldAllocateMemory(
        &world->allocator, (size_t)world->capacity * sizeof(*world->keys), true);
    world->chunks = (Chunk **)WorldAllocateMemory(
        &world->allocator, (size_t)world->capacity * sizeof(*world->chunks), true);
    world->occupied = (bool *)WorldAllocateMemory(
        &world->allocator, (size_t)world->capacity * sizeof(*world->occupied), true);
    if (world->keys == NULL || world->chunks == NULL
        || world->occupied == NULL)
    {
        WorldDestroy(world);
        return NULL;
    }
    if (provider != NULL)
    {
        world->provider = *provider;
    }
    return world;
}

void WorldDestroy(World* world)
{
    if (world == NULL)
    {
        return;
    }
    if (world->occupied != NULL)
    {
        for (uint32_t index = 0; index < world->capacity; ++index)
        {
            if (!world->occupied[index])
            {
                continue;
            }
            GlobalChunkCoordinateDestroy(&world->keys[index]);
            if (world->chunks != NULL)
            {
                ChunkDestroy(world->chunks[index]);
            }
        }
    }
    CoordinateFrameRelease(world->editFrame);
    for (int32_t axis = 0; axis < 3; ++axis)
    {
        WorldNumericDestroyWithService(world->numeric,
            &world->blockOrigin[axis]);
        WorldNumericDestroyWithService(world->numeric,
            &world->chunkOrigin[axis]);
    }
    WorldFreeMemory(&world->allocator, world->keys);
    WorldFreeMemory(&world->allocator, (void *)world->chunks);
    WorldFreeMemory(&world->allocator, world->occupied);
    PlatformRwLockDestroy(&world->tableLock);
    WorldFreeMemory(&world->allocator, world);
}

bool WorldRebase(World* world,
    int64_t blockShiftX, int64_t blockShiftY, int64_t blockShiftZ)
{
    if (world == NULL)
    {
        return false;
    }
    int64_t shifts[3] = { blockShiftX, blockShiftY, blockShiftZ };
    InfiniteCoord newBlockOrigin[3];
    InfiniteCoord newChunkOrigin[3];
    for (int32_t axis = 0; axis < 3; ++axis)
    {
        WorldNumericInitWithService(world->numeric, &newBlockOrigin[axis]);
        WorldNumericInitWithService(world->numeric, &newChunkOrigin[axis]);
    }

    bool prepared = true;
    for (int32_t axis = 0; axis < 3 && prepared; ++axis)
    {
        prepared = shifts[axis] % CHUNK_SIZE == 0
            && WorldNumericTryCopyAddInt64WithService(
                world->numeric,
                &newBlockOrigin[axis], &world->blockOrigin[axis],
                shifts[axis])
            && WorldNumericTryCopyAddInt64WithService(
                world->numeric,
                &newChunkOrigin[axis], &world->chunkOrigin[axis],
                shifts[axis] / CHUNK_SIZE);
    }
    if (!prepared)
    {
        for (int32_t axis = 0; axis < 3; ++axis)
        {
            WorldNumericDestroyWithService(world->numeric,
                &newBlockOrigin[axis]);
            WorldNumericDestroyWithService(world->numeric,
                &newChunkOrigin[axis]);
        }
        return false;
    }

    PlatformRwLockAcquireExclusive(&world->tableLock);
    bool providerAccepted = world->provider.rebase == NULL
        || world->provider.rebase(world->provider.context,
            blockShiftX, blockShiftY, blockShiftZ);
    if (providerAccepted)
    {
        for (int32_t axis = 0; axis < 3; ++axis)
        {
            WorldNumericSwapWithService(world->numeric,
                &world->blockOrigin[axis], &newBlockOrigin[axis]);
            WorldNumericSwapWithService(world->numeric,
                &world->chunkOrigin[axis], &newChunkOrigin[axis]);
        }
        CoordinateFrameRelease(world->editFrame);
        world->editFrame = NULL;
    }
    PlatformRwLockReleaseExclusive(&world->tableLock);

    for (int32_t axis = 0; axis < 3; ++axis)
    {
        WorldNumericDestroyWithService(world->numeric,
            &newBlockOrigin[axis]);
        WorldNumericDestroyWithService(world->numeric,
            &newChunkOrigin[axis]);
    }
    return providerAccepted;
}

void WorldFormatAbsoluteBlockCoordinate(World* world,
    int32_t axis, int64_t localBlock, wchar_t* outText, uint32_t capacity)
{
    if (capacity == 0U)
    {
        return;
    }
    if (world == NULL || outText == NULL || axis < 0 || axis >= 3)
    {
        if (outText != NULL)
        {
            outText[0] = L'\0';
        }
        return;
    }
    PlatformRwLockAcquireShared(&world->tableLock);
    WorldNumericFormatShortOffsetWWithService(world->numeric,
        &world->blockOrigin[axis], localBlock, outText, capacity);
    PlatformRwLockReleaseShared(&world->tableLock);
}

static WORLD_READ_INLINE bool WorldGetBlockStateImpl(World* world, int64_t x,
    int64_t y, int64_t z, BlockType* outBlock, bool* outExplicit)
{
    if (world == NULL || outBlock == NULL || outExplicit == NULL)
        return false;
    *outBlock = BLOCK_AIR;
    *outExplicit = false;
    /* Пока в таблице нет ни одного чанка, правок нет по определению, и
     * ответ даёт только провайдер. Тогда не нужны ни блокировка, ни
     * координаты, ни поиск в таблице: именно этот случай и есть основной
     * для физики в мире без правок. */
    if (PlatformAtomicLoadU32Acquire(&world->editedChunkCount) == 0U)
    {
        *outBlock = WorldBaseBlock(world, x, y, z);
        return true;
    }
    LocalChunkCoordinate coordinate = {WorldChunkFromBlock(x), WorldChunkFromBlock(y),
                                       WorldChunkFromBlock(z)};
    uint32_t localIndex =
        PackLocalIndex(WorldLocalFromBlock(x), WorldLocalFromBlock(y), WorldLocalFromBlock(z));

    PlatformRwLockAcquireShared(&world->tableLock);
    Chunk** entry = WorldFindEntry(world, coordinate);
    BlockType block = BLOCK_AIR;
    bool overridden = entry != NULL
        && ChunkGetDelta(*entry, localIndex, &block);
    PlatformRwLockReleaseShared(&world->tableLock);
    *outExplicit = overridden;
    *outBlock = overridden ? block : WorldBaseBlock(world, x, y, z);
    return true;
}

bool WorldGetBlockState(World* world, int64_t x, int64_t y, int64_t z,
    BlockType* outBlock, bool* outExplicit)
{
    return WorldGetBlockStateImpl(world, x, y, z, outBlock, outExplicit);
}

BlockType WorldGetBlock(World* world, int64_t x, int64_t y, int64_t z)
{
    BlockType block = BLOCK_AIR;
    bool explicitEdit = false;
    (void)WorldGetBlockStateImpl(world, x, y, z, &block, &explicitEdit);
    return block;
}

/* Пути записи ищут позицию дельты один раз и переиспользуют её для записи или
 * удаления. Это отдельные функции, а не общий вид с ChunkGetDelta: те
 * обслуживают путь чтения WorldGetBlockState и остаются без изменений.
 * Определения стоят в конце файла, чтобы не сдвигать горячий код чтения. */
static bool ChunkReadDeltaAt(const Chunk *chunk, uint32_t localIndex, uint32_t position,
                             BlockType *outBlock);
static bool ChunkFindDelta(
    const Chunk* chunk, uint32_t localIndex, uint32_t* outPosition,
    BlockType* outBlock);
static bool ChunkSetDeltaAt(Chunk* chunk, uint32_t position, bool found,
    uint32_t localIndex, BlockType block);
static void ChunkRemoveDeltaAt(Chunk* chunk, uint32_t position);

static bool WorldTrySetBlockInternal(World* world,
    int64_t x, int64_t y, int64_t z, BlockType block, bool preserveBase)
{
    if (world == NULL)
    {
        return false;
    }
    LocalChunkCoordinate coordinate = {WorldChunkFromBlock(x), WorldChunkFromBlock(y),
                                       WorldChunkFromBlock(z)};
    uint32_t localIndex =
        PackLocalIndex(WorldLocalFromBlock(x), WorldLocalFromBlock(y), WorldLocalFromBlock(z));
    BlockType base = WorldBaseBlock(world, x, y, z);

    PlatformRwLockAcquireExclusive(&world->tableLock);
    /* Preserve the empty-world no-op fast path: before hashing in this case
     * would add work to a write that cannot create or remove any delta. */
    if (world->count == 0U && block == base && !preserveBase)
    {
        PlatformRwLockReleaseExclusive(&world->tableLock);
        return true;
    }
    /* Хеш считается один раз: он нужен и поиску, и вставке нового чанка, а
     * прежде отсутствующий чанк искался повторно внутри
     * WorldGetOrCreateChunk. */
    uint64_t hash = HashLocalChunkCoordinate(world, coordinate);
    Chunk** entry = WorldFindEntryHashed(world, coordinate, hash);
    BlockType current = base;
    uint32_t deltaPosition = 0U;
    bool deltaFound = false;
    if (entry != NULL)
    {
        deltaFound = ChunkFindDelta(*entry, localIndex, &deltaPosition, &current);
    }
    /* Explicit writes must also record a value that matches this sparse
     * world's own base. A higher-level provider may overlay generated terrain
     * on top of this world, so explicit air over sparse air is still a real
     * deletion and must mask that generated block. */
    if (current == block && (deltaFound || !preserveBase))
    {
        PlatformRwLockReleaseExclusive(&world->tableLock);
        return true;
    }

    bool succeeded;
    if (block == base && !preserveBase)
    {
        succeeded = deltaFound;
        if (succeeded)
        {
            ChunkRemoveDeltaAt(*entry, deltaPosition);
            if ((*entry)->deltaCount == 0U)
            {
                WorldEraseChunkAt(world, (uint32_t)(entry - world->chunks));
                WorldPublishEditedChunkCount(world);
            }
        }
    }
    else if (entry != NULL)
    {
        succeeded = ChunkSetDeltaAt(
            *entry, deltaPosition, deltaFound, localIndex, block);
    }
    else
    {
        Chunk* chunk = WorldInsertChunk(world, coordinate, hash);
        succeeded = chunk != NULL
            && ChunkSetDelta(chunk, localIndex, block);
    }
    if (succeeded)
    {
        world->revision = SaturatingAddRevision(world->revision, 1U);
    }
    PlatformRwLockReleaseExclusive(&world->tableLock);
    return succeeded;
}

bool WorldTrySetBlock(World* world,
    int64_t x, int64_t y, int64_t z, BlockType block)
{
    return WorldTrySetBlockInternal(world, x, y, z, block, false);
}

bool WorldTrySetBlockExplicit(World* world,
    int64_t x, int64_t y, int64_t z, BlockType block)
{
    return WorldTrySetBlockInternal(world, x, y, z, block, true);
}

// Chunks keep the origin they were written against. Subtract origins in
// chunk units before converting to blocks, so a large shift can still cancel
// a local offset. Both local chunk indices fit in 58 signed bits.
static bool WorldProjectChunk(const World *world, const GlobalChunkCoordinate *key,
                              LocalChunkCoordinate *out)
{
    const int64_t local[] = {key->local.x, key->local.y, key->local.z};
    int64_t projected[3];
    for (uint32_t axis = 0; axis < 3U; ++axis)
    {
        int64_t difference;
        if (!world->numeric->trySubtractToInt64(&key->frame->chunkOrigin[axis],
                                                &world->chunkOrigin[axis], &difference) ||
            difference < INT64_MIN / CHUNK_SIZE - local[axis] ||
            difference > INT64_MAX / CHUNK_SIZE - local[axis])
        {
            return false;
        }
        projected[axis] = local[axis] + difference;
    }
    *out = (LocalChunkCoordinate){projected[0], projected[1], projected[2]};
    return true;
}

bool WorldEnumerateOverrides(World* world,
    int64_t minimumX, int64_t minimumY, int64_t minimumZ,
    int64_t maximumX, int64_t maximumY, int64_t maximumZ,
    WorldOverrideVisitor visitor, void* context)
{
    if (world == NULL || visitor == NULL || minimumX > maximumX ||
        minimumY > maximumY || minimumZ > maximumZ)
        return false;
    PlatformRwLockAcquireShared(&world->tableLock);
    for (uint32_t chunkIndex = 0u; chunkIndex < world->capacity; ++chunkIndex)
    {
        if (!world->occupied[chunkIndex])
            continue;
        const GlobalChunkCoordinate *key = &world->keys[chunkIndex];
        LocalChunkCoordinate coordinate = key->local;
        if (key->frame != world->editFrame)
        {
            const LaiueNumericServiceV1 *numeric = world->numeric;
            if (numeric == NULL ||
                numeric->structSize < offsetof(LaiueNumericServiceV1, trySubtractToInt64) +
                                          sizeof(numeric->trySubtractToInt64) ||
                numeric->trySubtractToInt64 == NULL)
            {
                PlatformRwLockReleaseShared(&world->tableLock);
                return false;
            }
            if (!WorldProjectChunk(world, key, &coordinate))
                continue;
        }
        const int64_t x0 = coordinate.x * CHUNK_SIZE;
        const int64_t y0 = coordinate.y * CHUNK_SIZE;
        const int64_t z0 = coordinate.z * CHUNK_SIZE;
        const Chunk *chunk = world->chunks[chunkIndex];
        // One delta costs only one bounds check. Skip whole chunks for longer lists.
        if (chunk->deltaCount > 1U &&
            (x0 > maximumX || x0 + (CHUNK_SIZE - 1) < minimumX || y0 > maximumY ||
             y0 + (CHUNK_SIZE - 1) < minimumY || z0 > maximumZ || z0 + (CHUNK_SIZE - 1) < minimumZ))
            continue;
        for (uint32_t deltaIndex = 0u; deltaIndex < chunk->deltaCount; ++deltaIndex)
        {
            const uint32_t localIndex = DeltaLocalIndex(chunk->deltas[deltaIndex]);
            int64_t x = x0 + localIndex / (CHUNK_SIZE * CHUNK_SIZE);
            int64_t y = y0 + (localIndex / CHUNK_SIZE) % CHUNK_SIZE;
            int64_t z = z0 + localIndex % CHUNK_SIZE;
            if (x < minimumX || x > maximumX || y < minimumY || y > maximumY ||
                z < minimumZ || z > maximumZ)
                continue;
            if (!visitor(context, x, y, z, DeltaBlock(chunk->deltas[deltaIndex])))
            {
                PlatformRwLockReleaseShared(&world->tableLock);
                return false;
            }
        }
    }
    PlatformRwLockReleaseShared(&world->tableLock);
    return true;
}

void WorldSetBlock(World* world,
    int64_t x, int64_t y, int64_t z, BlockType block)
{
    (void)WorldTrySetBlock(world, x, y, z, block);
}

typedef struct WorldBatchEdit
{
    struct WorldBatchEdit *next;
    DeltaEntry delta;
    uint32_t position;
    bool found;
    bool remove;
} WorldBatchEdit;

typedef struct WorldBatchChunk
{
    Chunk* existing;
    WorldBatchEdit *edits;
    DeltaEntry* stagedDeltas;
    GlobalChunkCoordinate newKey;
    Chunk* newChunk;
    uint32_t stagedCount;
    bool rebuild;
    bool unordered;
} WorldBatchChunk;

// В таблице достаточно индекса + 1. Координаты уже есть в мутациях
// и в ключах чанков. Ноль оставляем для пустого слота.
_Static_assert(WORLD_MAX_ATOMIC_BLOCK_MUTATIONS <= UINT16_MAX, "batch index overflow");

static uint64_t WorldBatchHash3(int64_t x, int64_t y, int64_t z)
{
    uint64_t hash = (uint64_t)x * UINT64_C(0x9E3779B97F4A7C15);
    hash ^= (uint64_t)y * UINT64_C(0xC2B2AE3D27D4EB4F);
    hash ^= (uint64_t)z * UINT64_C(0x165667B19E3779F9);
    hash ^= hash >> 29U;
    hash *= UINT64_C(0xBF58476D1CE4E5B9);
    hash ^= hash >> 32U;
    return hash;
}

static bool WorldBatchSameBlock(const int64_t *block, const int64_t *other)
{
    return block[0] == other[0] && block[1] == other[1] && block[2] == other[2];
}

static bool WorldBatchHasDuplicate(const WorldBlockMutation *mutations, uint32_t count,
                                   uint16_t *probes, uint32_t mask)
{
    for (uint32_t index = 0; index < count; ++index)
    {
        const int64_t *block = mutations[index].block;
        if (probes == NULL)
        {
            for (uint32_t previous = 0; previous < index; ++previous)
            {
                const int64_t *other = mutations[previous].block;
                if (WorldBatchSameBlock(block, other))
                {
                    return true;
                }
            }
            continue;
        }
        uint32_t slot = (uint32_t)WorldBatchHash3(block[0], block[1], block[2]) & mask;
        while (probes[slot] != 0U)
        {
            const int64_t *other = mutations[probes[slot] - 1U].block;
            if (WorldBatchSameBlock(block, other))
            {
                return true;
            }
            slot = (slot + 1U) & mask;
        }
        probes[slot] = (uint16_t)(index + 1U);
    }
    return false;
}

/* Порог, с которого пакет обслуживается хеш-таблицами. Ниже него прежний
 * линейный поиск дешевле: пара таблиц на несколько мутаций стоит дороже
 * самого пакета. */
#define WORLD_BATCH_HASH_MIN 64U

static bool LocalChunkCoordinateEqual(
    LocalChunkCoordinate left, LocalChunkCoordinate right)
{
    return left.x == right.x && left.y == right.y && left.z == right.z;
}

static uint32_t ChunkDeltaAdvance(const Chunk *chunk, uint32_t cursor, uint32_t target);

// Порядок убывания, как у списка после добавления правок слева направо.
// Сортируем только перемешанные правки со сдвигами. Глубина не больше
// log2(WORLD_MAX_ATOMIC_BLOCK_MUTATIONS), временный буфер не нужен.
static WorldBatchEdit *WorldBatchSort(WorldBatchEdit *list)
{
    if (list == NULL || list->next == NULL)
    {
        return list;
    }
    WorldBatchEdit *mid = list;
    for (WorldBatchEdit *fast = list->next; fast != NULL && fast->next != NULL;
         fast = fast->next->next)
    {
        mid = mid->next;
    }
    WorldBatchEdit *second = mid->next;
    mid->next = NULL;
    WorldBatchEdit *left = WorldBatchSort(list);
    WorldBatchEdit *right = WorldBatchSort(second);
    WorldBatchEdit *head = NULL;
    WorldBatchEdit **tail = &head;
    while (left != NULL && right != NULL)
    {
        WorldBatchEdit **next =
            DeltaLocalIndex(left->delta) > DeltaLocalIndex(right->delta) ? &left : &right;
        WorldBatchEdit *picked = *next;
        *next = picked->next;
        *tail = picked;
        tail = &picked->next;
    }
    *tail = left != NULL ? left : right;
    return head;
}

// Дубликаты исключены. Все позиции отсчитаны от исходного массива.
// Собираем результат с конца, копируя каждый нетронутый диапазон один раз.
static bool WorldBatchStage(World *world, WorldBatchChunk *batch)
{
    if (batch->unordered)
    {
        batch->edits = WorldBatchSort(batch->edits);
    }
    const Chunk *source = batch->existing;
    const WorldBatchEdit *edit = batch->edits;
    uint32_t end = source == NULL ? 0U : source->deltaCount;
    while (edit != NULL && edit->remove && edit->position + 1U == end)
    {
        end = edit->position;
        edit = edit->next;
    }
    // Для удаления хвоста достаточно опубликовать новую длину. Если
    // останется меньше половины буфера, всё же соберём компактную копию.
    if (edit == NULL && source != NULL && source->deltaCapacity <= end * 2U)
    {
        return true;
    }
    DeltaEntry *output =
        WorldAllocateMemory(&world->allocator, (size_t)batch->stagedCount * sizeof(*output), false);
    if (output == NULL)
    {
        return false;
    }
    uint32_t dest = batch->stagedCount;
    if (source == NULL)
    {
        for (; edit != NULL; edit = edit->next)
        {
            output[--dest] = edit->delta;
        }
        batch->stagedDeltas = output;
        return true;
    }
    for (; edit != NULL; edit = edit->next)
    {
        uint32_t after = edit->position + (edit->found ? 1U : 0U);
        if (end > after)
        {
            dest -= end - after;
            memcpy(output + dest, source->deltas + after, (size_t)(end - after) * sizeof(*output));
        }
        if (!edit->remove)
        {
            output[--dest] = edit->delta;
        }
        end = edit->position;
    }
    if (end != 0U)
    {
        memcpy(output, source->deltas, (size_t)end * sizeof(*output));
    }
    batch->stagedDeltas = output;
    return true;
}

bool WorldApplyBlockBatch(World* world,
    const WorldBlockMutation* mutations, uint32_t count)
{
    if (world == NULL || (count != 0U && mutations == NULL)
        || count > WORLD_MAX_ATOMIC_BLOCK_MUTATIONS)
    {
        return false;
    }
    if (count == 0U)
    {
        return true;
    }

    uint32_t tableCapacity = 0U;
    if (count >= WORLD_BATCH_HASH_MIN)
    {
        tableCapacity = 1U;
        while (tableCapacity < count * 2U)
        {
            tableCapacity <<= 1U;
        }
    }

    // Одно выделение у владельца мира. Мелкие пакеты обходятся без таблицы.
    size_t probeBytes = (size_t)tableCapacity * sizeof(uint16_t);
    WorldBatchChunk *chunks = WorldAllocateMemory(
        &world->allocator, (size_t)count * (sizeof(*chunks) + sizeof(WorldBatchEdit)) + probeBytes,
        false);
    if (chunks == NULL)
    {
        return false;
    }
    WorldBatchEdit *edits = (WorldBatchEdit *)(chunks + count);
    uint16_t *probes = NULL;
    uint32_t tableMask = 0U;
    if (tableCapacity != 0U)
    {
        probes = (uint16_t *)(edits + count);
        tableMask = tableCapacity - 1U;
        memset(probes, 0, probeBytes);
    }
    if (WorldBatchHasDuplicate(mutations, count, probes, tableMask))
    {
        WorldFreeMemory(&world->allocator, chunks);
        return false;
    }
    if (probes != NULL)
    {
        memset(probes, 0, probeBytes);
    }

    uint32_t chunkCount = 0U;
    uint32_t totalChanged = 0U;
    bool succeeded = true;

    PlatformRwLockAcquireExclusive(&world->tableLock);
    for (uint32_t index = 0; index < count && succeeded; ++index)
    {
        const WorldBlockMutation* mutation = &mutations[index];
        LocalChunkCoordinate coordinate = {
            WorldChunkFromBlock(mutation->block[0]),
            WorldChunkFromBlock(mutation->block[1]),
            WorldChunkFromBlock(mutation->block[2]),
        };
        WorldBatchChunk* batch = NULL;
        if (probes != NULL)
        {
            uint32_t slot =
                (uint32_t)WorldBatchHash3(coordinate.x, coordinate.y, coordinate.z) & tableMask;
            while (probes[slot] != 0U)
            {
                WorldBatchChunk *candidate = &chunks[probes[slot] - 1U];
                if (LocalChunkCoordinateEqual(candidate->newKey.local, coordinate))
                {
                    batch = candidate;
                    break;
                }
                slot = (slot + 1U) & tableMask;
            }
            if (batch == NULL)
            {
                probes[slot] = (uint16_t)(chunkCount + 1U);
            }
        }
        else
        {
            for (uint32_t candidate = 0U; candidate < chunkCount; ++candidate)
            {
                if (LocalChunkCoordinateEqual(chunks[candidate].newKey.local, coordinate))
                {
                    batch = &chunks[candidate];
                    break;
                }
            }
        }
        if (batch == NULL)
        {
            batch = &chunks[chunkCount++];
            *batch = (WorldBatchChunk){.newKey.local = coordinate};
            Chunk** entry = WorldFindEntry(world, coordinate);
            batch->existing = entry == NULL ? NULL : *entry;
            batch->stagedCount = batch->existing == NULL ? 0U : batch->existing->deltaCount;
        }

        uint32_t localIndex = PackLocalIndex(WorldLocalFromBlock(mutation->block[0]),
                                             WorldLocalFromBlock(mutation->block[1]),
                                             WorldLocalFromBlock(mutation->block[2]));
        // Координаты уникальны, поэтому для проверки достаточно исходного
        // чанка. Порядок обращений к провайдеру совпадает с порядком пакета.
        BlockType base = WorldBaseBlock(world,
            mutation->block[0], mutation->block[1], mutation->block[2]);
        uint32_t deltaPosition = 0U;
        BlockType current = base;
        bool deltaFound = false;
        if (batch->existing != NULL)
        {
            const WorldBatchEdit *prior = batch->edits;
            // После упорядоченной правки поиск продолжается с её позиции.
            deltaPosition =
                prior != NULL && !batch->unordered && localIndex > DeltaLocalIndex(prior->delta)
                    ? ChunkDeltaAdvance(batch->existing, prior->position + (prior->found ? 1U : 0U),
                                        localIndex)
                    : ChunkDeltaLowerBound(batch->existing, localIndex);
            deltaFound = ChunkReadDeltaAt(batch->existing, localIndex, deltaPosition, &current);
        }
        if (current != mutation->expected)
        {
            succeeded = false;
            break;
        }
        if (current == mutation->replacement)
        {
            continue;
        }
        WorldBatchEdit *edit = &edits[totalChanged++];
        edit->delta = PackDelta(localIndex, mutation->replacement);
        edit->position = deltaPosition;
        edit->found = deltaFound;
        edit->remove = mutation->replacement == base;
        edit->next = batch->edits;
        if (edit->next != NULL && localIndex < DeltaLocalIndex(edit->next->delta))
        {
            batch->unordered = true;
        }
        batch->edits = edit;
        if (!deltaFound)
        {
            ++batch->stagedCount;
            batch->rebuild = true;
        }
        else if (edit->remove)
        {
            --batch->stagedCount;
            batch->rebuild = true;
        }
    }

    uint32_t newChunkCount = 0U;
    for (uint32_t index = 0; index < chunkCount && succeeded; ++index)
    {
        WorldBatchChunk *batch = &chunks[index];
        if (batch->rebuild && batch->stagedCount != 0U)
        {
            succeeded = WorldBatchStage(world, batch);
            if (batch->existing == NULL)
            {
                ++newChunkCount;
            }
        }
    }
    while (succeeded
        && (world->count + newChunkCount) * 2U >= world->capacity)
    {
        succeeded = WorldGrow(world);
    }
    for (uint32_t index = 0; index < chunkCount && succeeded; ++index)
    {
        WorldBatchChunk* batch = &chunks[index];
        if (batch->existing != NULL || batch->stagedCount == 0U)
        {
            continue;
        }
        batch->newChunk = (Chunk *)WorldAllocateMemory(
            &world->allocator, sizeof(*batch->newChunk), true);
        if (batch->newChunk == NULL ||
            !GlobalChunkCoordinateTryCreate(&batch->newKey, world, batch->newKey.local))
        {
            succeeded = false;
            break;
        }
        batch->newChunk->allocator = world->allocator;
    }

    if (succeeded)
    {
        uint32_t previousCount = world->count;
        for (uint32_t index = 0; index < chunkCount; ++index)
        {
            WorldBatchChunk* batch = &chunks[index];
            if (!batch->rebuild)
            {
                // Все проверки и выделения завершены. Простые замены не
                // сдвигают соседей, поэтому копия массива не нужна.
                for (const WorldBatchEdit *edit = batch->edits; edit != NULL; edit = edit->next)
                {
                    batch->existing->deltas[edit->position] = edit->delta;
                }
                continue;
            }
            if (batch->existing != NULL)
            {
                if (batch->stagedCount == 0U)
                {
                    // Все правки чанка откачены: пустую запись убираем
                    // целиком, чтобы не держать ни буфер дельт, ни слот.
                    Chunk **slot = WorldFindEntry(world, batch->newKey.local);
                    if (slot != NULL)
                    {
                        WorldEraseChunkAt(world,
                            (uint32_t)(slot - world->chunks));
                    }
                    continue;
                }
                if (batch->stagedDeltas != NULL)
                {
                    WorldFreeMemory(&world->allocator, batch->existing->deltas);
                    batch->existing->deltas = batch->stagedDeltas;
                    batch->existing->deltaCapacity = batch->stagedCount;
                }
                batch->existing->deltaCount = batch->stagedCount;
                continue;
            }
            batch->newChunk->deltas = batch->stagedDeltas;
            batch->newChunk->deltaCount = batch->stagedCount;
            batch->newChunk->deltaCapacity = batch->stagedCount;
            uint32_t mask = world->capacity - 1U;
            uint32_t slot = (uint32_t)(batch->newKey.hash
                ^ (batch->newKey.hash >> 32U)) & mask;
            while (world->occupied[slot])
            {
                slot = (slot + 1U) & mask;
            }
            world->keys[slot] = batch->newKey;
            world->chunks[slot] = batch->newChunk;
            world->occupied[slot] = true;
            ++world->count;
        }
        world->revision = SaturatingAddRevision(world->revision, totalChanged);
        if (world->count != previousCount)
        {
            WorldPublishEditedChunkCount(world);
        }
    }
    else
    {
        // Счётчик ссылок общей системы координат защищён tableLock.
        // При успехе все подготовленные ресурсы уже принадлежат миру.
        for (uint32_t index = 0; index < chunkCount; ++index)
        {
            GlobalChunkCoordinateDestroy(&chunks[index].newKey);
            WorldFreeMemory(&world->allocator, chunks[index].newChunk);
            WorldFreeMemory(&world->allocator, chunks[index].stagedDeltas);
        }
    }
    PlatformRwLockReleaseExclusive(&world->tableLock);
    WorldFreeMemory(&world->allocator, chunks);
    return succeeded;
}

uint64_t WorldGetRevision(World* world)
{
    if (world == NULL)
    {
        return 0U;
    }
    PlatformRwLockAcquireShared(&world->tableLock);
    uint64_t revision = world->revision;
    PlatformRwLockReleaseShared(&world->tableLock);
    return revision;
}

static bool RegionValid(int64_t minBlockX, int64_t minBlockY,
    int64_t minBlockZ, int32_t sizeX, int32_t sizeY, int32_t sizeZ,
    size_t* outCellCount)
{
    if (sizeX <= 0 || sizeY <= 0 || sizeZ <= 0
        || minBlockX > INT64_MAX - ((int64_t)sizeX - 1)
        || minBlockY > INT64_MAX - ((int64_t)sizeY - 1)
        || minBlockZ > INT64_MAX - ((int64_t)sizeZ - 1))
    {
        return false;
    }
    size_t cells = (size_t)sizeX;
    if (cells > SIZE_MAX / (size_t)sizeY)
    {
        return false;
    }
    cells *= (size_t)sizeY;
    if (cells > SIZE_MAX / (size_t)sizeZ)
    {
        return false;
    }
    *outCellCount = cells * (size_t)sizeZ;
    return true;
}

static size_t RegionIndex(int64_t x, int64_t y, int64_t z,
    int64_t minX, int64_t minY, int64_t minZ,
    int32_t sizeX, int32_t sizeZ)
{
    return (((size_t)(y - minY) * (size_t)sizeX)
        + (size_t)(x - minX)) * (size_t)sizeZ
        + (size_t)(z - minZ);
}

/* Разбор региона ищет в буфере пустые и непустые ячейки. Смешанный регион
 * находит оба признака почти сразу и выходит, а вот однородный обязан
 * прочитать всё: именно он и стоит дорого, потому что чанк без единого блока
 * над поверхностью — самый частый в мире. Поэтому сравнение с нулём идёт
 * векторами по 32 (AVX2) или 16 (SSE2) байт, и только хвост — словом.
 * BLOCK_AIR равен нулю, поэтому «есть непустая ячейка» — это ненулевой
 * вектор, а «есть пустая» — ненулевая маска совпадений с нулём. Там, где
 * векторов нет (например, ARM64), остаётся прежний приём поиска нулевого
 * байта в 8-байтном слове. */
#if !(defined(__AVX2__) || defined(__SSE2__) || (defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))))
static inline bool WordHasZeroByte(uint64_t word)
{
    return ((word - UINT64_C(0x0101010101010101))
        & ~word & UINT64_C(0x8080808080808080)) != 0;
}
#endif

static WorldRegionContents ClassifyRegion(const BlockType* blocks, size_t cellCount)
{
    bool anyAir = false;
    bool anySolid = false;
    size_t index = 0;

#if defined(__AVX2__)
    const __m256i airVector = _mm256_setzero_si256();
    /* Маски совпадений с нулём копятся по четыре вектора сразу. «Есть пустая
     * ячейка» — это ненулевая дизъюнкция масок, «есть непустая» — не все
     * единицы в их конъюнкции. Ветка выхода на смешанном регионе остаётся
     * одна на 128 байт вместо одной на 32, а разбор упирается в число
     * инструкций на байт: SSE2 и AVX2 удешевили его вдвое каждый, и этот шаг
     * продолжает тот же ряд. Ответ тот же: смешанный регион по-прежнему
     * выходит сразу, однородный обязан прочитать всё. */
    uint32_t airAny = 0U;
    uint32_t airAll = 0xFFFFFFFFU;
    for (; index + 128U <= cellCount; index += 128U)
    {
        __m256i voxels0 = _mm256_loadu_si256(
            (const __m256i*)(const void*)(blocks + index));
        __m256i voxels1 = _mm256_loadu_si256(
            (const __m256i*)(const void*)(blocks + index + 32U));
        __m256i voxels2 = _mm256_loadu_si256(
            (const __m256i*)(const void*)(blocks + index + 64U));
        __m256i voxels3 = _mm256_loadu_si256(
            (const __m256i*)(const void*)(blocks + index + 96U));
        uint32_t bits0 = (uint32_t)_mm256_movemask_epi8(
            _mm256_cmpeq_epi8(voxels0, airVector));
        uint32_t bits1 = (uint32_t)_mm256_movemask_epi8(
            _mm256_cmpeq_epi8(voxels1, airVector));
        uint32_t bits2 = (uint32_t)_mm256_movemask_epi8(
            _mm256_cmpeq_epi8(voxels2, airVector));
        uint32_t bits3 = (uint32_t)_mm256_movemask_epi8(
            _mm256_cmpeq_epi8(voxels3, airVector));
        airAny |= bits0 | bits1 | bits2 | bits3;
        airAll &= bits0 & bits1 & bits2 & bits3;
        if (airAny != 0U && airAll != 0xFFFFFFFFU)
        {
            return WORLD_REGION_MIXED;
        }
    }
    for (; index + 32U <= cellCount; index += 32U)
    {
        __m256i voxels = _mm256_loadu_si256(
            (const __m256i*)(const void*)(blocks + index));
        uint32_t airBits = (uint32_t)_mm256_movemask_epi8(
            _mm256_cmpeq_epi8(voxels, airVector));
        airAny |= airBits;
        airAll &= airBits;
        if (airAny != 0U && airAll != 0xFFFFFFFFU)
        {
            return WORLD_REGION_MIXED;
        }
    }
    anyAir = airAny != 0U;
    anySolid = airAll != 0xFFFFFFFFU;
#elif defined(__SSE2__) || (defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86)))
    const __m128i airVector = _mm_setzero_si128();
    for (; index + 16U <= cellCount; index += 16U)
    {
        __m128i voxels = _mm_loadu_si128(
            (const __m128i*)(const void*)(blocks + index));
        uint32_t airBits = (uint32_t)_mm_movemask_epi8(
            _mm_cmpeq_epi8(voxels, airVector));
        anyAir |= airBits != 0U;
        anySolid |= airBits != 0xFFFFU;
        if (anyAir && anySolid)
        {
            return WORLD_REGION_MIXED;
        }
    }
#else
    /* Копирование в слово, а не приведение указателя: выравнивание массива
     * задаёт вызывающая сторона, а memcpy этой длины компилятор превращает
     * в обычную загрузку. */
    for (; index + sizeof(uint64_t) <= cellCount; index += sizeof(uint64_t))
    {
        uint64_t word;
        memcpy(&word, blocks + index, sizeof(word));
        anySolid |= word != 0;
        anyAir |= WordHasZeroByte(word);
        if (anyAir && anySolid)
        {
            return WORLD_REGION_MIXED;
        }
    }
#endif
    for (; index < cellCount; ++index)
    {
        anyAir |= blocks[index] == BLOCK_AIR;
        anySolid |= blocks[index] != BLOCK_AIR;
        if (anyAir && anySolid)
        {
            return WORLD_REGION_MIXED;
        }
    }
    return anySolid ? WORLD_REGION_ALL_SOLID : WORLD_REGION_ALL_AIR;
}


/* Кусок чанка, попавший в регион, в его собственных координатах. Оси идут в
 * том же порядке, в каком они уложены в локальный индекс: x старшая, z
 * младшая. Поэтому набор нужных индексов — это отрезок по x, внутри него
 * отрезок по y и внутри того отрезок по z. */
typedef struct ChunkClip
{
    uint32_t low[3];
    uint32_t high[3];
    bool whole;
} ChunkClip;

static uint32_t ClipLocalIndex(const uint32_t coordinate[3])
{
    return PackLocalIndex(coordinate[0], coordinate[1], coordinate[2]);
}

// Индекс уже между первым и последним блоками, поэтому X подходит.
// Сначала ограничиваем срез YZ, затем строку Z. Если достигнут конец
// среза или строки, начало следующего заведомо не дальше last.
static uint32_t ClipNextIndex(uint32_t index, uint32_t first, uint32_t last)
{
    const uint32_t plane = CHUNK_SIZE * CHUNK_SIZE;
    uint32_t yz = index % plane;
    if (yz < first % plane)
        return index - yz + first % plane;
    if (yz > last % plane)
        return index - yz + plane + first % plane;

    uint32_t z = index % CHUNK_SIZE;
    if (z < first % CHUNK_SIZE)
        return index - z + first % CHUNK_SIZE;
    if (z > last % CHUNK_SIZE)
        return index - z + CHUNK_SIZE + first % CHUNK_SIZE;
    return index;
}

/* Первая дельта не раньше cursor, чей индекс не меньше target. Скачки идут
 * удвоением, а не сразу двоичным поиском по всему массиву: соседняя нужная
 * дельта обычно рядом, и тогда хватает пары шагов. */
static uint32_t ChunkDeltaAdvance(const Chunk* chunk, uint32_t cursor, uint32_t target)
{
    uint32_t count = chunk->deltaCount;
    if (cursor >= count || DeltaLocalIndex(chunk->deltas[cursor]) >= target)
    {
        return cursor;
    }
    uint32_t low = cursor;
    uint32_t step = 1U;
    uint32_t high = cursor + 1U;
    while (high < count && DeltaLocalIndex(chunk->deltas[high]) < target)
    {
        low = high;
        step <<= 1;
        high = cursor + step;
        if (high > count || high < cursor)
        {
            high = count;
        }
    }
    if (high > count)
    {
        high = count;
    }
    uint32_t left = low + 1U;
    uint32_t right = high;
    while (left < right)
    {
        uint32_t middle = left + (right - left) / 2U;
        if (DeltaLocalIndex(chunk->deltas[middle]) < target)
        {
            left = middle + 1U;
        }
        else
        {
            right = middle;
        }
    }
    return left;
}

#define DELTA_BLOCK_ENTRIES 8U

/* Длина известна заранее и проверять внутри нечего, поэтому компилятор сводит
 * это к сжатию одного вектора. */
static void CopyDeltaBlock(BlockType *restrict output, const DeltaEntry *restrict deltas)
{
    for (uint32_t index = 0U; index < DELTA_BLOCK_ENTRIES; ++index)
    {
        output[index] = DeltaBlock(deltas[index]);
    }
}

WorldRegionContents WorldFillRegion(World* world,
    int64_t minBlockX, int64_t minBlockY, int64_t minBlockZ,
    int32_t sizeX, int32_t sizeY, int32_t sizeZ,
    BlockType* outBlocks)
{
    size_t cellCount = 0U;
    if (world == NULL || outBlocks == NULL
        || !RegionValid(minBlockX, minBlockY, minBlockZ,
            sizeX, sizeY, sizeZ, &cellCount))
    {
        return WORLD_REGION_ALL_AIR;
    }

    if (world->provider.fillRegion != NULL)
    {
        (void)world->provider.fillRegion(world->provider.context,
            minBlockX, minBlockY, minBlockZ,
            sizeX, sizeY, sizeZ, outBlocks);
    }
    else if (world->provider.getBlock != NULL)
    {
        for (int32_t y = 0; y < sizeY; ++y)
        {
            for (int32_t x = 0; x < sizeX; ++x)
            {
                for (int32_t z = 0; z < sizeZ; ++z)
                {
                    size_t outputIndex = (((size_t)y * (size_t)sizeX)
                        + (size_t)x) * (size_t)sizeZ + (size_t)z;
                    outBlocks[outputIndex] = WorldBaseBlock(world,
                        minBlockX + x, minBlockY + y, minBlockZ + z);
                }
            }
        }
    }
    else
    {
        memset(outBlocks, BLOCK_AIR, cellCount * sizeof(*outBlocks));
    }

    /* Пока в таблице нет ни одного чанка, правок нет по определению, и обход
     * чанков региона не нашёл бы ни одной дельты. Тогда не нужны ни
     * разделяемый захват, ни поиск в таблице. Это ровно тот же случай, что и
     * быстрый путь WorldGetBlock, и он так же част: мир без правок — основной
     * для чтения, а provider для него единственный источник ответа.
     *
     * Если при этом базовый слой пуст (провайдера нет), то весь регион —
     * воздух, и разбор содержимого тоже не нужен: буфер только что заполнен
     * нулями, а дельт, которые могли бы его изменить, в таблице нет. */
    if (PlatformAtomicLoadU32Acquire(&world->editedChunkCount) == 0U)
    {
        if (world->provider.getBlock == NULL)
        {
            return WORLD_REGION_ALL_AIR;
        }
        return ClassifyRegion(outBlocks, cellCount);
    }

    // RegionValid bounds the inclusive end, not min + size (which can overflow).
    int64_t maxBlockX = minBlockX + ((int64_t)sizeX - 1);
    int64_t maxBlockY = minBlockY + ((int64_t)sizeY - 1);
    int64_t maxBlockZ = minBlockZ + ((int64_t)sizeZ - 1);
    int64_t minChunkX = WorldChunkFromBlock(minBlockX);
    int64_t minChunkY = WorldChunkFromBlock(minBlockY);
    int64_t minChunkZ = WorldChunkFromBlock(minBlockZ);
    int64_t maxChunkX = WorldChunkFromBlock(maxBlockX);
    int64_t maxChunkY = WorldChunkFromBlock(maxBlockY);
    int64_t maxChunkZ = WorldChunkFromBlock(maxBlockZ);

    /* Без базового слоя буфер целиком заполнен воздухом, поэтому «применена
     * хоть одна дельта» равносильно «разбор может вернуть не ALL_AIR». Если
     * дельт в регионе нет, финальный проход по буферу не нужен. */
    const bool baseIsEmpty = world->provider.getBlock == NULL;
    bool anyDeltaApplied = false;

    PlatformRwLockAcquireShared(&world->tableLock);
    for (int64_t chunkY = minChunkY;; ++chunkY)
    {
        for (int64_t chunkX = minChunkX;; ++chunkX)
        {
            for (int64_t chunkZ = minChunkZ;; ++chunkZ)
            {
                LocalChunkCoordinate coordinate = {
                    chunkX, chunkY, chunkZ
                };
                Chunk** entry = WorldFindEntry(world, coordinate);
                if (entry != NULL)
                {
                    const Chunk* chunk = *entry;
                    /* Регион почти всегда захватывает от соседнего чанка один
                     * слой блоков, а дельты в чанке лежат по возрастанию
                     * локального индекса. Раньше слой искали перебором всего
                     * массива: у заселённого соседа это сотня тысяч записей
                     * ради нескольких тысяч нужных. Теперь по массиву идут
                     * скачками, пропуская всё, что заведомо вне куска. */
                    const int64_t chunkBase[3] = {
                        chunkX * CHUNK_SIZE, chunkY * CHUNK_SIZE, chunkZ * CHUNK_SIZE
                    };
                    const int64_t regionMinimum[3] = { minBlockX, minBlockY, minBlockZ };
                    const int64_t regionMaximum[3] = { maxBlockX, maxBlockY, maxBlockZ };
                    ChunkClip clip;
                    clip.whole = true;
                    for (uint32_t axis = 0; axis < 3U; ++axis)
                    {
                        int64_t low = regionMinimum[axis] - chunkBase[axis];
                        int64_t high = regionMaximum[axis] - chunkBase[axis];
                        if (low < 0)
                        {
                            low = 0;
                        }
                        if (high > CHUNK_SIZE - 1)
                        {
                            high = CHUNK_SIZE - 1;
                        }
                        clip.low[axis] = (uint32_t)low;
                        clip.high[axis] = (uint32_t)high;
                        clip.whole = clip.whole && low == 0 && high == CHUNK_SIZE - 1;
                    }

                    /* Чанк целиком внутри региона — обычный случай для того
                     * чанка, ради которого регион и берут. Тогда проверять
                     * нечего, и цикл идёт без единой ветки.
                     *
                     * Дельты отсортированы по локальному индексу, а младшие
                     * шесть его бит — это z. Значит подряд идущие индексы
                     * внутри одной колонны ложатся в регион тоже подряд:
                     * место считается один раз на отрезок, а внутри него
                     * хватает наращивания. У заселённого чанка почти вся
                     * работа приходится на такие отрезки.
                     *
                     * Индексы строго растут, поэтому если запись на семь
                     * вперёд стоит на своём месте, пропусков между ними
                     * нет: одна проверка отвечает сразу за весь блок. */
                    const int64_t strideY = (int64_t)sizeX * (int64_t)sizeZ;
                    const int64_t strideX = (int64_t)sizeZ;
                    const int64_t regionBase =
                        (chunkBase[1] - minBlockY) * strideY +
                        (chunkBase[0] - minBlockX) * strideX + (chunkBase[2] - minBlockZ);
                    if (clip.whole)
                    {
                        const DeltaEntry *deltas = chunk->deltas;
                        const uint32_t deltaCount = chunk->deltaCount;
                        uint32_t delta = 0;
                        while (delta < deltaCount)
                        {
                            anyDeltaApplied = true;
                            uint32_t localIndex = DeltaLocalIndex(deltas[delta]);
                            uint32_t columnEnd = localIndex | (CHUNK_SIZE - 1U);
                            int64_t place = regionBase +
                                (int64_t)(localIndex / (CHUNK_SIZE * CHUNK_SIZE)) * strideX +
                                (int64_t)((localIndex / CHUNK_SIZE) % CHUNK_SIZE) * strideY +
                                (int64_t)(localIndex % CHUNK_SIZE);
                            while (deltaCount - delta >= DELTA_BLOCK_ENTRIES &&
                                   localIndex + DELTA_BLOCK_ENTRIES - 1U <= columnEnd &&
                                   DeltaLocalIndex(deltas[delta + DELTA_BLOCK_ENTRIES - 1U]) ==
                                       localIndex + DELTA_BLOCK_ENTRIES - 1U)
                            {
                                CopyDeltaBlock(outBlocks + place, deltas + delta);
                                delta += DELTA_BLOCK_ENTRIES;
                                place += DELTA_BLOCK_ENTRIES;
                                localIndex += DELTA_BLOCK_ENTRIES;
                            }
                            while (delta < deltaCount && localIndex <= columnEnd &&
                                   DeltaLocalIndex(deltas[delta]) == localIndex)
                            {
                                outBlocks[place] = DeltaBlock(deltas[delta]);
                                ++delta;
                                ++place;
                                ++localIndex;
                            }
                        }
                    }
                    else
                    {
                        uint32_t first = ClipLocalIndex(clip.low);
                        uint32_t last = ClipLocalIndex(clip.high);
                        uint32_t cursor = ChunkDeltaLowerBound(chunk, first);
                        while (cursor < chunk->deltaCount)
                        {
                            uint32_t localIndex = DeltaLocalIndex(chunk->deltas[cursor]);
                            if (localIndex > last)
                            {
                                break;
                            }
                            uint32_t target = ClipNextIndex(localIndex, first, last);
                            if (target != localIndex)
                            {
                                cursor = ChunkDeltaAdvance(chunk, cursor + 1U, target);
                                continue;
                            }
                            int64_t localX = (int64_t)(localIndex / (CHUNK_SIZE * CHUNK_SIZE));
                            uint32_t remainder = localIndex % (CHUNK_SIZE * CHUNK_SIZE);
                            int64_t localY = (int64_t)(remainder / CHUNK_SIZE);
                            int64_t localZ = (int64_t)(remainder % CHUNK_SIZE);
                            anyDeltaApplied = true;
                            outBlocks[RegionIndex(chunkBase[0] + localX, chunkBase[1] + localY,
                                chunkBase[2] + localZ, minBlockX, minBlockY, minBlockZ,
                                sizeX, sizeZ)] = DeltaBlock(chunk->deltas[cursor]);
                            ++cursor;
                        }
                    }
                }
                if (chunkZ == maxChunkZ) break;
            }
            if (chunkX == maxChunkX) break;
        }
        if (chunkY == maxChunkY) break;
    }
    PlatformRwLockReleaseShared(&world->tableLock);

    /* Пустой базовый слой и ни одной попавшей в регион дельты — буфер так и
     * остался заполненным воздухом, и разбор это подтвердил бы, прочитав весь
     * регион. Ответ известен заранее, поэтому лишний проход пропускается.
     * Если провайдер задан, его содержимое неизвестно и разбор обязателен. */
    if (baseIsEmpty && !anyDeltaApplied)
    {
        return WORLD_REGION_ALL_AIR;
    }
    return ClassifyRegion(outBlocks, cellCount);
}

/* Определения помощников пути записи: объявлены выше, стоят в конце файла,
 * чтобы их добавление не сдвигало горячий код чтения (WorldGetBlockState)
 * выше по объекту. */

static bool ChunkFindDelta(
    const Chunk* chunk, uint32_t localIndex, uint32_t* outPosition,
    BlockType* outBlock)
{
    *outPosition = ChunkDeltaLowerBound(chunk, localIndex);
    return ChunkReadDeltaAt(chunk, localIndex, *outPosition, outBlock);
}

static bool ChunkReadDeltaAt(const Chunk *chunk, uint32_t localIndex, uint32_t position,
                             BlockType *outBlock)
{
    if (position >= chunk->deltaCount
        || DeltaLocalIndex(chunk->deltas[position]) != localIndex)
    {
        return false;
    }
    *outBlock = DeltaBlock(chunk->deltas[position]);
    return true;
}

/* Запись в известную позицию: found — дельта на ней уже лежит (тогда это
 * перезапись без сдвига), иначе позиция — место вставки. */
static bool ChunkSetDeltaAt(Chunk* chunk, uint32_t position, bool found,
    uint32_t localIndex, BlockType block)
{
    if (found)
    {
        chunk->deltas[position] = PackDelta(localIndex, block);
        return true;
    }
    if (chunk->deltaCount == chunk->deltaCapacity)
    {
        uint32_t newCapacity = chunk->deltaCapacity < 4U
            ? 4U : chunk->deltaCapacity * 2U;
        if (newCapacity < chunk->deltaCapacity)
        {
            return false;
        }
        DeltaEntry* expanded = chunk->deltas == NULL
            ? (DeltaEntry *)WorldAllocateMemory(&chunk->allocator,
                (size_t)newCapacity * sizeof(*expanded), false)
            : (DeltaEntry *)WorldReallocateMemory(&chunk->allocator, chunk->deltas,
                (size_t)newCapacity * sizeof(*expanded), false);
        if (expanded == NULL)
        {
            return false;
        }
        chunk->deltas = expanded;
        chunk->deltaCapacity = newCapacity;
    }
    ChunkShiftRight(chunk->deltas, position, chunk->deltaCount);
    chunk->deltas[position] = PackDelta(localIndex, block);
    ++chunk->deltaCount;
    return true;
}

/* Удаление по известной позиции: вызывающий уже убедился через
 * ChunkFindDelta, что дельта там есть. */
static void ChunkRemoveDeltaAt(Chunk* chunk, uint32_t position)
{
    ChunkShiftLeft(chunk->deltas, position, chunk->deltaCount);
    --chunk->deltaCount;
    // Wait for substantial slack, then keep only twice the live entries. This
    // returns high-water memory without reallocating on ordinary removals.
    if (chunk->deltaCount != 0U && chunk->deltaCapacity > 16U &&
        chunk->deltaCount <= chunk->deltaCapacity / 16U)
    {
        uint32_t newCapacity = chunk->deltaCount * 2U;
        if (newCapacity < 16U) newCapacity = 16U;
        if (newCapacity < chunk->deltaCapacity)
        {
            DeltaEntry* shrunk = (DeltaEntry*)WorldReallocateMemory(&chunk->allocator,
                chunk->deltas, (size_t)newCapacity * sizeof(*shrunk), false);
            if (shrunk != NULL)
            {
                chunk->deltas = shrunk;
                chunk->deltaCapacity = newCapacity;
            }
        }
    }
}
