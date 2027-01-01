#include "world/world.h"
#include "world/numeric_provider.h"
#include "platform/system.h"
#include "test_runtime.h"

#include <limits.h>

typedef struct ProviderContext
{
    int64_t origin[3];
    uint32_t getCalls;
    uint32_t fillCalls;
    uint32_t rebaseCalls;
    bool rejectRebase;
} ProviderContext;

static void ProviderExpect(bool condition, const char *name)
{
    if (condition)
    {
        return;
    }
    LaiueTestRuntimeWrite("World provider check failed: ");
    LaiueTestRuntimeWrite(name);
    LaiueTestRuntimeWrite("\r\n");
    LaiueTestRuntimeExit(1);
}

static bool WideEquals(const wchar_t *left, const wchar_t *right)
{
    uint32_t index = 0U;
    while (left[index] != L'\0' || right[index] != L'\0')
    {
        if (left[index] != right[index])
        {
            return false;
        }
        ++index;
    }
    return true;
}

static BlockType ProviderPattern(const ProviderContext *context, int64_t x, int64_t y, int64_t z)
{
    int64_t absoluteX = context->origin[0] + x;
    int64_t absoluteY = context->origin[1] + y;
    int64_t absoluteZ = context->origin[2] + z;
    int64_t sum = absoluteX + absoluteY * 3 + absoluteZ * 5;
    return sum % 4 == 0 ? BLOCK_AIR : (BlockType)9U;
}

static BlockType ProviderGetBlock(void *rawContext, int64_t x, int64_t y, int64_t z)
{
    ProviderContext *context = (ProviderContext *)rawContext;
    ++context->getCalls;
    return ProviderPattern(context, x, y, z);
}

static WorldRegionContents ProviderFillRegion(void *rawContext, int64_t minBlockX,
                                              int64_t minBlockY, int64_t minBlockZ, int32_t sizeX,
                                              int32_t sizeY, int32_t sizeZ, BlockType *outBlocks)
{
    ProviderContext *context = (ProviderContext *)rawContext;
    ++context->fillCalls;
    bool anyAir = false;
    bool anySolid = false;
    for (int32_t y = 0; y < sizeY; ++y)
    {
        for (int32_t x = 0; x < sizeX; ++x)
        {
            for (int32_t z = 0; z < sizeZ; ++z)
            {
                size_t index =
                    (((size_t)y * (size_t)sizeX) + (size_t)x) * (size_t)sizeZ + (size_t)z;
                BlockType block =
                    ProviderPattern(context, minBlockX + x, minBlockY + y, minBlockZ + z);
                outBlocks[index] = block;
                anyAir |= block == BLOCK_AIR;
                anySolid |= block != BLOCK_AIR;
            }
        }
    }
    if (anyAir && anySolid)
    {
        return WORLD_REGION_MIXED;
    }
    return anySolid ? WORLD_REGION_ALL_SOLID : WORLD_REGION_ALL_AIR;
}

static bool ProviderRebase(void *rawContext, int64_t blockShiftX, int64_t blockShiftY,
                           int64_t blockShiftZ)
{
    ProviderContext *context = (ProviderContext *)rawContext;
    ++context->rebaseCalls;
    if (context->rejectRebase)
    {
        return false;
    }
    context->origin[0] += blockShiftX;
    context->origin[1] += blockShiftY;
    context->origin[2] += blockShiftZ;
    return true;
}

static void TestEmptyWorld(void)
{
    World *world = WorldCreate(NULL);
    ProviderExpect(world != NULL, "NULL provider did not create a world");
    ProviderExpect(WorldGetBlock(world, -9000000, 17, 9000000) == BLOCK_AIR,
                   "empty world returned a material");

    BlockType region[8];
    for (uint32_t index = 0U; index < 8U; ++index)
    {
        region[index] = (BlockType)0xffU;
    }
    ProviderExpect(WorldFillRegion(world, -1, -1, -1, 2, 2, 2, region) == WORLD_REGION_ALL_AIR,
                   "empty region classification is not all-air");
    for (uint32_t index = 0U; index < 8U; ++index)
    {
        ProviderExpect(region[index] == BLOCK_AIR, "empty provider did not clear the region");
    }

    BlockType guard = (BlockType)0x7fU;
    ProviderExpect(WorldFillRegion(world, 0, 0, 0, 1, 0, 1, &guard) == WORLD_REGION_ALL_AIR &&
                       guard == (BlockType)0x7fU,
                   "invalid region changed its output buffer");
    WorldDestroy(world);

    WorldBaseProvider invalid = {0};
    ProviderExpect(WorldCreate(&invalid) == NULL, "provider without getBlock was accepted");
}

static void TestProviderAndMutations(void)
{
    ProviderContext context = {0};
    WorldBaseProvider provider = {
        .context = &context,
        .getBlock = ProviderGetBlock,
        .fillRegion = ProviderFillRegion,
        .rebase = ProviderRebase,
    };
    World *world = WorldCreate(&provider);
    ProviderExpect(world != NULL, "provider world was not created");

    BlockType base = ProviderPattern(&context, 1, 2, 3);
    ProviderExpect(WorldGetBlock(world, 1, 2, 3) == base && context.getCalls == 1U,
                   "getBlock provider was not used");
    ProviderExpect(WorldGetRevision(world) == 0U, "new world revision is not zero");

    ProviderExpect(WorldTrySetBlock(world, 1, 2, 3, (BlockType)255U) &&
                       WorldGetBlock(world, 1, 2, 3) == (BlockType)255U &&
                       WorldGetRevision(world) == 1U,
                   "application material override was not published");
    ProviderExpect(WorldTrySetBlock(world, 1, 2, 3, base) &&
                       WorldGetBlock(world, 1, 2, 3) == base && WorldGetRevision(world) == 2U,
                   "restoring the provider value failed");
    ProviderExpect(WorldTrySetBlock(world, 1, 2, 3, base) && WorldGetRevision(world) == 2U,
                   "no-op mutation advanced revision");

    BlockType region[8];
    WorldRegionContents contents = WorldFillRegion(world, -1, 2, 3, 2, 2, 2, region);
    ProviderExpect(context.fillCalls == 1U, "fillRegion provider was not used");
    bool anyAir = false;
    bool anySolid = false;
    for (int32_t y = 0; y < 2; ++y)
    {
        for (int32_t x = 0; x < 2; ++x)
        {
            for (int32_t z = 0; z < 2; ++z)
            {
                size_t index = (((size_t)y * 2U) + (size_t)x) * 2U + (size_t)z;
                BlockType expected = ProviderPattern(&context, -1 + x, 2 + y, 3 + z);
                ProviderExpect(region[index] == expected,
                               "fillRegion layout or provider value is wrong");
                anyAir |= expected == BLOCK_AIR;
                anySolid |= expected != BLOCK_AIR;
            }
        }
    }
    WorldRegionContents expectedContents =
        anyAir && anySolid ? WORLD_REGION_MIXED
                           : (anySolid ? WORLD_REGION_ALL_SOLID : WORLD_REGION_ALL_AIR);
    ProviderExpect(contents == expectedContents, "filled region classification is wrong");

    const int64_t first[3] = {17, 4, -2};
    const int64_t second[3] = {CHUNK_SIZE + 17, 4, -2};
    BlockType firstBase = ProviderPattern(&context, first[0], first[1], first[2]);
    BlockType secondBase = ProviderPattern(&context, second[0], second[1], second[2]);
    WorldBlockMutation batch[2] = {
        {
            .block = {first[0], first[1], first[2]},
            .expected = firstBase,
            .replacement = (BlockType)21U,
        },
        {
            .block = {second[0], second[1], second[2]},
            .expected = secondBase,
            .replacement = (BlockType)22U,
        },
    };
    uint64_t beforeBatch = WorldGetRevision(world);
    ProviderExpect(WorldApplyBlockBatch(world, batch, 2U) &&
                       WorldGetRevision(world) == beforeBatch + 2U &&
                       WorldGetBlock(world, first[0], first[1], first[2]) == (BlockType)21U &&
                       WorldGetBlock(world, second[0], second[1], second[2]) == (BlockType)22U,
                   "atomic batch did not publish all values");

    WorldBlockMutation rejected[2] = {
        {
            .block = {first[0], first[1], first[2]},
            .expected = (BlockType)21U,
            .replacement = (BlockType)31U,
        },
        {
            .block = {second[0], second[1], second[2]},
            .expected = (BlockType)99U,
            .replacement = (BlockType)32U,
        },
    };
    uint64_t beforeRejected = WorldGetRevision(world);
    ProviderExpect(!WorldApplyBlockBatch(world, rejected, 2U) &&
                       WorldGetRevision(world) == beforeRejected &&
                       WorldGetBlock(world, first[0], first[1], first[2]) == (BlockType)21U &&
                       WorldGetBlock(world, second[0], second[1], second[2]) == (BlockType)22U,
                   "rejected batch changed world state");
    ProviderExpect(WorldApplyBlockBatch(world, NULL, 0U) &&
                       WorldGetRevision(world) == beforeRejected,
                   "empty batch was not a no-op");

    WorldDestroy(world);
}

static void TestRebaseAndFormatting(void)
{
    ProviderContext context = {0};
    WorldBaseProvider provider = {
        .context = &context,
        .getBlock = ProviderGetBlock,
        .fillRegion = ProviderFillRegion,
        .rebase = ProviderRebase,
    };
    World *world = WorldCreate(&provider);
    ProviderExpect(world != NULL, "rebase world was not created");

    const int64_t original[3] = {5, 6, 7};
    ProviderExpect(WorldTrySetBlock(world, original[0], original[1], original[2], (BlockType)42U),
                   "global override was not created");
    wchar_t before[32];
    WorldFormatAbsoluteBlockCoordinate(world, 0, original[0], before, 32U);
    ProviderExpect(WideEquals(before, L"5"), "initial coordinate formatting is wrong");

    ProviderExpect(
        WorldRebase(world, CHUNK_SIZE, -INT64_C(2) * CHUNK_SIZE, INT64_C(3) * CHUNK_SIZE) &&
            context.rebaseCalls == 1U,
        "chunk-aligned rebase failed");
    const int64_t rebased[3] = {
        original[0] - CHUNK_SIZE,
        original[1] + INT64_C(2) * CHUNK_SIZE,
        original[2] - INT64_C(3) * CHUNK_SIZE,
    };
    ProviderExpect(WorldGetBlock(world, rebased[0], rebased[1], rebased[2]) == (BlockType)42U,
                   "override did not retain its absolute coordinate");
    ProviderExpect(ProviderPattern(&context, rebased[0] + 1, rebased[1], rebased[2]) ==
                       WorldGetBlock(world, rebased[0] + 1, rebased[1], rebased[2]),
                   "provider did not follow the rebased local origin");
    wchar_t after[32];
    WorldFormatAbsoluteBlockCoordinate(world, 0, rebased[0], after, 32U);
    ProviderExpect(WideEquals(after, L"5"), "absolute coordinate changed after rebase");

    uint32_t callsBeforeUnaligned = context.rebaseCalls;
    ProviderExpect(!WorldRebase(world, 1, 0, 0) && context.rebaseCalls == callsBeforeUnaligned &&
                       WorldGetBlock(world, rebased[0], rebased[1], rebased[2]) == (BlockType)42U,
                   "unaligned rebase was not rejected atomically");

    context.rejectRebase = true;
    wchar_t beforeRejected[32];
    WorldFormatAbsoluteBlockCoordinate(world, 1, rebased[1], beforeRejected, 32U);
    uint64_t revisionBeforeRejected = WorldGetRevision(world);
    ProviderExpect(!WorldRebase(world, CHUNK_SIZE, 0, 0) &&
                       context.rebaseCalls == callsBeforeUnaligned + 1U &&
                       WorldGetRevision(world) == revisionBeforeRejected &&
                       WorldGetBlock(world, rebased[0], rebased[1], rebased[2]) == (BlockType)42U,
                   "provider-rejected rebase changed world state");
    wchar_t afterRejected[32];
    WorldFormatAbsoluteBlockCoordinate(world, 1, rebased[1], afterRejected, 32U);
    ProviderExpect(WideEquals(beforeRejected, afterRejected),
                   "provider-rejected rebase changed coordinate origin");
    WorldDestroy(world);

    World *farWorld = WorldCreate(NULL);
    const int64_t hugeAlignedShift = INT64_MAX - (CHUNK_SIZE - 1);
    ProviderExpect(farWorld != NULL && WorldRebase(farWorld, hugeAlignedShift, 0, 0) &&
                       WorldRebase(farWorld, hugeAlignedShift, 0, 0) &&
                       WorldRebase(farWorld, hugeAlignedShift, 0, 0),
                   "infinite origin did not grow beyond 64 bits");
    wchar_t farText[32];
    WorldFormatAbsoluteBlockCoordinate(farWorld, 0, 0, farText, 32U);
    ProviderExpect(WideEquals(farText, L"~2^64"), "far coordinate formatting is wrong");
    WorldDestroy(farWorld);
}

// === Разбор региона ===
//
// WorldFillRegion заканчивается разбором содержимого: есть ли пустые ячейки,
// есть ли непустые. Разбор идёт по восемь ячеек за раз, поэтому проверять
// его надо не на круглых размерах, а ровно на хвостах: длина 1..17 и вокруг
// кратных восьми, буфер со смещённым на 1..7 адресом, ноль в каждом байте
// слова и непустые значения на всех четырёх характерных битовых картинах.
//
// Эталон здесь побайтный и намеренно тупой: пройти буфер после вызова и
// посмотреть, встретился ли ноль и встретилось ли что-то кроме нуля.

#define REGION_BUFFER_BYTES 320U
#define REGION_GUARD 8U

static BlockType regionPattern[REGION_BUFFER_BYTES];
static uint32_t regionPatternCount;

static WorldRegionContents PatternFillRegion(void *rawContext, int64_t minBlockX, int64_t minBlockY,
                                             int64_t minBlockZ, int32_t sizeX, int32_t sizeY,
                                             int32_t sizeZ, BlockType *outBlocks)
{
    (void)rawContext;
    (void)minBlockX;
    (void)minBlockY;
    (void)minBlockZ;
    size_t count = (size_t)sizeX * (size_t)sizeY * (size_t)sizeZ;
    for (size_t index = 0U; index < count; ++index)
    {
        outBlocks[index] = index < regionPatternCount ? regionPattern[index] : BLOCK_AIR;
    }
    return WORLD_REGION_MIXED;
}

static BlockType PatternGetBlock(void *rawContext, int64_t x, int64_t y, int64_t z)
{
    (void)rawContext;
    (void)x;
    (void)y;
    int64_t index = z;
    if (index < 0 || (uint64_t)index >= regionPatternCount)
    {
        return BLOCK_AIR;
    }
    return regionPattern[index];
}

static WorldRegionContents ClassifyBytes(const BlockType *cells, uint32_t count)
{
    bool anyAir = false;
    bool anySolid = false;
    for (uint32_t index = 0U; index < count; ++index)
    {
        if (cells[index] == BLOCK_AIR)
        {
            anyAir = true;
        }
        else
        {
            anySolid = true;
        }
    }
    if (anyAir && anySolid)
    {
        return WORLD_REGION_MIXED;
    }
    return anySolid ? WORLD_REGION_ALL_SOLID : WORLD_REGION_ALL_AIR;
}

// Один прогон: длина, смещение адреса буфера и значение сторожевых байтов.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
static void RunRegionCase(World *world, uint32_t count, uint32_t offset, BlockType canary,
                          bool useFillRegion)
{
    static BlockType buffer[REGION_BUFFER_BYTES];
    for (uint32_t index = 0U; index < REGION_BUFFER_BYTES; ++index)
    {
        buffer[index] = canary;
    }
    BlockType *cells = buffer + REGION_GUARD + offset;
    WorldRegionContents contents = WorldFillRegion(world, 0, 0, 0, 1, 1, (int32_t)count, cells);
    ProviderExpect(contents == ClassifyBytes(cells, count),
                   "разбор региона разошёлся с побайтным эталоном");
    if (canary != BLOCK_AIR)
    {
        for (uint32_t index = 0U; index < REGION_GUARD + offset; ++index)
        {
            ProviderExpect(buffer[index] == canary, "запись до начала региона");
        }
        for (uint32_t index = REGION_GUARD + offset + count; index < REGION_BUFFER_BYTES; ++index)
        {
            ProviderExpect(buffer[index] == canary, "запись за концом региона");
        }
    }
    (void)useFillRegion;
}

static void RunRegionPatterns(World *world, bool useFillRegion)
{
    static const uint32_t counts[] = {1U,  2U,  3U,  4U,  5U,  6U,  7U,  8U,  9U,
                                      10U, 11U, 12U, 13U, 14U, 15U, 16U, 17U, 23U,
                                      24U, 25U, 31U, 32U, 33U, 63U, 64U, 65U,
                                      // Границы разбора по 128, 32 и 8 байт:
                                      // однородный регион обязан прочитать всё,
                                      // и хвост каждого шага надо покрыть.
                                      95U, 96U, 97U, 127U, 128U, 129U, 159U, 160U, 161U,
                                      255U, 256U, 257U};
    static const BlockType solids[] = {(BlockType)0x01U, (BlockType)0x7fU, (BlockType)0x80U,
                                       (BlockType)0xffU};
    for (uint32_t sizeIndex = 0U; sizeIndex < sizeof(counts) / sizeof(counts[0]); ++sizeIndex)
    {
        uint32_t count = counts[sizeIndex];
        for (uint32_t solidIndex = 0U; solidIndex < 4U; ++solidIndex)
        {
            BlockType solid = solids[solidIndex];
            for (uint32_t offset = 0U; offset < 8U; ++offset)
            {
                // Целиком пусто.
                regionPatternCount = count;
                for (uint32_t index = 0U; index < count; ++index)
                {
                    regionPattern[index] = BLOCK_AIR;
                }
                RunRegionCase(world, count, offset, (BlockType)0xabU, useFillRegion);
                RunRegionCase(world, count, offset, BLOCK_AIR, useFillRegion);

                // Целиком непусто.
                for (uint32_t index = 0U; index < count; ++index)
                {
                    regionPattern[index] = solid;
                }
                RunRegionCase(world, count, offset, (BlockType)0xabU, useFillRegion);
                RunRegionCase(world, count, offset, BLOCK_AIR, useFillRegion);

                // Ровно один ноль в каждой позиции: и внутри первого слова, и
                // в хвосте, который слово уже не покрывает.
                for (uint32_t hole = 0U; hole < count; ++hole)
                {
                    for (uint32_t index = 0U; index < count; ++index)
                    {
                        regionPattern[index] = index == hole ? BLOCK_AIR : solid;
                    }
                    RunRegionCase(world, count, offset, (BlockType)0xabU, useFillRegion);
                    RunRegionCase(world, count, offset, BLOCK_AIR, useFillRegion);
                }

                // Ровно одна непустая ячейка в каждой позиции.
                for (uint32_t spot = 0U; spot < count; ++spot)
                {
                    for (uint32_t index = 0U; index < count; ++index)
                    {
                        regionPattern[index] = index == spot ? solid : BLOCK_AIR;
                    }
                    RunRegionCase(world, count, offset, (BlockType)0xabU, useFillRegion);
                    RunRegionCase(world, count, offset, BLOCK_AIR, useFillRegion);
                }
            }
        }
    }
}

static void TestRegionClassification(void)
{
    // Через fillRegion: провайдер сам заполняет весь регион.
    WorldBaseProvider provider = {0};
    provider.context = NULL;
    provider.getBlock = PatternGetBlock;
    provider.fillRegion = PatternFillRegion;
    World *world = WorldCreate(&provider);
    ProviderExpect(world != NULL, "мир с провайдером образца создан");
    RunRegionPatterns(world, true);
    WorldDestroy(world);

    // Через getBlock: тот же образец, но регион собирается поячеечно.
    provider.fillRegion = NULL;
    world = WorldCreate(&provider);
    ProviderExpect(world != NULL, "мир с поячеечным провайдером создан");
    RunRegionPatterns(world, false);

    // Разреженные правки поверх провайдера: они кладутся после заполнения и
    // обязаны учитываться разбором.
    regionPatternCount = 16U;
    for (uint32_t index = 0U; index < 16U; ++index)
    {
        regionPattern[index] = (BlockType)0x7fU;
    }
    for (uint32_t hole = 0U; hole < 16U; ++hole)
    {
        WorldSetBlock(world, 0, 0, (int64_t)hole, BLOCK_AIR);
        static BlockType buffer[REGION_BUFFER_BYTES];
        for (uint32_t index = 0U; index < REGION_BUFFER_BYTES; ++index)
        {
            buffer[index] = (BlockType)0xabU;
        }
        BlockType *cells = buffer + REGION_GUARD;
        WorldRegionContents contents = WorldFillRegion(world, 0, 0, 0, 1, 1, 16, cells);
        ProviderExpect(contents == ClassifyBytes(cells, 16U),
                       "разреженная правка не учтена разбором региона");
        ProviderExpect(cells[hole] == BLOCK_AIR, "разреженная правка не попала в регион");
        WorldSetBlock(world, 0, 0, (int64_t)hole, (BlockType)0x7fU);
    }
    WorldDestroy(world);
}

// === Регион поперёк границ чанков ===
//
// Мешеру нужен регион на один блок шире чанка, поэтому он задевает по слою
// от каждого из двадцати шести соседей. Выборка идёт по отсортированным
// дельтам скачками, и ошибиться она может ровно там, где кусок чанка узкий:
// на гранях, рёбрах и углах. Эталон здесь — поячеечный WorldGetBlock,
// который к этой выборке никакого отношения не имеет.

#define HALO_SPAN 4

// Два образца. Дырявый рвёт всякую последовательность локальных индексов, а
// сплошной, наоборот, даёт целые колонны подряд. Выборка региона записывает
// подряд идущие дельты отрезками, и ошибка в длине отрезка видна только на
// втором образце: на первом отрезков просто нет.
static bool haloDense;

static BlockType HaloPattern(int64_t x, int64_t y, int64_t z)
{
    int64_t mixed = x * 7 + y * 13 + z * 31;
    if (haloDense)
    {
        // Колонны с x, не кратным четырём, заполнены целиком, и такие колонны
        // идут подряд: локальные индексы соседних переходят одна в другую без
        // разрыва, и отрезок обязан оборваться на границе колонны сам.
        // Остальные колонны с дырами через одну — на них проверяется, что
        // отрезок не продолжается через пропущенный блок.
        if ((((x % 4) + 4) % 4) != 0)
        {
            return (BlockType)(1U + (uint32_t)((((x + y) % 7) + 7) % 7));
        }
        return ((((z % 2) + 2) % 2) == 0) ? (BlockType)9U : BLOCK_AIR;
    }
    if (((x + y + z) & 3) == 0)
    {
        return BLOCK_AIR;
    }
    return (BlockType)(1U + (uint32_t)(((mixed % 255) + 255) % 255));
}

static void HaloFill(World *world, int64_t low, int64_t high)
{
    for (int64_t x = low; x < high; ++x)
    {
        for (int64_t y = low; y < high; ++y)
        {
            for (int64_t z = low; z < high; ++z)
            {
                BlockType block = HaloPattern(x, y, z);
                if (block != BLOCK_AIR)
                {
                    WorldSetBlock(world, x, y, z, block);
                }
            }
        }
    }
}

// Сверяет каждую ячейку региона с отдельным запросом блока.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
static void HaloCompare(World *world, int64_t minX, int64_t minY, int64_t minZ, int32_t sizeX,
                        int32_t sizeY, int32_t sizeZ, BlockType *cells)
{
    WorldRegionContents contents =
        WorldFillRegion(world, minX, minY, minZ, sizeX, sizeY, sizeZ, cells);
    bool anyAir = false;
    bool anySolid = false;
    for (int32_t y = 0; y < sizeY; ++y)
    {
        for (int32_t x = 0; x < sizeX; ++x)
        {
            for (int32_t z = 0; z < sizeZ; ++z)
            {
                size_t index =
                    (((size_t)y * (size_t)sizeX) + (size_t)x) * (size_t)sizeZ + (size_t)z;
                BlockType expected = WorldGetBlock(world, minX + x, minY + y, minZ + z);
                ProviderExpect(cells[index] == expected,
                               "ячейка региона разошлась с отдельным запросом блока");
                anyAir |= expected == BLOCK_AIR;
                anySolid |= expected != BLOCK_AIR;
            }
        }
    }
    WorldRegionContents wanted = anyAir && anySolid
                                     ? WORLD_REGION_MIXED
                                     : (anySolid ? WORLD_REGION_ALL_SOLID : WORLD_REGION_ALL_AIR);
    ProviderExpect(contents == wanted, "разбор региона поперёк чанков разошёлся с эталоном");
}

static void TestHaloRegionsWithPattern(void)
{
    static BlockType cells[(CHUNK_SIZE + 2) * 4 * 4];
    World *world = WorldCreate(NULL);
    ProviderExpect(world != NULL, "мир для проверки halo создан");

    // Три чанка подряд по каждой оси, начиная с отрицательных координат:
    // регион ниже будет резать их по граням, рёбрам и углам.
    HaloFill(world, -CHUNK_SIZE, INT64_C(2) * CHUNK_SIZE);

    // Узкие регионы всех форм: слой, брусок и одиночная ячейка, каждый —
    // на границе чанков и со сдвигом внутрь и наружу.
    static const int64_t offsets[] = {-CHUNK_SIZE - 1, -CHUNK_SIZE,   -1, 0, 1, CHUNK_SIZE - 1,
                                      CHUNK_SIZE,      CHUNK_SIZE + 1};
    static const int32_t spans[] = {1, 2, 3, CHUNK_SIZE + 2};
    for (uint32_t offsetIndex = 0U; offsetIndex < sizeof(offsets) / sizeof(offsets[0]);
         ++offsetIndex)
    {
        int64_t base = offsets[offsetIndex];
        for (uint32_t spanIndex = 0U; spanIndex < sizeof(spans) / sizeof(spans[0]); ++spanIndex)
        {
            int32_t span = spans[spanIndex];
            // Слой толщиной в блок по каждой оси по очереди.
            HaloCompare(world, base, base, base, span, 1, 1, cells);
            HaloCompare(world, base, base, base, 1, span, 1, cells);
            HaloCompare(world, base, base, base, 1, 1, span, cells);
            // Брусок и куб.
            HaloCompare(world, base, base, base, span, 2, 2, cells);
            if (span <= HALO_SPAN)
            {
                HaloCompare(world, base, base, base, span, span, span, cells);
            }
        }
    }

    // Регион вокруг целого чанка: только здесь центральный чанк попадает
    // внутрь целиком, и выборка идёт быстрым путём, который пишет подряд
    // идущие дельты отрезками. На узких регионах этот путь не исполняется
    // вовсе — первая версия проверки его и пропускала.
    {
        static BlockType whole[(CHUNK_SIZE + 2) * (CHUNK_SIZE + 2) * (CHUNK_SIZE + 2)];
        HaloCompare(world, -1, -1, -1, CHUNK_SIZE + 2, CHUNK_SIZE + 2, CHUNK_SIZE + 2, whole);
        HaloCompare(world, CHUNK_SIZE - 1, -1, -1, CHUNK_SIZE + 2, CHUNK_SIZE + 2, CHUNK_SIZE + 2,
                    whole);
        HaloCompare(world, -CHUNK_SIZE - 1, -CHUNK_SIZE - 1, -CHUNK_SIZE - 1, CHUNK_SIZE + 2,
                    CHUNK_SIZE + 2, CHUNK_SIZE + 2, whole);
    }

    // Разреженная правка внутри узкого куска обязана дойти до региона.
    WorldSetBlock(world, -1, 5, 7, (BlockType)200U);
    WorldSetBlock(world, CHUNK_SIZE, 5, 7, (BlockType)201U);
    WorldSetBlock(world, 5, -1, 7, BLOCK_AIR);
    HaloCompare(world, -1, -1, -1, CHUNK_SIZE + 2, 1, 1, cells);
    HaloCompare(world, -1, 5, 7, CHUNK_SIZE + 2, 1, 1, cells);
    HaloCompare(world, 5, -1, 7, 1, CHUNK_SIZE + 2, 1, cells);

    // После переноса начала мира локальные координаты уезжают, а содержимое
    // региона обязано остаться тем же относительно блоков.
    ProviderExpect(WorldRebase(world, CHUNK_SIZE, -CHUNK_SIZE, CHUNK_SIZE), "перенос мира");
    for (uint32_t offsetIndex = 0U; offsetIndex < sizeof(offsets) / sizeof(offsets[0]);
         ++offsetIndex)
    {
        int64_t base = offsets[offsetIndex];
        HaloCompare(world, base, base, base, CHUNK_SIZE + 2, 1, 1, cells);
        HaloCompare(world, base, base, base, 1, CHUNK_SIZE + 2, 1, cells);
        HaloCompare(world, base, base, base, 1, 1, CHUNK_SIZE + 2, cells);
        HaloCompare(world, base, base, base, 3, 3, 3, cells);
    }
    WorldDestroy(world);
}

// Чанк целиком внутри региона пишется отрезками: подряд идущие индексы одной
// колонны копируются блоками. Здесь отрезки всех длин и начал, разрывы внутри
// колонны и сплошные колонны одна за другой: индексы соседних колонн тоже идут
// подряд, и если блок перейдёт через конец колонны, материал окажется не там.
static void TestWholeChunkRuns(void)
{
    static BlockType cells[(CHUNK_SIZE + 2) * (CHUNK_SIZE + 2) * (CHUNK_SIZE + 2)];
    World *world = WorldCreate(NULL);
    ProviderExpect(world != NULL, "мир для проверки отрезков создан");

    for (int64_t x = 0; x < CHUNK_SIZE; ++x)
    {
        for (int64_t y = 0; y < CHUNK_SIZE; ++y)
        {
            int64_t start = (x + y * 3) % CHUNK_SIZE;
            int64_t length = y < 2 ? CHUNK_SIZE : (x * 5 + y * 7) % (CHUNK_SIZE + 1);
            if (y < 2)
            {
                start = 0;
            }
            for (int64_t z = 0; z < CHUNK_SIZE; ++z)
            {
                // Второй отрезок идёт через одну ячейку после первого.
                bool first = z >= start && z < start + length;
                bool second = z > start + length && z <= start + length + 9;
                if (first || second)
                {
                    WorldSetBlock(world, x, y, z, (BlockType)(1 + (x * 3 + y * 5 + z * 7) % 251));
                }
            }
        }
    }

    HaloCompare(world, 0, 0, 0, CHUNK_SIZE, CHUNK_SIZE, CHUNK_SIZE, cells);
    HaloCompare(world, -1, -1, -1, CHUNK_SIZE + 2, CHUNK_SIZE + 2, CHUNK_SIZE + 2, cells);
    WorldDestroy(world);
}

static bool CountOverride(void *context, int64_t x, int64_t y, int64_t z, BlockType block)
{
    (void)x;
    (void)y;
    (void)z;
    (void)block;
    ++*(uint32_t *)context;
    return true;
}

static void TestRebasedEnumeration(void)
{
    World *world = WorldCreate(NULL);
    ProviderExpect(world != NULL && WorldTrySetBlock(world, 1, 0, 0, 5U) &&
                       WorldRebase(world, 64, -128, 192) && WorldTrySetBlock(world, 1, 0, 0, 6U),
                   "rebased enumeration setup failed");
    uint32_t seen = 0U;
    ProviderExpect(
        WorldEnumerateOverrides(world, -63, 128, -192, -63, 128, -192, CountOverride, &seen) &&
            seen == 1U && WorldGetBlock(world, -63, 128, -192) == 5U,
        "old chunk was not enumerated relative to the current origin");
    seen = 0U;
    ProviderExpect(WorldEnumerateOverrides(world, 1, 0, 0, 1, 0, 0, CountOverride, &seen) &&
                       seen == 1U && WorldGetBlock(world, 1, 0, 0) == 6U,
                   "two coordinate frames were enumerated at the same local position");
    ProviderExpect(WorldRebase(world, INT64_MIN, 0, 0), "wide origin shift failed");
    seen = 0U;
    ProviderExpect(WorldEnumerateOverrides(world, INT64_MIN, INT64_MIN, INT64_MIN, INT64_MAX,
                                           INT64_MAX, INT64_MAX, CountOverride, &seen) &&
                       seen == 1U && WorldGetBlock(world, INT64_MAX - 62, 128, -192) == 5U,
                   "rebase lost a representable override or wrapped an out-of-range one");
    ProviderExpect(WorldRebase(world, INT64_MAX - 63, 0, 0), "return origin shift failed");
    seen = 0U;
    ProviderExpect(WorldEnumerateOverrides(world, 1, 0, -192, 65, 128, 0, CountOverride, &seen) &&
                       seen == 2U,
                   "returning to range lost an override");
    WorldDestroy(world);
}

static void TestNegativeBatchCoordinates(void)
{
    World *world = WorldCreate(NULL);
    ProviderExpect(world != NULL, "negative batch world was not created");
    const WorldBlockMutation batch[] = {
        {{-63, -64, -64}, BLOCK_AIR, 165U},
        {{-64, -63, -64}, BLOCK_AIR, 166U},
        {{-64, -64, -63}, BLOCK_AIR, 167U},
        {{-65, -64, -64}, BLOCK_AIR, 168U},
        {{INT64_MIN + 1, INT64_MIN, INT64_MIN + 63}, BLOCK_AIR, 169U},
        {{INT64_MAX, INT64_MAX, INT64_MAX}, BLOCK_AIR, 170U},
    };
    const uint32_t count = (uint32_t)(sizeof(batch) / sizeof(batch[0]));
    ProviderExpect(WorldApplyBlockBatch(world, batch, count), "negative batch failed");
    for (uint32_t i = 0; i < count; ++i)
    {
        const int64_t *p = batch[i].block;
        uint32_t seen = 0U;
        ProviderExpect(WorldGetBlock(world, p[0], p[1], p[2]) == batch[i].replacement,
                       "batch wrote a different coordinate");
        ProviderExpect(WorldEnumerateOverrides(world, p[0], p[1], p[2], p[0], p[1], p[2],
                                               CountOverride, &seen) &&
                           seen == 1U,
                       "override missing at coordinate limit");
    }
    WorldDestroy(world);
}

static void TestRegionCoordinateLimits(void)
{
    static BlockType cells[CHUNK_SIZE * CHUNK_SIZE * CHUNK_SIZE];
    const uint32_t localOffsets[] = {0U, 1U, 31U, 62U, 63U};
    const int32_t spans[] = {1, 2, 63, 64, 65, 66};
    for (uint32_t end = 0U; end < 2U; ++end)
    {
        World *world = WorldCreate(NULL);
        ProviderExpect(world != NULL, "coordinate-limit world created");
        int64_t base = end == 0U ? INT64_MIN : INT64_MAX - (CHUNK_SIZE - 1);
        for (uint32_t x = 0U; x < sizeof(localOffsets) / sizeof(localOffsets[0]); ++x)
        {
            for (uint32_t y = 0U; y < sizeof(localOffsets) / sizeof(localOffsets[0]); ++y)
            {
                for (uint32_t z = 0U; z < sizeof(localOffsets) / sizeof(localOffsets[0]); ++z)
                {
                    ProviderExpect(WorldTrySetBlock(world, base + localOffsets[x],
                                                    base + localOffsets[y], base + localOffsets[z],
                                                    (BlockType)(1U + x + y * 5U + z * 25U)),
                                   "coordinate-limit delta inserted");
                }
            }
        }
        // Entire edge chunk takes the direct path, including its first/last delta.
        HaloCompare(world, base, base, base, CHUNK_SIZE, CHUNK_SIZE, CHUNK_SIZE, cells);
        for (uint32_t axis = 0U; axis < 3U; ++axis)
        {
            for (uint32_t sample = 0U; sample < sizeof(spans) / sizeof(spans[0]); ++sample)
            {
                int64_t minimum[3] = {base, base, base};
                int32_t size[3] = {2, 2, 2};
                size[axis] = spans[sample];
                minimum[axis] = end == 0U ? INT64_MIN : INT64_MAX - ((int64_t)size[axis] - 1);
                HaloCompare(world, minimum[0], minimum[1], minimum[2], size[0], size[1], size[2],
                            cells);
            }
            int64_t invalid[3] = {0, 0, 0};
            invalid[axis] = INT64_MAX;
            BlockType guard = (BlockType)0xa5U;
            ProviderExpect(WorldFillRegion(world, invalid[0], invalid[1], invalid[2], 2, 2, 2,
                                           &guard) == WORLD_REGION_ALL_AIR &&
                               guard == (BlockType)0xa5U,
                           "overflowing region rejected without writing output");
        }
        WorldDestroy(world);
    }
}

static void TestHaloRegions(void)
{
    haloDense = false;
    TestHaloRegionsWithPattern();
    haloDense = true;
    TestHaloRegionsWithPattern();
    haloDense = false;
}

// === Быстрый путь пустого мира ===
//
// WorldGetBlock, пока в таблице нет ни одного чанка, отвечает провайдером,
// не трогая ни блокировку, ни таблицу. Проверка держит главное свойство
// этого пути: первая же правка обязана быть видна следующим запросом, а
// откат к значению провайдера — тоже. Батч публикует чанки отдельной
// веткой, поэтому проверяется и он.

static void TestFastPathAfterEmpty(void)
{
    ProviderContext context = {0};
    WorldBaseProvider provider = {
        .context = &context,
        .getBlock = ProviderGetBlock,
        .fillRegion = ProviderFillRegion,
        .rebase = ProviderRebase,
    };
    World *world = WorldCreate(&provider);
    ProviderExpect(world != NULL, "fast-path world was not created");

    // До единой правки ответ даёт провайдер, ревизия ещё нулевая.
    BlockType base = ProviderPattern(&context, 3, 4, 5);
    ProviderExpect(WorldGetBlock(world, 3, 4, 5) == base && WorldGetRevision(world) == 0U,
                   "fast path did not read the provider on an empty world");

    // Первая правка должна быть видна следующим же запросом.
    ProviderExpect(WorldTrySetBlock(world, 3, 4, 5, (BlockType)200U) &&
                       WorldGetBlock(world, 3, 4, 5) == (BlockType)200U,
                   "first edit after the empty fast path was not visible");
    ProviderExpect(WorldGetRevision(world) == 1U, "first edit did not advance the revision");

    // Чанк, в котором правок нет, по-прежнему отдаётся провайдером.
    BlockType other = ProviderPattern(&context, 99, 4, 5);
    ProviderExpect(WorldGetBlock(world, 99, 4, 5) == other,
                   "unedited chunk was not read from the provider");

    // Возврат к значению провайдера обязан быть виден.
    ProviderExpect(WorldTrySetBlock(world, 3, 4, 5, base) &&
                       WorldGetBlock(world, 3, 4, 5) == base,
                   "reverting to the provider value was not visible");
    WorldDestroy(world);

    // Батч публикует чанки своей веткой: на пустом мире он тоже обязан
    // пробить быстрый путь с первого же применения.
    context = (ProviderContext){0};
    world = WorldCreate(&provider);
    ProviderExpect(world != NULL, "fast-path batch world was not created");
    BlockType batchBase = ProviderPattern(&context, 7, 8, 9);
    WorldBlockMutation mutation = {
        .block = {7, 8, 9},
        .expected = batchBase,
        .replacement = (BlockType)123U,
    };
    ProviderExpect(WorldApplyBlockBatch(world, &mutation, 1U) &&
                       WorldGetBlock(world, 7, 8, 9) == (BlockType)123U,
                   "first batch after the empty fast path was not visible");
    WorldDestroy(world);

    // Пустой провайдер: быстрый путь обязан вернуть воздух.
    World *empty = WorldCreate(NULL);
    ProviderExpect(empty != NULL && WorldGetBlock(empty, 1, 2, 3) == BLOCK_AIR,
                   "NULL-provider fast path did not return air");
    WorldDestroy(empty);
}

// === Регион на свежем мире: быстрый путь и полный откат ===
//
// WorldFillRegion, пока в таблице нет ни одного чанка, отвечает без
// разделяемого захвата и обхода чанков. Проверяется не сам факт пропуска, а
// то, что он не прячет правки: первая же правка внутри региона обязана быть
// видна следующим вызовом, полный откат — вернуть исходный ответ, а целиком
// заполненный регион — классифицироваться как сплошной. Последнее заодно
// гоняет однородный путь разбора на всех векторах подряд.

static void TestRegionEmptyOverrideFastPath(void)
{
    static BlockType cells[4 * 4 * 4];
    World *world = WorldCreate(NULL);
    ProviderExpect(world != NULL, "region fast-path world was created");

    for (uint32_t index = 0U; index < 64U; ++index)
    {
        cells[index] = (BlockType)0x5aU;
    }
    ProviderExpect(WorldFillRegion(world, 0, 0, 0, 4, 4, 4, cells) == WORLD_REGION_ALL_AIR,
                   "empty world region was not all air");
    for (uint32_t index = 0U; index < 64U; ++index)
    {
        ProviderExpect(cells[index] == BLOCK_AIR, "empty world region was not cleared");
    }

    ProviderExpect(WorldTrySetBlock(world, 1, 1, 1, (BlockType)77U),
                   "region fast-path edit failed");
    ProviderExpect(WorldFillRegion(world, 0, 0, 0, 4, 4, 4, cells) == WORLD_REGION_MIXED &&
                       cells[((1U * 4U) + 1U) * 4U + 1U] == (BlockType)77U,
                   "first edit after the region fast path was not visible");

    // Откат последней дельты убирает опустевший чанк: счётчик снова ноль, и
    // быстрый путь обязан сработать вторично.
    ProviderExpect(WorldTrySetBlock(world, 1, 1, 1, BLOCK_AIR),
                   "region fast-path revert failed");
    ProviderExpect(WorldFillRegion(world, 0, 0, 0, 4, 4, 4, cells) == WORLD_REGION_ALL_AIR,
                   "reverted region was not all air again");

    for (int64_t x = 0; x < 4; ++x)
    {
        for (int64_t y = 0; y < 4; ++y)
        {
            for (int64_t z = 0; z < 4; ++z)
            {
                WorldSetBlock(world, x, y, z, (BlockType)5U);
            }
        }
    }
    ProviderExpect(WorldFillRegion(world, 0, 0, 0, 4, 4, 4, cells) == WORLD_REGION_ALL_SOLID,
                   "solid region was not classified as all solid");
    WorldDestroy(world);
}

// Проверяет ранний возврат после обхода дельт: тот же чанк изменён, но все
// записи лежат за границей региона. Буфер заранее заполнен не-air значениями,
// чтобы проверить и его очистку перед пропуском классификации.
static void TestRegionNoLocalOverridesFastPath(void)
{
    BlockType cells[2 * 2 * 2];
    World *world = WorldCreate(NULL);
    ProviderExpect(world != NULL, "sparse region fast-path world was created");
    ProviderExpect(WorldTrySetBlock(world, 2, 0, 0, (BlockType)77U),
                   "sparse region outside edit failed");

    for (uint32_t index = 0U; index < 8U; ++index)
        cells[index] = (BlockType)0x5aU;
    ProviderExpect(WorldFillRegion(world, 0, 0, 0, 2, 2, 2, cells) == WORLD_REGION_ALL_AIR,
                   "region without local overrides was not all air");
    for (uint32_t index = 0U; index < 8U; ++index)
        ProviderExpect(cells[index] == BLOCK_AIR,
                       "region without local overrides was not cleared");

    WorldDestroy(world);
}

// === Быстрый путь при гонке читателей и первой правки ===
//
// Быстрый путь читает editedChunkCount без блокировки. Проверяется именно
// публикация: как только правка возвращается и флаг phase выставлен с
// release, любой поток, увидевший phase с acquire, обязан увидеть и правку,
// а не снова уйти на быстрый путь с нулевым счётчиком.
//
// Провайдер здесь без счётчиков: его зовут несколько потоков сразу, а
// ProviderPattern из основного набора инкрементирует общий счётчик вызовов.

typedef struct FastPathRaceState
{
    World *world;
    int64_t block[3];
    BlockType edited;
    volatile uint32_t phase;
    volatile uint32_t stop;
    volatile uint32_t badReads;
} FastPathRaceState;

static BlockType RaceProviderGetBlock(void *rawContext, int64_t x, int64_t y, int64_t z)
{
    (void)rawContext;
    int64_t sum = x + y * 3 + z * 5;
    return sum % 4 == 0 ? BLOCK_AIR : (BlockType)9U;
}

static uint32_t FastPathRaceReader(void *rawContext)
{
    FastPathRaceState *state = (FastPathRaceState *)rawContext;
    while (PlatformAtomicLoadU32Acquire(&state->stop) == 0U)
    {
        if (PlatformAtomicLoadU32Acquire(&state->phase) != 0U)
        {
            if (WorldGetBlock(state->world, state->block[0], state->block[1],
                              state->block[2]) != state->edited)
            {
                PlatformAtomicIncrementU32(&state->badReads);
            }
        }
        else
        {
            (void)WorldGetBlock(state->world, state->block[0], state->block[1],
                                state->block[2]);
        }
    }
    return 0U;
}

static void TestFastPathConcurrentVisibility(void)
{
    const uint32_t readerCount = 4U;
    WorldBaseProvider provider = {0};
    provider.getBlock = RaceProviderGetBlock;
    World *world = WorldCreate(&provider);
    ProviderExpect(world != NULL, "race world was not created");

    FastPathRaceState state;
    for (uint32_t index = 0U; index < sizeof(state); ++index)
    {
        ((uint8_t *)&state)[index] = 0U;
    }
    state.world = world;
    state.block[0] = 5;
    state.block[1] = 6;
    state.block[2] = 7;
    state.edited = (BlockType)200U;
    ProviderExpect(RaceProviderGetBlock(NULL, 5, 6, 7) != state.edited,
                   "the concurrent edit must differ from the provider value");

    PlatformThread readers[4];
    uint32_t started = 0U;
    for (uint32_t index = 0U; index < readerCount; ++index)
    {
        if (PlatformThreadStart(&readers[index], FastPathRaceReader, &state))
        {
            ++started;
        }
    }
    ProviderExpect(started == readerCount, "fast-path readers did not start");

    // Дать читателям поработать на пустом мире (быстрый путь).
    for (volatile uint32_t warm = 0U; warm < 200000U; ++warm)
    {
    }

    ProviderExpect(WorldTrySetBlock(world, state.block[0], state.block[1], state.block[2],
                                    state.edited),
                   "the first concurrent edit failed");
    PlatformAtomicStoreU32Release(&state.phase, 1U);

    for (volatile uint32_t spin = 0U; spin < 400000U; ++spin)
    {
    }

    PlatformAtomicStoreU32Release(&state.stop, 1U);
    for (uint32_t index = 0U; index < readerCount; ++index)
    {
        PlatformThreadJoin(&readers[index]);
    }

    ProviderExpect(PlatformAtomicLoadU32Acquire(&state.badReads) == 0U,
                   "a reader that saw the published edit still read the provider");
    ProviderExpect(WorldGetBlock(world, state.block[0], state.block[1], state.block[2])
                       == state.edited,
                   "the first edit was not visible after the readers joined");
    WorldDestroy(world);
}

// === Удаление опустевшего чанка: сдвиг кластера не рвёт чужие цепочки ===
//
// Откат всех правок чанка убирает запись из таблицы сдвигом кластера.
// Если сдвиг потеряет соседа по кластеру, тот станет недостижим, и
// WorldGetBlock вернёт значение провайдера вместо правки. Тест заводит много
// чанков с правками, откатывает половину (в самых разных слотах) и требует,
// чтобы каждая уцелевшая правка читалась, а каждая откаченная — нет. Так же
// проверяется ветка батча, публикующая чанк с нулём оставшихся дельт.

#define REMOVAL_CHUNKS 512U

static void TestEmptyChunkRemovalBackwardShift(void)
{
    ProviderContext context = {0};
    WorldBaseProvider provider = {
        .context = &context,
        .getBlock = ProviderGetBlock,
        .fillRegion = ProviderFillRegion,
        .rebase = ProviderRebase,
    };
    World *world = WorldCreate(&provider);
    ProviderExpect(world != NULL, "removal world was not created");

    const BlockType edited = (BlockType)200U;
    const int64_t local[3][3] = {
        { 5, 6, 7 }, { 6, 6, 7 }, { 5, 7, 7 },
    };

    for (uint32_t index = 0U; index < REMOVAL_CHUNKS; ++index)
    {
        int64_t chunkX = (int64_t)index;
        int64_t chunkY = (int64_t)((index * 7U) % 23U);
        int64_t chunkZ = (int64_t)((index * 13U) % 19U);
        for (uint32_t slot = 0U; slot < 3U; ++slot)
        {
            int64_t bx = chunkX * CHUNK_SIZE + local[slot][0];
            int64_t by = chunkY * CHUNK_SIZE + local[slot][1];
            int64_t bz = chunkZ * CHUNK_SIZE + local[slot][2];
            ProviderExpect(ProviderPattern(&context, bx, by, bz) != edited,
                           "removal edit must differ from the provider value");
            ProviderExpect(WorldTrySetBlock(world, bx, by, bz, edited),
                           "removal edit failed");
        }
    }

    // Откатываем нечётные чанки целиком; чётные обязаны пережить удаление.
    for (uint32_t index = 1U; index < REMOVAL_CHUNKS; index += 2U)
    {
        int64_t chunkX = (int64_t)index;
        int64_t chunkY = (int64_t)((index * 7U) % 23U);
        int64_t chunkZ = (int64_t)((index * 13U) % 19U);
        for (uint32_t slot = 0U; slot < 3U; ++slot)
        {
            int64_t bx = chunkX * CHUNK_SIZE + local[slot][0];
            int64_t by = chunkY * CHUNK_SIZE + local[slot][1];
            int64_t bz = chunkZ * CHUNK_SIZE + local[slot][2];
            ProviderExpect(WorldTrySetBlock(world, bx, by, bz,
                               ProviderPattern(&context, bx, by, bz)),
                           "removal revert failed");
        }
    }

    for (uint32_t index = 0U; index < REMOVAL_CHUNKS; ++index)
    {
        int64_t chunkX = (int64_t)index;
        int64_t chunkY = (int64_t)((index * 7U) % 23U);
        int64_t chunkZ = (int64_t)((index * 13U) % 19U);
        bool survives = (index & 1U) == 0U;
        for (uint32_t slot = 0U; slot < 3U; ++slot)
        {
            int64_t bx = chunkX * CHUNK_SIZE + local[slot][0];
            int64_t by = chunkY * CHUNK_SIZE + local[slot][1];
            int64_t bz = chunkZ * CHUNK_SIZE + local[slot][2];
            BlockType wanted = survives ? edited
                : ProviderPattern(&context, bx, by, bz);
            ProviderExpect(WorldGetBlock(world, bx, by, bz) == wanted,
                           survives
                               ? "surviving edit became unreachable after cluster shift"
                               : "reverted chunk still reports an edit");
        }
    }

    // Батч с полным откатом тоже обязан убрать опустевшую запись.
    {
        int64_t chunkX = 100000;
        int64_t chunkY = 0;
        int64_t chunkZ = 0;
        int64_t bx = chunkX * CHUNK_SIZE + 9;
        int64_t by = chunkY * CHUNK_SIZE + 9;
        int64_t bz = chunkZ * CHUNK_SIZE + 9;
        BlockType base = ProviderPattern(&context, bx, by, bz);
        ProviderExpect(base != edited, "batch base must differ from the edit");
        ProviderExpect(WorldTrySetBlock(world, bx, by, bz, edited),
                       "batch setup edit failed");
        WorldBlockMutation revert = {
            .block = { bx, by, bz },
            .expected = edited,
            .replacement = base,
        };
        ProviderExpect(WorldApplyBlockBatch(world, &revert, 1U) &&
                           WorldGetBlock(world, bx, by, bz) == base,
                       "batch full revert did not remove the empty chunk");
    }

    WorldDestroy(world);
}

// === Пакет до предела: максимум одного чанка и максимум разных чанков ===
//
// Новая группировка и проверка дублей идут хеш-таблицами, поэтому проверяются
// ровно границы прежнего кода: пакет на WORLD_MAX_ATOMIC_BLOCK_MUTATIONS
// целиком в одном чанке (рост буфера дельт от нуля), тот же предел по числу
// разных чанков, повтор координаты в мелком (линейная ветка) и крупном
// (хеш-ветка) пакете, а также настоящая транзакционность: валидный префикс
// крупного пакета не публикуется, если поздняя мутация не сошлась в expected.

static WorldBlockMutation limitBatch[WORLD_MAX_ATOMIC_BLOCK_MUTATIONS];
static WorldBlockMutation wideBatch[WORLD_MAX_ATOMIC_BLOCK_MUTATIONS];
static WorldBlockMutation duplicateBatch[WORLD_MAX_ATOMIC_BLOCK_MUTATIONS];

// Разные координаты, разведённые по разным чанкам: группа растёт в ширину.
static void FillDistinctMutations(
    WorldBlockMutation *mutations, uint32_t count, int64_t baseX)
{
    for (uint32_t index = 0U; index < count; ++index)
    {
        mutations[index].block[0] = baseX + (int64_t)index * 3 + 1;
        mutations[index].block[1] = (int64_t)index * 7 + 2;
        mutations[index].block[2] = (int64_t)index * 11 + 5;
        mutations[index].expected = BLOCK_AIR;
        mutations[index].replacement = (BlockType)(1U + (index % 200U));
    }
}

static void TestBatchLimitsAndDuplicates(void)
{
    World *world = WorldCreate(NULL);
    ProviderExpect(world != NULL, "batch limit world was not created");

    // Пакет во весь предел, целиком в одном чанке: буфер дельт растёт с нуля.
    for (uint32_t index = 0U; index < WORLD_MAX_ATOMIC_BLOCK_MUTATIONS; ++index)
    {
        uint32_t local = index;
        limitBatch[index].block[0] = (int64_t)(local / 4096U);
        limitBatch[index].block[1] =
            (int64_t)((local / CHUNK_SIZE) % CHUNK_SIZE);
        limitBatch[index].block[2] = (int64_t)(local % CHUNK_SIZE);
        limitBatch[index].expected = BLOCK_AIR;
        limitBatch[index].replacement = (BlockType)(1U + (index % 255U));
    }
    ProviderExpect(WorldApplyBlockBatch(world, limitBatch,
                       WORLD_MAX_ATOMIC_BLOCK_MUTATIONS),
                   "max-size single-chunk batch was rejected");
    ProviderExpect(WorldGetRevision(world) == WORLD_MAX_ATOMIC_BLOCK_MUTATIONS,
                   "max-size batch revision is wrong");
    for (uint32_t index = 0U; index < WORLD_MAX_ATOMIC_BLOCK_MUTATIONS; ++index)
    {
        ProviderExpect(WorldGetBlock(world, limitBatch[index].block[0],
                           limitBatch[index].block[1],
                           limitBatch[index].block[2]) ==
                           limitBatch[index].replacement,
                       "max-size batch value is wrong");
        limitBatch[index].expected = limitBatch[index].replacement;
        limitBatch[index].replacement = BLOCK_AIR;
    }
    ProviderExpect(WorldApplyBlockBatch(world, limitBatch,
                       WORLD_MAX_ATOMIC_BLOCK_MUTATIONS),
                   "max-size batch revert failed");
    for (uint32_t index = 0U; index < WORLD_MAX_ATOMIC_BLOCK_MUTATIONS; ++index)
    {
        ProviderExpect(WorldGetBlock(world, limitBatch[index].block[0],
                           limitBatch[index].block[1],
                           limitBatch[index].block[2]) == BLOCK_AIR,
                       "max-size batch revert left an override");
    }

    // Пакет во весь предел по максимуму разных чанков.
    FillDistinctMutations(wideBatch, WORLD_MAX_ATOMIC_BLOCK_MUTATIONS, 0);
    ProviderExpect(WorldApplyBlockBatch(world, wideBatch,
                       WORLD_MAX_ATOMIC_BLOCK_MUTATIONS),
                   "max-size many-chunk batch was rejected");
    for (uint32_t index = 0U; index < WORLD_MAX_ATOMIC_BLOCK_MUTATIONS; ++index)
    {
        ProviderExpect(WorldGetBlock(world, wideBatch[index].block[0],
                           wideBatch[index].block[1],
                           wideBatch[index].block[2]) ==
                           wideBatch[index].replacement,
                       "max-size many-chunk batch value is wrong");
        wideBatch[index].expected = wideBatch[index].replacement;
        wideBatch[index].replacement = BLOCK_AIR;
    }
    ProviderExpect(WorldApplyBlockBatch(world, wideBatch,
                       WORLD_MAX_ATOMIC_BLOCK_MUTATIONS),
                   "max-size many-chunk batch revert failed");
    for (uint32_t index = 0U; index < WORLD_MAX_ATOMIC_BLOCK_MUTATIONS; ++index)
    {
        ProviderExpect(WorldGetBlock(world, wideBatch[index].block[0],
                           wideBatch[index].block[1],
                           wideBatch[index].block[2]) == BLOCK_AIR,
                       "many-chunk batch revert left an override");
    }

    // Мелкий дубль координаты (линейная ветка). Вторая мутация повторяет
    // первую как no-op: без проверки дублей пакет прошёл бы и оставил пятёрку.
    static WorldBlockMutation small[3];
    small[0].block[0] = 700000;
    small[0].block[1] = -13;
    small[0].block[2] = 900001;
    small[1].block[0] = 700003;
    small[1].block[1] = -13;
    small[1].block[2] = 900001;
    small[2] = small[0];
    small[0].expected = BLOCK_AIR;
    small[0].replacement = (BlockType)5U;
    small[1].expected = BLOCK_AIR;
    small[1].replacement = (BlockType)6U;
    small[2].expected = (BlockType)5U;
    small[2].replacement = (BlockType)5U;
    uint64_t beforeSmall = WorldGetRevision(world);
    ProviderExpect(!WorldApplyBlockBatch(world, small, 3U) &&
                       WorldGetRevision(world) == beforeSmall &&
                       WorldGetBlock(world, small[0].block[0], small[0].block[1],
                           small[0].block[2]) == BLOCK_AIR,
                   "small duplicate batch was not rejected atomically");

    // Крупный дубль (хеш-ветка): 128 разных чанков, последняя мутация
    // повторяет первую как no-op.
    FillDistinctMutations(duplicateBatch, 128U, 10000000);
    duplicateBatch[127].block[0] = duplicateBatch[0].block[0];
    duplicateBatch[127].block[1] = duplicateBatch[0].block[1];
    duplicateBatch[127].block[2] = duplicateBatch[0].block[2];
    duplicateBatch[127].expected = duplicateBatch[0].replacement;
    duplicateBatch[127].replacement = duplicateBatch[0].replacement;
    uint64_t beforeLarge = WorldGetRevision(world);
    ProviderExpect(!WorldApplyBlockBatch(world, duplicateBatch, 128U) &&
                       WorldGetRevision(world) == beforeLarge &&
                       WorldGetBlock(world, duplicateBatch[0].block[0],
                           duplicateBatch[0].block[1],
                           duplicateBatch[0].block[2]) == BLOCK_AIR,
                   "large duplicate batch was not rejected atomically");

    // Транзакционность: валидный префикс и несовпадение expected в середине.
    FillDistinctMutations(duplicateBatch, 128U, 20000000);
    duplicateBatch[64].expected = (BlockType)99U;
    uint64_t beforeMismatch = WorldGetRevision(world);
    ProviderExpect(!WorldApplyBlockBatch(world, duplicateBatch, 128U) &&
                       WorldGetRevision(world) == beforeMismatch,
                   "expected mismatch was not rejected atomically");
    for (uint32_t index = 0U; index < 64U; ++index)
    {
        ProviderExpect(WorldGetBlock(world, duplicateBatch[index].block[0],
                           duplicateBatch[index].block[1],
                           duplicateBatch[index].block[2]) == BLOCK_AIR,
                       "rejected batch published an earlier block");
    }

    duplicateBatch[64].expected = BLOCK_AIR;
    ProviderExpect(WorldApplyBlockBatch(world, duplicateBatch, 128U) &&
                       WorldGetRevision(world) == beforeMismatch + 128U,
                   "fixed large batch was rejected");
    for (uint32_t index = 0U; index < 128U; ++index)
    {
        ProviderExpect(WorldGetBlock(world, duplicateBatch[index].block[0],
                           duplicateBatch[index].block[1],
                           duplicateBatch[index].block[2]) ==
                           duplicateBatch[index].replacement,
                       "fixed large batch value is wrong");
    }

    // Крупный пакет с несколькими мутациями в одном чанке: хеш-ветка обязана
    // свести их в одну группу, а не завести отдельный чанк на мутацию.
    for (uint32_t index = 0U; index < 128U; ++index)
    {
        uint32_t chunkIndex = index / 32U;
        uint32_t localIndex = (index % 32U) * 128U;
        int64_t chunkX = (int64_t)chunkIndex * 3 + 30000000;
        int64_t chunkY = (int64_t)chunkIndex * 7 + 2;
        int64_t chunkZ = (int64_t)chunkIndex * 11 + 5;
        duplicateBatch[index].block[0] =
            chunkX * CHUNK_SIZE + (int64_t)(localIndex / 4096U);
        duplicateBatch[index].block[1] = chunkY * CHUNK_SIZE
            + (int64_t)((localIndex / CHUNK_SIZE) % CHUNK_SIZE);
        duplicateBatch[index].block[2] =
            chunkZ * CHUNK_SIZE + (int64_t)(localIndex % CHUNK_SIZE);
        duplicateBatch[index].expected = BLOCK_AIR;
        duplicateBatch[index].replacement = (BlockType)(1U + (index % 200U));
    }
    uint64_t beforeGrouped = WorldGetRevision(world);
    ProviderExpect(WorldApplyBlockBatch(world, duplicateBatch, 128U) &&
                       WorldGetRevision(world) == beforeGrouped + 128U,
                   "grouped large batch was rejected");
    for (uint32_t index = 0U; index < 128U; ++index)
    {
        ProviderExpect(WorldGetBlock(world, duplicateBatch[index].block[0],
                           duplicateBatch[index].block[1],
                           duplicateBatch[index].block[2]) ==
                           duplicateBatch[index].replacement,
                       "grouped large batch value is wrong");
        duplicateBatch[index].expected = duplicateBatch[index].replacement;
        duplicateBatch[index].replacement = BLOCK_AIR;
    }
    ProviderExpect(WorldApplyBlockBatch(world, duplicateBatch, 128U) &&
                       WorldGetRevision(world) == beforeGrouped + 256U,
                   "grouped large batch revert failed");
    for (uint32_t index = 0U; index < 128U; ++index)
    {
        ProviderExpect(WorldGetBlock(world, duplicateBatch[index].block[0],
                           duplicateBatch[index].block[1],
                           duplicateBatch[index].block[2]) == BLOCK_AIR,
                       "grouped large batch revert left an override");
    }

    WorldDestroy(world);
}

static void TestDenseMixedBatch(void)
{
    World *world = WorldCreate(NULL);
    ProviderExpect(world != NULL, "dense batch world was not created");

    // Ряды по диагонали от первого до последнего блока чанка. В каждой
    // четвёрке вставляем, заменяем, пропускаем соседа и удаляем.
    _Static_assert(CHUNK_SIZE * CHUNK_SIZE <= WORLD_MAX_ATOMIC_BLOCK_MUTATIONS,
                   "dense batch exceeds test storage");
    const uint32_t cells = CHUNK_SIZE * CHUNK_SIZE;
    const uint32_t count = cells / 4U * 3U;
    uint32_t slot = 0U;
    for (uint32_t index = 0U; index < cells; ++index)
    {
        int64_t row = index / CHUNK_SIZE;
        int64_t z = index % CHUNK_SIZE;
        uint32_t lane = index % 4U;
        BlockType before = lane == 0U ? BLOCK_AIR : (BlockType)(1U + index % 127U);
        BlockType after = lane == 3U ? BLOCK_AIR : (BlockType)(128U + index % 127U);
        ProviderExpect(WorldTrySetBlock(world, row, row, z, before), "dense batch seed failed");
        limitBatch[index] = (WorldBlockMutation){
            .block = {row, row, z}, .expected = before, .replacement = lane == 2U ? before : after};
        if (lane != 2U)
        {
            duplicateBatch[slot] = limitBatch[index];
            slot = (slot + 5U) % count; // Шаг взаимно прост с числом правок.
        }
    }

    uint64_t revision = WorldGetRevision(world);
    BlockType last = duplicateBatch[count - 1U].expected;
    for (uint32_t pass = 0U; pass < 2U; ++pass)
    {
        duplicateBatch[count - 1U].expected = pass == 0U ? (BlockType)255U : last;
        ProviderExpect(WorldApplyBlockBatch(world, duplicateBatch, count) == (pass != 0U) &&
                           WorldGetRevision(world) == revision + (uint64_t)pass * count,
                       "dense batch conflict or revision is wrong");
        for (uint32_t index = 0U; index < cells; ++index)
        {
            const WorldBlockMutation *cell = &limitBatch[index];
            BlockType value = pass == 0U ? cell->expected : cell->replacement;
            ProviderExpect(WorldGetBlock(world, cell->block[0], cell->block[1], cell->block[2]) ==
                               value,
                           "dense batch changed an unexpected block");
        }
    }
    WorldDestroy(world);
}

// === Переиспользование позиции дельты при записи ===
//
// Путь правки ищет позицию дельты один раз и переиспользует её для вставки,
// перезаписи и удаления. Проверяются все три случая в одном чанке: вставка
// между существующими дельтами (позиция найдена, дельты нет), перезапись
// существующей дельты без сдвига и удаление из середины. Те же операции
// выполняются пакетом, где позиция относится к исходному списку дельт.

static void TestDeltaPositionReuse(void)
{
    World *world = WorldCreate(NULL);
    ProviderExpect(world != NULL, "delta-position world was not created");

    // x = y = 0, поэтому локальный индекс совпадает с z: 1, 5, 9, 13, 17, 21.
    ProviderExpect(WorldTrySetBlock(world, 0, 0, 1, (BlockType)11U) &&
                       WorldTrySetBlock(world, 0, 0, 9, (BlockType)13U) &&
                       WorldTrySetBlock(world, 0, 0, 17, (BlockType)15U),
                   "delta-position setup failed");

    // Вставка в середину: дельты на позиции нет, сдвиг хвоста.
    ProviderExpect(WorldTrySetBlock(world, 0, 0, 5, (BlockType)21U) &&
                       WorldGetBlock(world, 0, 0, 1) == (BlockType)11U &&
                       WorldGetBlock(world, 0, 0, 5) == (BlockType)21U &&
                       WorldGetBlock(world, 0, 0, 9) == (BlockType)13U &&
                       WorldGetBlock(world, 0, 0, 17) == (BlockType)15U,
                   "middle insert produced wrong values");

    // Перезапись существующей дельты: позиция та же, сдвига быть не должно.
    ProviderExpect(WorldTrySetBlock(world, 0, 0, 9, (BlockType)41U) &&
                       WorldGetBlock(world, 0, 0, 9) == (BlockType)41U,
                   "in-place delta update failed");

    // Ещё одна вставка в середину, затем удаление из середины.
    ProviderExpect(WorldTrySetBlock(world, 0, 0, 13, (BlockType)23U) &&
                       WorldGetBlock(world, 0, 0, 13) == (BlockType)23U,
                   "second middle insert failed");
    ProviderExpect(WorldTrySetBlock(world, 0, 0, 5, BLOCK_AIR) &&
                       WorldGetBlock(world, 0, 0, 5) == BLOCK_AIR,
                   "middle delta removal failed");
    ProviderExpect(WorldGetBlock(world, 0, 0, 1) == (BlockType)11U &&
                       WorldGetBlock(world, 0, 0, 9) == (BlockType)41U &&
                       WorldGetBlock(world, 0, 0, 13) == (BlockType)23U &&
                       WorldGetBlock(world, 0, 0, 17) == (BlockType)15U,
                   "surviving deltas changed after middle removal");

    // Пакет в одном чанке: перезапись (1), вставка в середину (15) и в
    // конец (21) — три разные позиции в промежуточном буфере.
    WorldBlockMutation batch[3] = {
        { .block = {0, 0, 1}, .expected = (BlockType)11U, .replacement = (BlockType)51U },
        { .block = {0, 0, 15}, .expected = BLOCK_AIR, .replacement = (BlockType)53U },
        { .block = {0, 0, 21}, .expected = BLOCK_AIR, .replacement = (BlockType)52U },
    };
    uint64_t beforeBatch = WorldGetRevision(world);
    ProviderExpect(WorldApplyBlockBatch(world, batch, 3U) &&
                       WorldGetRevision(world) == beforeBatch + 3U &&
                       WorldGetBlock(world, 0, 0, 1) == (BlockType)51U &&
                       WorldGetBlock(world, 0, 0, 15) == (BlockType)53U &&
                       WorldGetBlock(world, 0, 0, 21) == (BlockType)52U,
                   "position-reuse batch produced wrong values");

    // Пакетное удаление из середины и перезапись соседней дельты.
    WorldBlockMutation revert[2] = {
        { .block = {0, 0, 9}, .expected = (BlockType)41U, .replacement = BLOCK_AIR },
        { .block = {0, 0, 13}, .expected = (BlockType)23U, .replacement = (BlockType)61U },
    };
    ProviderExpect(WorldApplyBlockBatch(world, revert, 2U) &&
                       WorldGetBlock(world, 0, 0, 9) == BLOCK_AIR &&
                       WorldGetBlock(world, 0, 0, 13) == (BlockType)61U &&
                       WorldGetBlock(world, 0, 0, 1) == (BlockType)51U &&
                       WorldGetBlock(world, 0, 0, 17) == (BlockType)15U,
                   "batch middle removal or update failed");

    WorldDestroy(world);
}

typedef struct TestWorldAllocationHeader
{
    uint64_t size;
    uint64_t alignmentPadding;
} TestWorldAllocationHeader;

typedef struct TestWorldAllocationStats
{
    uint64_t liveBytes;
    uint32_t failAfter;
    volatile uint32_t *pulse;
} TestWorldAllocationStats;

static bool TestWorldShouldFail(TestWorldAllocationStats *stats)
{
    if (stats->failAfter == 0U)
        return false;
    --stats->failAfter;
    return stats->failAfter == 0U;
}

static void *TestWorldAllocate(void *context, uint64_t size)
{
    TestWorldAllocationStats *stats = context;
    if (TestWorldShouldFail(stats))
        return NULL;
    TestWorldAllocationHeader *header = (TestWorldAllocationHeader *)PlatformAllocate(
        sizeof(*header) + (size_t)size, false);
    if (header == NULL) return NULL;
    header->size = size;
    stats->liveBytes += size;
    return header + 1;
}

static void *TestWorldReallocate(void *context, void *memory, uint64_t size)
{
    if (memory == NULL) return TestWorldAllocate(context, size);
    TestWorldAllocationHeader *header = (TestWorldAllocationHeader *)memory - 1;
    TestWorldAllocationStats *stats = context;
    if (TestWorldShouldFail(stats))
        return NULL;
    uint64_t oldSize = header->size;
    TestWorldAllocationHeader *resized = (TestWorldAllocationHeader *)PlatformReallocate(
        header, sizeof(*header) + (size_t)size, false);
    if (resized == NULL) return NULL;
    resized->size = size;
    stats->liveBytes = stats->liveBytes - oldSize + size;
    return resized + 1;
}

static void TestWorldFree(void *context, void *memory)
{
    if (memory == NULL) return;
    TestWorldAllocationHeader *header = (TestWorldAllocationHeader *)memory - 1;
    TestWorldAllocationStats *stats = context;
    stats->liveBytes -= header->size;
    PlatformFree(header);
    if (stats->pulse != NULL)
        PlatformAtomicIncrementU32(stats->pulse);
}

typedef struct BatchReader
{
    World *world;
    volatile uint32_t stop;
    volatile uint32_t started;
    volatile uint32_t pulse;
    bool partial;
} BatchReader;

static uint32_t ReadMovingBlock(void *context)
{
    BatchReader *reader = context;
    BlockType pair[2];
    uint32_t observed = 0U;
    PlatformAtomicStoreU32Release(&reader->started, 1U);
    for (;;)
    {
        uint32_t pulse = PlatformAtomicLoadU32Acquire(&reader->pulse);
        if (pulse == observed)
        {
            if (PlatformAtomicLoadU32Acquire(&reader->stop) != 0U)
                break;
            continue;
        }
        observed = pulse;
        WorldFillRegion(reader->world, CHUNK_SIZE - 1, 0, 0, 2, 1, 1, pair);
        if (!((pair[0] == 7U && pair[1] == BLOCK_AIR) || (pair[0] == BLOCK_AIR && pair[1] == 7U)))
        {
            reader->partial = true;
        }
    }
    return 0U;
}

static void TestBatchVisibility(void)
{
    TestWorldAllocationStats stats = {0};
    WorldAllocator allocator = {&stats, TestWorldAllocate, TestWorldReallocate, TestWorldFree};
    World *world = WorldCreateWithNumericServiceAndAllocator(NULL, LaiueNumericGetStaticServiceV1(),
                                                             &allocator);
    ProviderExpect(world != NULL && WorldTrySetBlock(world, CHUNK_SIZE - 1, 0, 0, 7U),
                   "batch visibility setup failed");
    // Удаляем последний чанк и добавляем новый одним пакетом. Между
    // правками проверяем ожидаемые значения в соседних пустых чанках.
    const uint32_t count = WORLD_MAX_ATOMIC_BLOCK_MUTATIONS;
    for (uint32_t i = 1U; i + 1U < count; ++i)
    {
        limitBatch[i] = (WorldBlockMutation){{0, (int64_t)i * CHUNK_SIZE, 0}, BLOCK_AIR, BLOCK_AIR};
    }
    BatchReader reader = {.world = world};
    // Читатель начинает снимок при освобождении старых данных. Писатель
    // не ждёт читателя под блокировкой, точное число освобождений не важно.
    stats.pulse = &reader.pulse;
    PlatformThread thread;
    ProviderExpect(PlatformThreadStart(&thread, ReadMovingBlock, &reader),
                   "batch reader did not start");
    while (PlatformAtomicLoadU32Acquire(&reader.started) == 0U)
    {
        PlatformSleepMilliseconds(1U);
    }
    for (uint32_t round = 0U; round < 96U; ++round)
    {
        int64_t side = round & 1U;
        limitBatch[0] = (WorldBlockMutation){{CHUNK_SIZE - 1 + side, 0, 0}, 7U, BLOCK_AIR};
        limitBatch[count - 1U] = (WorldBlockMutation){{CHUNK_SIZE - side, 0, 0}, BLOCK_AIR, 7U};
        ProviderExpect(WorldApplyBlockBatch(world, limitBatch, count), "batch move failed");
    }
    PlatformAtomicStoreU32Release(&reader.stop, 1U);
    PlatformThreadJoin(&thread);
    ProviderExpect(!reader.partial, "reader saw a partially applied batch");
    WorldDestroy(world);
}

static void TestBatchAllocationFailure(void)
{
    TestWorldAllocationStats stats = {0};
    WorldAllocator allocator = {&stats, TestWorldAllocate, TestWorldReallocate, TestWorldFree};
    World *world = WorldCreateWithNumericServiceAndAllocator(NULL, LaiueNumericGetStaticServiceV1(),
                                                             &allocator);
    ProviderExpect(world != NULL && WorldTrySetBlock(world, 0, 0, 0, 1U) &&
                       WorldTrySetBlock(world, -1, 0, 0, 2U),
                   "batch allocation setup failed");

    // Замена на месте и удаление чанка должны дождаться всех выделений
    // памяти для обоих новых чанков, включая отказ после подготовки первого ключа.
    const WorldBlockMutation batch[] = {{{0, 0, 0}, 1U, 3U},
                                        {{-1, 0, 0}, 2U, BLOCK_AIR},
                                        {{64, 0, 0}, BLOCK_AIR, 4U},
                                        {{128, 0, 0}, BLOCK_AIR, 5U}};
    uint64_t before = stats.liveBytes;
    uint64_t revision = WorldGetRevision(world);
    for (uint32_t attempt = 1U;; ++attempt)
    {
        stats.failAfter = attempt;
        if (WorldApplyBlockBatch(world, batch, 4U))
        {
            ProviderExpect(attempt > 1U && WorldGetRevision(world) == revision + 4U &&
                               WorldGetBlock(world, 0, 0, 0) == 3U &&
                               WorldGetBlock(world, -1, 0, 0) == BLOCK_AIR &&
                               WorldGetBlock(world, 64, 0, 0) == 4U &&
                               WorldGetBlock(world, 128, 0, 0) == 5U,
                           "batch retry failed");
            break;
        }
        ProviderExpect(stats.failAfter == 0U && stats.liveBytes == before &&
                           WorldGetRevision(world) == revision &&
                           WorldGetBlock(world, 0, 0, 0) == 1U &&
                           WorldGetBlock(world, -1, 0, 0) == 2U &&
                           WorldGetBlock(world, 64, 0, 0) == BLOCK_AIR &&
                           WorldGetBlock(world, 128, 0, 0) == BLOCK_AIR,
                       "failed batch leaked memory or published a partial edit");
    }
    stats.failAfter = 0U;
    // Отрезаем хвост, затем вставляем обратно в освободившееся место.
    for (uint32_t i = 1U; i < 16U; ++i)
        ProviderExpect(WorldTrySetBlock(world, 0, 0, i, 3U), "tail setup failed");
    uint64_t full = stats.liveBytes;
    const WorldBlockMutation trim[] = {
        {{0, 0, 14}, 3U, BLOCK_AIR}, {{0, 0, 15}, 3U, BLOCK_AIR}, {{192, 0, 0}, BLOCK_AIR, 8U}};
    stats.failAfter = 2U;
    revision = WorldGetRevision(world);
    ProviderExpect(!WorldApplyBlockBatch(world, trim, 3U) && WorldGetRevision(world) == revision &&
                       WorldGetBlock(world, 0, 0, 15) == 3U && stats.liveBytes == full,
                   "failed batch truncated a live chunk");
    stats.failAfter = 0U;
    ProviderExpect(WorldApplyBlockBatch(world, trim, 2U) && WorldGetBlock(world, 0, 0, 13) == 3U &&
                       WorldGetBlock(world, 0, 0, 14) == BLOCK_AIR &&
                       WorldGetBlock(world, 0, 0, 15) == BLOCK_AIR &&
                       WorldTrySetBlock(world, 0, 0, 15, 5U) &&
                       WorldGetBlock(world, 0, 0, 15) == 5U && stats.liveBytes == full,
                   "tail removal or reuse of the remaining capacity failed");
    WorldDestroy(world);
    ProviderExpect(stats.liveBytes == 0U, "batch leaked tracked allocations");
}

static void TestSparseChunkReleasesDeltaCapacity(void)
{
    TestWorldAllocationStats stats = {0};
    WorldAllocator allocator = {
        .context = &stats,
        .allocate = TestWorldAllocate,
        .reallocate = TestWorldReallocate,
        .free = TestWorldFree,
    };
    World *world = WorldCreateWithNumericServiceAndAllocator(
        NULL, LaiueNumericGetStaticServiceV1(), &allocator);
    ProviderExpect(world != NULL, "tracked allocator world was not created");

    for (uint32_t index = 0u; index < 2048u; ++index)
    {
        uint32_t localIndex = index * 2u;
        ProviderExpect(WorldTrySetBlock(world, 0, localIndex / CHUNK_SIZE,
                           localIndex % CHUNK_SIZE, (BlockType)7U),
                       "large delta setup failed");
    }
    uint64_t highWaterBytes = stats.liveBytes;
    for (uint32_t index = 2048u; index-- > 1u;)
    {
        uint32_t localIndex = index * 2u;
        ProviderExpect(WorldTrySetBlock(world, 0, localIndex / CHUNK_SIZE,
                           localIndex % CHUNK_SIZE, BLOCK_AIR),
                       "sparse delta cleanup failed");
    }
    ProviderExpect(WorldGetBlock(world, 0, 0, 0) == (BlockType)7U &&
                       WorldGetBlock(world, 0, 0, 2) == BLOCK_AIR,
                   "capacity shrink changed surviving world values");
    ProviderExpect(highWaterBytes > stats.liveBytes &&
                       highWaterBytes - stats.liveBytes >= 4096U,
                   "sparse chunk retained most of its high-water delta buffer");

    WorldDestroy(world);
    ProviderExpect(stats.liveBytes == 0U,
                   "tracked allocator bytes remained after world destruction");
}


LAIUE_TEST_ENTRY(WorldProviderTestEntryPoint)
{
    WorldSetNumericService(LaiueNumericGetStaticServiceV1());
    TestFastPathConcurrentVisibility();
    TestEmptyWorld();
    TestProviderAndMutations();
    TestRebaseAndFormatting();
    TestRegionClassification();
    TestHaloRegions();
    TestWholeChunkRuns();
    TestRegionCoordinateLimits();
    TestBatchVisibility();
    TestNegativeBatchCoordinates();
    TestRebasedEnumeration();
    TestFastPathAfterEmpty();
    TestRegionEmptyOverrideFastPath();
    TestRegionNoLocalOverridesFastPath();
    TestEmptyChunkRemovalBackwardShift();
    TestDeltaPositionReuse();
    TestSparseChunkReleasesDeltaCapacity();
    TestBatchLimitsAndDuplicates();
    TestDenseMixedBatch();
    TestBatchAllocationFailure();
    LaiueTestRuntimeWrite("World provider tests passed.\r\n");
    LAIUE_TEST_SUCCESS();
}
