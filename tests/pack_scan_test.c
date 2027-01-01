#include "audio/audio_pack.h"
#include "audio/audio_pack_runtime.h"
#include "platform/system.h"
#include "test_runtime.h"

#include <string.h>

#define CHECK(test)                                                                                \
    do                                                                                             \
    {                                                                                              \
        if (!(test))                                                                               \
        {                                                                                          \
            LaiueTestRuntimeWrite(                                                                 \
                "Pack scan failure at " LAIUE_TEST_STRINGIFY(__LINE__) ": " #test "\n");           \
            LaiueTestRuntimeExit(1);                                                               \
        }                                                                                          \
    } while (0)

/* The provider exposes a root file followed by a folder with enough names
 * and duplicate cache files to exercise growth after partial progress. */
static uint32_t attempts, failAt, live, openDirectories;
static bool failOpen, failRead, failPath, inactive;
static uint32_t rootLength = 1u;

void *ScanReallocate(void *ptr, size_t size, bool zero)
{
    if (++attempts == failAt)
        return NULL;
    bool fresh = ptr == NULL;
    void *result = fresh ? PlatformAllocate(size, zero) : PlatformReallocate(ptr, size, zero);
    CHECK(result != NULL);
    if (fresh)
        ++live;
    return result;
}

void *ScanAllocate(size_t size, bool zero)
{
    return ScanReallocate(NULL, size, zero);
}

void ScanFree(void *ptr)
{
    if (ptr)
    {
        CHECK(live > 0u);
        --live;
        PlatformFree(ptr);
    }
}

static uint32_t GetActive(LaiueContentCatalog *catalog, uint32_t type, wchar_t *out,
                          uint32_t capacity)
{
    CHECK(catalog && type == LAIUE_CONTENT_SOUND_PACK && capacity >= 2u);
    out[0] = L'A';
    out[1] = 0;
    return !inactive;
}

static uint32_t BuildPath(LaiueContentCatalog *catalog, uint32_t type, const wchar_t *name,
                          const wchar_t *child, wchar_t *out, uint32_t capacity)
{
    CHECK(name && name[0] == L'A' && !child);
    if (failPath || rootLength >= capacity || !GetActive(catalog, type, out, capacity))
        return 0u;
    for (uint32_t i = 1u; i < rootLength; ++i)
        out[i] = L'a';
    out[rootLength] = 0;
    return 1u;
}

static uint32_t AcceptName(const wchar_t *name)
{
    return name[0] != 0;
}

bool ScanOpen(PlatformDirectoryIterator *it, const wchar_t *path)
{
    CHECK(path[0] == L'A');
    path += rootLength;
    bool nested = *path != 0;
    CHECK(!nested || (path[0] == L'/' && path[1] == L'x' && !path[2]));
    if (nested && failOpen)
        return false;
    it->storage[0] = 0u;
    it->storage[1] = nested;
    ++openDirectories;
    return true;
}

bool ScanNext(PlatformDirectoryIterator *it, PlatformDirectoryEntry *entry)
{
    const uint32_t i = (uint32_t)it->storage[0]++;
    entry->isSymbolicLink = false;
    entry->isDirectory = false;
    if (!it->storage[1])
    {
        if (i == 0u)
            memcpy(entry->name, L"root.la", sizeof(L"root.la"));
        else if (i == 1u)
        {
            entry->isDirectory = true;
            memcpy(entry->name, L"x", sizeof(L"x"));
        }
        else
            return false;
    }
    else
    {
        if (i >= 258u || (failRead && i >= 17u))
            return false;
        if (i >= 256u)
        {
            // With the "x/" prefix, only the first stem fits a V1 name.
            const uint32_t length = LAIUE_CONTENT_NAME_CAPACITY - 3u + (i - 256u);
            for (uint32_t j = 0u; j < length; ++j)
                entry->name[j] = L'z';
            memcpy(entry->name + length, L".wav.la", sizeof(L".wav.la"));
            return true;
        }
        entry->name[0] = (wchar_t)(0x400u + i % 128u);
        if (i < 128u)
            memcpy(entry->name + 1, L".wav.la", sizeof(L".wav.la"));
        else
            memcpy(entry->name + 1, L".wav", sizeof(L".wav"));
    }
    return true;
}

bool ScanFailed(const PlatformDirectoryIterator *it)
{
    return it->storage[1] && failRead;
}

void ScanClose(PlatformDirectoryIterator *it)
{
    CHECK(it && openDirectories > 0u);
    --openDirectories;
}

static uint32_t Run(bool success)
{
    attempts = 0u;
    AudioPackEntry sentinel = {0};
    AudioPackList list = {&sentinel, 42u};
    CHECK(AudioPackEnumerateSoundsFrom(NULL, &list) == success);
    CHECK(!openDirectories);
    if (success && !inactive)
    {
        CHECK(list.count == 130u && list.entries && live == 1u);
        CHECK(!memcmp(list.entries[0].name, L"root", sizeof(L"root")));
        for (uint32_t i = 0u; i < 128u; ++i)
        {
            AudioPackEntry *entry = &list.entries[i + 1u];
            CHECK(!entry->active && entry->name[0] == L'x' && entry->name[1] == L'/' &&
                  entry->name[2] == (wchar_t)(0x400u + i) && !entry->name[3]);
        }
        const wchar_t *last = list.entries[129u].name;
        CHECK(last[0] == L'x' && last[1] == L'/' && last[AUDIO_PACK_NAME_MAX - 1u] == 0);
        for (size_t i = 2u; i + 1u < AUDIO_PACK_NAME_MAX; ++i)
            CHECK(last[i] == L'z');
        AudioPackListRelease(&list);
    }
    CHECK(!list.count && !list.entries && !live);
    return attempts;
}

static LaiueContentCatalog *DefaultCatalog(void)
{
    static uint64_t token;
    return (LaiueContentCatalog *)&token;
}

LAIUE_TEST_ENTRY(PackScanFailureEntry)
{
    const LaiueContentServiceV1 content = {.defaultCatalog = DefaultCatalog,
                                           .getActivePack = GetActive,
                                           .buildPath = BuildPath,
                                           .nameIsSafe = AcceptName};
    const AudioPackRuntime runtime = {.content = &content};
    AudioPackRuntimeSet(&runtime);
    const uint32_t allocations = Run(true);
    CHECK(allocations > 0u);
    for (failAt = 1u; failAt <= allocations; ++failAt)
        Run(false);
    failAt = 0u;
    failOpen = true;
    Run(false);
    failOpen = false;
    failRead = true;
    Run(false);
    failRead = false;
    failPath = true;
    Run(false);
    failPath = false;
    inactive = true;
    Run(true);
    inactive = false;
    // A POSIX path can contain over 1024 ASCII characters.
    rootLength = 1100u;
    Run(true);
    AudioPackRuntimeSet(NULL);
    Run(false);
    LAIUE_TEST_SUCCESS();
}
