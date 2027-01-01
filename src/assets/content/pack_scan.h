#pragma once

/* Private to pack providers. Each module compiles its own traversal and
 * obtains catalog operations from its existing service table. */
#include "content/content_service.h"
#include "platform/system.h"

#include <string.h>

typedef struct PackScan
{
    const LaiueContentServiceV1 *content;
    const wchar_t *const *formats;
    size_t formatCount;
    size_t *slots;
    size_t slotCount;
    wchar_t *names;
    size_t used;
    size_t capacity;
    uint32_t count;
    uint32_t root;
    PlatformDirectoryEntry entry;
    wchar_t path[];
} PackScan;

/* A single native format uses its exact spelling. For multi-format packs
 * the last extension denotes the native file, also used to cache sources. */
static size_t PackExtension(const PackScan *scan, const wchar_t *name, uint32_t *length)
{
    for (size_t i = 0u; i < scan->formatCount; ++i)
    {
        const wchar_t *ext = scan->formats[i];
        uint32_t n = 0u;
        while (ext[n])
            ++n;
        if (*length <= n)
            continue;
        uint32_t j = 0u;
        for (; j < n; ++j)
        {
            wchar_t c = name[*length - n + j];
            if (scan->formatCount > 1u && c >= L'A' && c <= L'Z')
                c = (wchar_t)(c + (L'a' - L'A'));
            if (c != ext[j])
                break;
        }
        if (j == n)
        {
            *length -= n;
            return i;
        }
    }
    return scan->formatCount;
}

/* Index entries are end offsets into a movable buffer. Each name ends
 * with its length, so we can traverse backwards without a pointer array. */
static size_t PackSlot(const PackScan *scan, const wchar_t *name, size_t length)
{
    uint32_t hash = 2166136261u;
    for (size_t i = 0u; i < length; ++i)
        hash = (hash ^ (uint32_t)name[i]) * 16777619u;
    const size_t mask = scan->slotCount - 1u;
    size_t slot = hash & mask;
    while (scan->slots[slot])
    {
        size_t tail = scan->slots[slot] - 1u;
        if ((size_t)scan->names[tail] == length &&
            !memcmp(scan->names + tail - length, name, length * sizeof(wchar_t)))
            break;
        slot = (slot + 1u) & mask;
    }
    return slot;
}

static bool PackGrowIndex(PackScan *scan)
{
    if (scan->slotCount > SIZE_MAX / 2u / sizeof(size_t))
        return false;
    size_t next = scan->slotCount ? scan->slotCount * 2u : 16u;
    size_t *slots = PlatformAllocate(next * sizeof(*slots), true);
    if (!slots)
        return false;
    PlatformFree(scan->slots);
    scan->slots = slots;
    scan->slotCount = next;
    size_t end = scan->used;
    while (end)
    {
        size_t length = (size_t)scan->names[end - 1u];
        size_t begin = end - 1u - length;
        slots[PackSlot(scan, scan->names + begin, length)] = end;
        end = begin;
    }
    return true;
}

static bool PackAddName(PackScan *scan, const wchar_t *name, uint32_t length)
{
    size_t slot = 0u;
    if (scan->formatCount > 1u)
    {
        if (scan->slots)
        {
            slot = PackSlot(scan, name, length);
            if (scan->slots[slot])
                return true;
        }
        if (scan->count >= scan->slotCount - scan->slotCount / 4u)
        {
            if (!PackGrowIndex(scan))
                return false;
            slot = PackSlot(scan, name, length);
        }
    }
    if (scan->count == UINT32_MAX || scan->used > SIZE_MAX / sizeof(wchar_t) - length - 1u)
        return false;
    size_t needed = scan->used + length + 1u;
    if (needed > scan->capacity)
    {
        size_t capacity = scan->capacity ? scan->capacity * 2u : LAIUE_CONTENT_NAME_CAPACITY;
        if (capacity > SIZE_MAX / sizeof(wchar_t))
            capacity = needed;
        wchar_t *grown = PlatformReallocate(scan->names, capacity * sizeof(wchar_t), false);
        if (!grown)
            return false;
        scan->names = grown;
        scan->capacity = capacity;
    }
    memcpy(scan->names + scan->used, name, length * sizeof(wchar_t));
    scan->names[needed - 1u] = (wchar_t)length;
    scan->used = needed;
    if (scan->slots)
        scan->slots[slot] = needed;
    ++scan->count;
    return true;
}

static bool PackVisit(PackScan *scan, uint32_t directoryLength, uint32_t depth)
{
    /* Only the iterator is per level. Children reuse the path suffix and
     * the directory entry after the parent has consumed them. */
    PlatformDirectoryIterator iterator;
    if (!PlatformDirectoryOpen(&iterator, scan->path))
        return false;
    scan->path[directoryLength] = L'/';
    const uint32_t start = directoryLength + 1u;
    bool ok = true;
    while (ok && PlatformDirectoryNext(&iterator, &scan->entry))
    {
        wchar_t *name = scan->entry.name;
        if (scan->entry.isSymbolicLink || !scan->content->nameIsSafe(name))
            continue;
        uint32_t length = 0u;
        while (name[length])
            ++length;
        if (!scan->entry.isDirectory)
        {
            const size_t format = PackExtension(scan, name, &length);
            if (format == scan->formatCount)
                continue;
            if (scan->formatCount > 1u && format == scan->formatCount - 1u)
            {
                uint32_t stem = length;
                if (PackExtension(scan, name, &stem) < format)
                    length = stem;
            }
            name[length] = 0;
            if (!scan->content->nameIsSafe(name))
                continue;
        }
        const uint32_t relative = start - scan->root + length;
        if (relative >= LAIUE_CONTENT_NAME_CAPACITY)
            continue;
        memcpy(scan->path + start, name, (length + 1u) * sizeof(wchar_t));
        if (!scan->entry.isDirectory)
            ok = PackAddName(scan, scan->path + scan->root, relative);
        else if (depth + 1u < LAIUE_CONTENT_PATH_SEGMENT_MAX)
            ok = PackVisit(scan, start + length, depth + 1u);
    }
    ok = ok && !PlatformDirectoryFailed(&iterator);
    PlatformDirectoryClose(&iterator);
    return ok;
}

/* Each public record starts with name[LAIUE_CONTENT_NAME_CAPACITY].
 * Expand from the back so the unread compact prefix stays intact. */
static void *PackExpand(wchar_t *names, size_t used, uint32_t count, size_t stride)
{
    if (count > SIZE_MAX / stride)
        return NULL;
    unsigned char *entries = PlatformReallocate(names, count * stride, false);
    if (!entries)
        return NULL;
    const wchar_t *source = (const wchar_t *)entries;
    for (size_t i = count; i; --i)
    {
        size_t length = (size_t)source[--used];
        used -= length;
        size_t bytes = length * sizeof(wchar_t);
        unsigned char *entry = entries + (i - 1u) * stride;
        memmove(entry, source + used, bytes);
        memset(entry + bytes, 0, stride - bytes);
    }
    return entries;
}

static bool PackEnumerateResources(const LaiueContentServiceV1 *content,
                                   LaiueContentCatalog *catalog, uint32_t type,
                                   const wchar_t *const *formats, size_t formatCount, size_t stride,
                                   void **entries, uint32_t *count)
{
    *entries = NULL;
    *count = 0u;
    if (!content || !content->getActivePack || !content->buildPath || !content->nameIsSafe)
        return false;
    if (!catalog && content->defaultCatalog)
        catalog = content->defaultCatalog();
    if (!catalog)
        return false;
    wchar_t active[LAIUE_CONTENT_NAME_CAPACITY];
    if (!content->getActivePack(catalog, type, active, LAIUE_CONTENT_NAME_CAPACITY))
        return true;
    // A native directory may be longer than the common path buffer.
    // Leave room for a relative name even when the root fills the buffer.
    uint32_t capacity = LAIUE_PLATFORM_PATH_CAPACITY;
    PackScan *scan = NULL;
    for (;;)
    {
        scan = PlatformAllocate(
            sizeof(*scan) + (capacity + LAIUE_CONTENT_NAME_CAPACITY) * sizeof(wchar_t), true);
        if (!scan)
            return false;
        if (content->buildPath(catalog, type, active, NULL, scan->path, capacity))
            break;
        PlatformFree(scan);
        if (capacity == LAIUE_CONTENT_PATH_CAPACITY)
            return false;
        capacity = LAIUE_CONTENT_PATH_CAPACITY;
    }
    scan->content = content;
    scan->formats = formats;
    scan->formatCount = formatCount;
    uint32_t length = 0u;
    while (length < capacity && scan->path[length])
        ++length;
    scan->root = length + 1u;
    bool ok = length > 0u && length < capacity && PackVisit(scan, length, 0u);
    PlatformFree(scan->slots);
    if (ok && scan->count)
    {
        *entries = PackExpand(scan->names, scan->used, scan->count, stride);
        ok = *entries != NULL;
        if (ok)
            *count = scan->count;
    }
    if (!*entries)
        PlatformFree(scan->names);
    PlatformFree(scan);
    return ok;
}
