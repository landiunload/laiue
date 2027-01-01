#include "content/content_catalog.h"
#include "platform/system.h"
#include "test_runtime.h"

#include <stdbool.h>
#include <stdint.h>

typedef struct CatalogTestPaths
{
    wchar_t executable[LAIUE_PLATFORM_PATH_CAPACITY];
    wchar_t root[LAIUE_PLATFORM_PATH_CAPACITY];
    wchar_t shaders[LAIUE_PLATFORM_PATH_CAPACITY];
    wchar_t textures[LAIUE_PLATFORM_PATH_CAPACITY];
    wchar_t alpha[LAIUE_PLATFORM_PATH_CAPACITY];
    wchar_t alphaLower[LAIUE_PLATFORM_PATH_CAPACITY];
    wchar_t beta[LAIUE_PLATFORM_PATH_CAPACITY];
    wchar_t texturePack[LAIUE_PLATFORM_PATH_CAPACITY];
    wchar_t built[LAIUE_CONTENT_PATH_CAPACITY];
    wchar_t copiedRoot[LAIUE_CONTENT_PATH_CAPACITY];
} CatalogTestPaths;

static void CatalogExpect(bool condition, const char *message)
{
    if (condition)
    {
        return;
    }
    LaiueTestRuntimeWrite("Content catalog check failed: ");
    LaiueTestRuntimeWrite(message);
    LaiueTestRuntimeWrite("\n");
    LaiueTestRuntimeExit(1);
}

static bool WideEquals(const wchar_t *left, const wchar_t *right)
{
    uint32_t index = 0U;
    while (left[index] != L'\0' && left[index] == right[index])
    {
        ++index;
    }
    return left[index] == right[index];
}

static bool Join(wchar_t *destination, uint32_t capacity, const wchar_t *first,
                 const wchar_t *second)
{
    uint32_t length = 0U;
    const wchar_t *parts[2] = {first, second};
    destination[0] = L'\0';
    for (uint32_t partIndex = 0U; partIndex < 2U; ++partIndex)
    {
        const wchar_t *part = parts[partIndex];
        if (part == NULL || part[0] == L'\0')
        {
            continue;
        }
        if (length > 0U && destination[length - 1U] != L'/' && destination[length - 1U] != L'\\')
        {
            if (length + 1U >= capacity)
            {
                return false;
            }
            destination[length++] = L'/';
        }
        for (uint32_t index = 0U; part[index] != L'\0'; ++index)
        {
            if (length + 1U >= capacity)
            {
                return false;
            }
            destination[length++] = part[index];
        }
    }
    destination[length] = L'\0';
    return true;
}

static bool ListContains(const LaiueContentList *list, const wchar_t *name, bool active)
{
    for (uint32_t index = 0U; index < list->count; ++index)
    {
        if (WideEquals(list->entries[index].name, name) && list->entries[index].active == active)
        {
            return true;
        }
    }
    return false;
}

#if !defined(_WIN32)
static bool DirectoryContainsExactName(const wchar_t *directory, const wchar_t *name)
{
    PlatformDirectoryIterator *iterator = PlatformAllocate(sizeof(*iterator), false);
    PlatformDirectoryEntry *entry = PlatformAllocate(sizeof(*entry), false);
    if (iterator == NULL || entry == NULL || !PlatformDirectoryOpen(iterator, directory))
    {
        PlatformFree(entry);
        PlatformFree(iterator);
        return false;
    }
    bool found = false;
    while (PlatformDirectoryNext(iterator, entry))
    {
        if (WideEquals(entry->name, name))
        {
            found = true;
            break;
        }
    }
    PlatformDirectoryClose(iterator);
    PlatformFree(entry);
    PlatformFree(iterator);
    return found;
}
#endif

static uint32_t PublishDefault(void *context)
{
    LaiueContentCatalog **result = (LaiueContentCatalog **)context;
    *result = LaiueContentCatalogDefault();
    return 0u;
}

LAIUE_TEST_ENTRY(ContentCatalogTestEntryPoint)
{
    CatalogTestPaths *paths = PlatformAllocate(sizeof(*paths), true);
    CatalogExpect(paths != NULL, "scratch allocation");
    CatalogExpect(PlatformExecutableDirectory(paths->executable, LAIUE_PLATFORM_PATH_CAPACITY),
                  "executable directory");
    CatalogExpect(
        Join(paths->root, LAIUE_PLATFORM_PATH_CAPACITY, paths->executable,
             L"content_catalog_test_v1") &&
            Join(paths->shaders, LAIUE_PLATFORM_PATH_CAPACITY, paths->root, L"shaders") &&
            Join(paths->textures, LAIUE_PLATFORM_PATH_CAPACITY, paths->root, L"textures") &&
            Join(paths->alpha, LAIUE_PLATFORM_PATH_CAPACITY, paths->shaders, L"Alpha.lsp") &&
            Join(paths->alphaLower, LAIUE_PLATFORM_PATH_CAPACITY, paths->shaders, L"alpha.lsp") &&
            Join(paths->beta, LAIUE_PLATFORM_PATH_CAPACITY, paths->shaders, L"Beta.lsp") &&
            Join(paths->texturePack, LAIUE_PLATFORM_PATH_CAPACITY, paths->textures, L"Neutral.ltp"),
        "test path construction");
    CatalogExpect(PlatformCreateDirectory(paths->root) && PlatformCreateDirectory(paths->shaders) &&
                      PlatformCreateDirectory(paths->textures) &&
                      PlatformCreateDirectory(paths->alpha) && PlatformCreateDirectory(paths->beta),
                  "test directory creation");
    // Файл там, где нужен каталог, — это отказ, а не успех. Прежде
    // создание отвечало «да» на занятый путь, и оставшийся от старого
    // запуска однофайловый пак давал непонятный отказ двумя проверками
    // позже, уже при включении пака.
    CatalogExpect(Join(paths->built, LAIUE_CONTENT_PATH_CAPACITY, paths->textures, L"Blocked.ltp"),
                  "blocked path construction");
    static const uint8_t blockingByte[1] = {0u};
    CatalogExpect(PlatformWriteEntireFile(paths->built, blockingByte, sizeof(blockingByte)),
                  "blocking file could not be written");
    CatalogExpect(!PlatformCreateDirectory(paths->built),
                  "a file must not pass for the directory that was asked for");
    CatalogExpect(PlatformDeleteFile(paths->built), "blocking file cleanup");
    CatalogExpect(PlatformCreateDirectory(paths->built),
                  "the same path must become a directory once the file is gone");
    CatalogExpect(PlatformRemoveDirectory(paths->built), "blocked directory cleanup");

    // Текстурпак — каталог, как шейдерпак и звукопак: текстуры внутри
    // заменяются по одной, а не пересборкой одного файла.
    CatalogExpect(PlatformCreateDirectory(paths->texturePack), "test texture pack creation");

    // Выбор активного пака — состояние на диске: прерванный прошлый
    // запуск оставил бы его включённым, и проверки поехали бы не там,
    // где ошибка. Поэтому дерево приводится к известному виду.
    if (Join(paths->built, LAIUE_CONTENT_PATH_CAPACITY, paths->shaders, L"active.txt"))
    {
        PlatformDeleteFile(paths->built);
    }
    if (Join(paths->built, LAIUE_CONTENT_PATH_CAPACITY, paths->textures, L"active.txt"))
    {
        PlatformDeleteFile(paths->built);
    }
    if (Join(paths->built, LAIUE_CONTENT_PATH_CAPACITY, paths->textures, L"formats.txt"))
    {
        PlatformDeleteFile(paths->built);
    }
#if !defined(_WIN32)
    // Каталог проверки коллизии регистра, оставленный прерванным прогоном,
    // заставил бы каталог отвергнуть весь набор шейдерпаков.
    if (DirectoryContainsExactName(paths->shaders, L"alpha.lsp"))
    {
        CatalogExpect(PlatformRemoveDirectory(paths->alphaLower),
                      "stale case-collision test directory cleanup");
    }
#endif

    LaiueContentCatalog *catalog = LaiueContentCatalogCreate(paths->root);
    CatalogExpect(catalog != NULL, "explicit catalog creation");
    CatalogExpect(
        LaiueContentCatalogGetRoot(catalog, paths->copiedRoot, LAIUE_CONTENT_PATH_CAPACITY) &&
            WideEquals(paths->copiedRoot, paths->root),
        "catalog root round trip");

    LaiueContentList shaders;
    CatalogExpect(LaiueContentCatalogEnumerate(catalog, LAIUE_CONTENT_SHADER_PACK, &shaders) &&
                      ListContains(&shaders, L"Alpha.lsp", false) &&
                      ListContains(&shaders, L"Beta.lsp", false),
                  "shader pack enumeration");
    LaiueContentListRelease(&shaders);

#if !defined(_WIN32)
    CatalogExpect(PlatformCreateDirectory(paths->alphaLower),
                  "case-collision test directory creation");
    if (DirectoryContainsExactName(paths->shaders, L"alpha.lsp"))
    {
        CatalogExpect(!LaiueContentCatalogEnumerate(catalog, LAIUE_CONTENT_SHADER_PACK, &shaders),
                      "ASCII case-colliding content packs were not rejected");
        CatalogExpect(PlatformRemoveDirectory(paths->alphaLower),
                      "case-collision test directory cleanup");
    }
#endif

    CatalogExpect(LaiueContentCatalogSetActivePack(catalog, LAIUE_CONTENT_SHADER_PACK, L"Beta.lsp"),
                  "shader pack activation");
    wchar_t active[LAIUE_CONTENT_NAME_CAPACITY];
    CatalogExpect(LaiueContentCatalogGetActivePack(catalog, LAIUE_CONTENT_SHADER_PACK, active,
                                                   LAIUE_CONTENT_NAME_CAPACITY) &&
                      WideEquals(active, L"Beta.lsp"),
                  "active shader pack round trip");
    CatalogExpect(LaiueContentCatalogEnumerate(catalog, LAIUE_CONTENT_SHADER_PACK, &shaders) &&
                      ListContains(&shaders, L"Beta.lsp", true),
                  "active shader enumeration state");
    LaiueContentListRelease(&shaders);

    // Case-folded and strict code-unit orders disagree for these names, so
    // enumeration must take the strict-sort fallback after folded sorting.
    CatalogExpect(Join(paths->built, LAIUE_CONTENT_PATH_CAPACITY, paths->shaders,
                       L"aardvark.lsp") &&
                      Join(paths->copiedRoot, LAIUE_CONTENT_PATH_CAPACITY, paths->shaders,
                           L"Zulu.lsp") &&
                      PlatformCreateDirectory(paths->built) &&
                      PlatformCreateDirectory(paths->copiedRoot),
                  "mixed-case fallback pack creation");
    CatalogExpect(LaiueContentCatalogSetActivePack(catalog, LAIUE_CONTENT_SHADER_PACK,
                                                   L"aardvark.lsp"),
                  "mixed-case fallback pack activation");
    LaiueContentList mixedOrder;
    CatalogExpect(LaiueContentCatalogEnumerate(catalog, LAIUE_CONTENT_SHADER_PACK, &mixedOrder),
                  "mixed-case fallback enumeration");
    uint32_t alphaPosition = UINT32_MAX;
    uint32_t betaPosition = UINT32_MAX;
    uint32_t zuluPosition = UINT32_MAX;
    uint32_t aardvarkPosition = UINT32_MAX;
    for (uint32_t index = 0U; index < mixedOrder.count; ++index)
    {
        const wchar_t *name = mixedOrder.entries[index].name;
        if (WideEquals(name, L"Alpha.lsp")) alphaPosition = index;
        if (WideEquals(name, L"Beta.lsp")) betaPosition = index;
        if (WideEquals(name, L"Zulu.lsp")) zuluPosition = index;
        if (WideEquals(name, L"aardvark.lsp")) aardvarkPosition = index;
    }
    CatalogExpect(alphaPosition < betaPosition && betaPosition < zuluPosition &&
                      zuluPosition < aardvarkPosition &&
                      ListContains(&mixedOrder, L"aardvark.lsp", true),
                  "mixed-case fallback strict order or active flag");
    LaiueContentListRelease(&mixedOrder);
    CatalogExpect(LaiueContentCatalogSetActivePack(catalog, LAIUE_CONTENT_SHADER_PACK, NULL),
                  "mixed-case fallback pack deactivation");
    CatalogExpect(PlatformRemoveDirectory(paths->built) &&
                      PlatformRemoveDirectory(paths->copiedRoot),
                  "mixed-case fallback pack cleanup");

    CatalogExpect(LaiueContentCatalogBuildPath(catalog, LAIUE_CONTENT_SHADER_PACK, L"Beta.lsp",
                                               L"pack.lm", paths->built,
                                               LAIUE_CONTENT_PATH_CAPACITY),
                  "pack child path construction");
    CatalogExpect(!LaiueContentCatalogBuildPath(catalog, LAIUE_CONTENT_SHADER_PACK, L"../Beta.lsp",
                                                NULL, paths->built, LAIUE_CONTENT_PATH_CAPACITY),
                  "path traversal rejection");
    CatalogExpect(
        Join(paths->copiedRoot, LAIUE_CONTENT_PATH_CAPACITY, paths->texturePack, L"ui/icon.lt"),
        "nested resource reference path");
    uint32_t required = 1u;
    while (paths->copiedRoot[required - 1u])
        ++required;
    CatalogExpect(LaiueContentCatalogBuildResourcePath(catalog, LAIUE_CONTENT_TEXTURE_PACK,
                                                       L"Neutral.ltp", L"ui/icon", L".lt",
                                                       paths->built, required) &&
                      WideEquals(paths->built, paths->copiedRoot),
                  "resource fits exactly with extension");
    CatalogExpect(!LaiueContentCatalogBuildResourcePath(catalog, LAIUE_CONTENT_TEXTURE_PACK,
                                                        L"Neutral.ltp", L"ui/icon", L".lt",
                                                        paths->built, required - 1u),
                  "resource capacity includes terminator");
    CatalogExpect(!LaiueContentCatalogBuildPath(catalog, LAIUE_CONTENT_TEXTURE_PACK, L"Neutral.ltp",
                                                L"ui/icon.lt", paths->built, required),
                  "a regular child must remain a single leaf");

    CatalogExpect(
        LaiueContentCatalogSetActivePack(catalog, LAIUE_CONTENT_TEXTURE_PACK, L"Neutral.ltp"),
        "texture pack activation");
    LaiueContentList textures;
    CatalogExpect(LaiueContentCatalogEnumerate(catalog, LAIUE_CONTENT_TEXTURE_PACK, &textures) &&
                      ListContains(&textures, L"Neutral.ltp", true),
                  "texture pack enumeration");
    LaiueContentListRelease(&textures);

    CatalogExpect(LaiueContentCatalogSetActivePack(catalog, LAIUE_CONTENT_SHADER_PACK, NULL) &&
                      !LaiueContentCatalogGetActivePack(catalog, LAIUE_CONTENT_SHADER_PACK, active,
                                                        LAIUE_CONTENT_NAME_CAPACITY),
                  "fallback activation");

    // === Сортировка большого каталога ===
    // Порядок обхода каталога не определён, поэтому перечисление обязано
    // вернуть каждую запись ровно один раз и по возрастанию кодовых единиц.
    // На десятках записей проверяется точный порядок, а не только наличие:
    // прежний insertion sort и попарная проверка регистра давали тот же
    // результат, и замена алгоритма не вправе его изменить.
    wchar_t orderedName[16];
    for (uint32_t orderedIndex = 0U; orderedIndex < 60U; ++orderedIndex)
    {
        uint32_t value = orderedIndex;
        orderedName[0] = L'p';
        orderedName[1] = L'a';
        orderedName[2] = L'c';
        orderedName[3] = L'k';
        orderedName[4] = L'_';
        for (uint32_t digit = 0U; digit < 4U; ++digit)
        {
            orderedName[5U + (3U - digit)] = (wchar_t)(L'0' + (value % 10U));
            value /= 10U;
        }
        orderedName[9] = L'.';
        orderedName[10] = L'l';
        orderedName[11] = L's';
        orderedName[12] = L'p';
        orderedName[13] = L'\0';
        CatalogExpect(Join(paths->built, LAIUE_CONTENT_PATH_CAPACITY, paths->shaders, orderedName) &&
                          PlatformCreateDirectory(paths->built),
                      "ordered pack creation");
    }
    LaiueContentList ordered;
    CatalogExpect(LaiueContentCatalogEnumerate(catalog, LAIUE_CONTENT_SHADER_PACK, &ordered) &&
                      ordered.count == 62U,
                  "large catalog enumeration count");
    CatalogExpect(WideEquals(ordered.entries[0].name, L"Alpha.lsp") &&
                      WideEquals(ordered.entries[1].name, L"Beta.lsp"),
                  "large catalog sorted head");
    for (uint32_t orderedIndex = 0U; orderedIndex < 60U; ++orderedIndex)
    {
        uint32_t value = orderedIndex;
        orderedName[0] = L'p';
        orderedName[1] = L'a';
        orderedName[2] = L'c';
        orderedName[3] = L'k';
        orderedName[4] = L'_';
        for (uint32_t digit = 0U; digit < 4U; ++digit)
        {
            orderedName[5U + (3U - digit)] = (wchar_t)(L'0' + (value % 10U));
            value /= 10U;
        }
        orderedName[9] = L'.';
        orderedName[10] = L'l';
        orderedName[11] = L's';
        orderedName[12] = L'p';
        orderedName[13] = L'\0';
        CatalogExpect(WideEquals(ordered.entries[orderedIndex + 2U].name, orderedName),
                      "large catalog entry order");
    }
    LaiueContentListRelease(&ordered);

    // === Порядок форматов ===
    // Разбор `formats.txt` отдельно от загрузчиков: там он виден только
    // через готовую текстуру, а здесь — сам по себе, на всех платформах.
    static const wchar_t *const defaults[4] = {L".png", L".gif", L".jpg", L".lt"};
    const wchar_t *order[LAIUE_CONTENT_FORMAT_ORDER_MAX];

    uint32_t count = LaiueContentCatalogOrderFormats(catalog, LAIUE_CONTENT_TEXTURE_PACK, defaults,
                                                     4u, order, LAIUE_CONTENT_FORMAT_ORDER_MAX);
    CatalogExpect(count == 4u && WideEquals(order[0], L".png") && WideEquals(order[3], L".lt"),
                  "without formats.txt the order must be the one the caller gave");

    CatalogExpect(Join(paths->built, LAIUE_CONTENT_PATH_CAPACITY, paths->textures, L"formats.txt"),
                  "formats path construction");
    // Точка необязательна, регистр не важен, комментарий и пустая строка
    // ничего не значат, незнакомое расширение пропускается.
    static const char formatsText[] = "\xef\xbb\xbf# order\r\n.LT\n\nwebp\n  jpg  \n";
    CatalogExpect(PlatformWriteEntireFile(paths->built, formatsText, sizeof(formatsText) - 1u),
                  "formats.txt could not be written");

    count = LaiueContentCatalogOrderFormats(catalog, LAIUE_CONTENT_TEXTURE_PACK, defaults, 4u,
                                            order, LAIUE_CONTENT_FORMAT_ORDER_MAX);
    CatalogExpect(count == 4u && WideEquals(order[0], L".lt") && WideEquals(order[1], L".jpg"),
                  "formats.txt must set the order of the formats it names");
    // Приоритет, а не белый список: неупомянутые идут следом и в
    // исходном порядке, иначе забытая строка прятала бы содержимое.
    CatalogExpect(WideEquals(order[2], L".png") && WideEquals(order[3], L".gif"),
                  "formats missing from formats.txt must keep their own order after it");

    CatalogExpect(PlatformDeleteFile(paths->built), "formats.txt cleanup");

    /* Private teardown and first use of the shared catalog may overlap. */
    LaiueContentCatalog *shared = NULL;
    PlatformThread publisher;
    CatalogExpect(PlatformThreadStart(&publisher, PublishDefault, (void *)&shared),
                  "start catalog publisher");
    LaiueContentCatalogDestroy(catalog);
    PlatformThreadJoin(&publisher);
    CatalogExpect(
        shared != NULL && shared == LaiueContentCatalogDefault() &&
            LaiueContentCatalogGetRoot(shared, paths->copiedRoot, LAIUE_CONTENT_PATH_CAPACITY) &&
            WideEquals(paths->copiedRoot, paths->executable),
        "default catalog survives independent teardown");
    PlatformFree(paths);
    LAIUE_TEST_SUCCESS();
}
