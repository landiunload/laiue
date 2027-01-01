#include "content/content_loader.h"

#include "platform/system.h"

#include <string.h>

#define PATH_BYTES (LAIUE_PLATFORM_PATH_CAPACITY * 4u)
static const uint32_t READ_CHUNK = 256u * 1024u;

/* The exact UTF-8 path follows the record in the same allocation. */
typedef struct ContentRead
{
    uint64_t order;
    uint64_t size;
    uint8_t *bytes;
    uint32_t pathLength;
    uint32_t references;
    uint32_t status;
} ContentRead;

typedef struct ContentTicket
{
    ContentRead *read;
    uint64_t id;
    uint32_t priority;
    /* slot is a permutation of all indices. The first count entries map
     * live positions to stable tickets, the rest form a free stack.
     * Each live ticket remembers its position for constant-time removal. */
    uint16_t slot;
    uint16_t position;
} ContentTicket;

_Static_assert(LAIUE_CONTENT_LOADER_MAX_CAPACITY <= UINT16_MAX, "ticket indices must fit");

struct LaiueContentLoader
{
    PlatformMutex mutex;
    PlatformConditionVariable work;
    PlatformThread thread;
    bool stopping;
    ContentTicket *tickets;
    uint32_t capacity;
    uint32_t count;
    uint64_t sequence;
    uint64_t remaining;
    ContentRead *active;

    /* Private root snapshot: no waiting for another catalog's active.txt
     * writes during submission. Only the reader touches parentPath. */
    LaiueContentCatalog *catalog;
    uint32_t rootBytes;
    wchar_t wide[LAIUE_PLATFORM_PATH_CAPACITY];
    char path[PATH_BYTES];
    char parentPath[PATH_BYTES];
};

static void DropRead(LaiueContentLoader *loader, ContentRead *read)
{
    loader->remaining += read->size;
    PlatformFree(read->bytes);
    PlatformFree(read);
}

static const ContentTicket *TicketAt(const LaiueContentLoader *loader, uint32_t position)
{
    return &loader->tickets[loader->tickets[position].slot];
}

/* Selection considers each ticket, so cancelling a high-priority duplicate
 * immediately restores the priority of the remaining callers. */
static ContentRead *NextRead(const LaiueContentLoader *loader)
{
    const ContentTicket *best = NULL;
    for (uint32_t i = 0u; i < loader->count; ++i)
    {
        const ContentTicket *ticket = TicketAt(loader, i);
        if (ticket->read->status != LAIUE_CONTENT_LOAD_PENDING)
            continue;
        if (best == NULL || ticket->priority > best->priority ||
            (ticket->priority == best->priority && ticket->read->order < best->read->order))
            best = ticket;
    }
    return best != NULL ? best->read : NULL;
}

/* The caller chooses and owns the root. Reject links below it before
 * opening the final component, which PlatformFileOpenRead checks itself. */
static bool CheckParents(LaiueContentLoader *loader, const char *path, uint32_t length)
{
    memcpy(loader->parentPath, path, length);
    for (uint32_t i = loader->rootBytes + 1u; i < length; ++i)
    {
        if (path[i] != '/')
            continue;
        loader->parentPath[i] = '\0';
        PlatformPathInformation info;
        if (!PlatformGetPathInformationUtf8(loader->parentPath, &info) || !info.exists ||
            !info.isDirectory || info.isSymbolicLink)
            return false;
        loader->parentPath[i] = '/';
    }
    return true;
}

static uint32_t ReadPayload(LaiueContentLoader *loader, PlatformReadFile *file, uint64_t size,
                            uint8_t **bytes)
{
    for (uint64_t offset = 0u; offset < size;)
    {
        PlatformMutexLock(&loader->mutex);
        const bool cancelled = loader->stopping || loader->active->references == 0u;
        const uint64_t remaining = loader->remaining;
        PlatformMutexUnlock(&loader->mutex);
        if (cancelled)
            return LAIUE_CONTENT_LOAD_INVALID;
        /* Only the reader can reduce the available budget. A release while
         * the file is in flight can only increase it. */
        if (offset == 0u)
        {
            if (size > remaining || size > SIZE_MAX)
                return LAIUE_CONTENT_LOAD_LIMIT;
            *bytes = PlatformAllocate((size_t)size, false);
            if (*bytes == NULL)
                return LAIUE_CONTENT_LOAD_OUT_OF_MEMORY;
        }
        uint32_t count = size - offset > READ_CHUNK ? READ_CHUNK : (uint32_t)(size - offset);
        uint32_t received = 0u;
        if (!PlatformFileReadAt(file, offset, *bytes + offset, count, &received) ||
            received != count)
            return LAIUE_CONTENT_LOAD_IO_ERROR;
        offset += count;
    }
    return LAIUE_CONTENT_LOAD_OK;
}

static uint32_t Reader(void *context)
{
    LaiueContentLoader *loader = context;
    PlatformMutexLock(&loader->mutex);
    while (!loader->stopping)
    {
        ContentRead *read = NextRead(loader);
        if (read == NULL)
        {
            PlatformConditionVariableWait(&loader->work, &loader->mutex);
            continue;
        }
        loader->active = read;
        PlatformMutexUnlock(&loader->mutex);

        const char *path = (const char *)(read + 1);
        PlatformReadFile file = {0};
        uint8_t *bytes = NULL;
        uint64_t size = 0u;
        uint32_t status = LAIUE_CONTENT_LOAD_IO_ERROR;
        if (CheckParents(loader, path, read->pathLength) &&
            PlatformFileOpenRead(path, &file, &size))
        {
            status = ReadPayload(loader, &file, size, &bytes);
            PlatformFileClose(&file);
        }

        PlatformMutexLock(&loader->mutex);
        loader->active = NULL;
        if (status == LAIUE_CONTENT_LOAD_OK)
        {
            read->bytes = bytes;
            read->size = size;
            loader->remaining -= size;
        }
        else
            PlatformFree(bytes);
        read->status = status;
        if (read->references == 0u)
            DropRead(loader, read);
    }
    PlatformMutexUnlock(&loader->mutex);
    return 0u;
}

LaiueContentLoader *LaiueContentLoaderCreate(LaiueContentCatalog *catalog, uint32_t capacity,
                                             uint64_t byteBudget)
{
    if (catalog == NULL || capacity == 0u || capacity > LAIUE_CONTENT_LOADER_MAX_CAPACITY ||
        byteBudget == 0u)
        return NULL;
    LaiueContentLoader *loader = PlatformAllocate(sizeof(*loader), true);
    if (loader == NULL)
        return NULL;
    loader->capacity = capacity;
    loader->remaining = byteBudget;
    if (!LaiueContentCatalogGetRoot(catalog, loader->wide, LAIUE_PLATFORM_PATH_CAPACITY) ||
        !PlatformWideToUtf8(loader->wide, loader->path, PATH_BYTES, &loader->rootBytes))
        goto fail;
    loader->catalog = LaiueContentCatalogCreate(loader->wide);
    loader->tickets = PlatformAllocate(capacity * sizeof(*loader->tickets), true);
    if (loader->tickets == NULL || loader->catalog == NULL ||
        !PlatformMutexInitialize(&loader->mutex))
        goto fail;
    for (uint32_t i = 0u; i < capacity; ++i)
        loader->tickets[i].slot = (uint16_t)i;
    if (PlatformConditionVariableInitialize(&loader->work))
    {
        if (PlatformThreadStart(&loader->thread, Reader, loader))
            return loader;
        PlatformConditionVariableDestroy(&loader->work);
    }
    PlatformMutexDestroy(&loader->mutex);
fail:
    LaiueContentCatalogDestroy(loader->catalog);
    PlatformFree(loader->tickets);
    PlatformFree(loader);
    return NULL;
}

void LaiueContentLoaderDestroy(LaiueContentLoader *loader)
{
    if (loader == NULL)
        return;
    PlatformMutexLock(&loader->mutex);
    loader->stopping = true;
    PlatformConditionVariableWakeOne(&loader->work);
    PlatformMutexUnlock(&loader->mutex);
    PlatformThreadJoin(&loader->thread);
    for (uint32_t i = 0u; i < loader->count; ++i)
    {
        ContentRead *read = TicketAt(loader, i)->read;
        if (--read->references == 0u)
            DropRead(loader, read);
    }
    PlatformConditionVariableDestroy(&loader->work);
    PlatformMutexDestroy(&loader->mutex);
    LaiueContentCatalogDestroy(loader->catalog);
    PlatformFree(loader->tickets);
    PlatformFree(loader);
}

static uint32_t Enqueue(LaiueContentLoader *loader, LaiueContentType type, const wchar_t *name,
                        const wchar_t *resource, uint32_t priority, uint64_t *ticket)
{
    const bool built =
        resource != NULL
            ? LaiueContentCatalogBuildResourcePath(loader->catalog, type, name, resource, NULL,
                                                   loader->wide, LAIUE_PLATFORM_PATH_CAPACITY)
            : LaiueContentCatalogBuildPath(loader->catalog, type, name, NULL, loader->wide,
                                           LAIUE_PLATFORM_PATH_CAPACITY);
    uint32_t length = 0u;
    if (!built || !PlatformWideToUtf8(loader->wide, loader->path, PATH_BYTES, &length))
        return LAIUE_CONTENT_LOAD_INVALID;

    if (loader->count == loader->capacity)
        return LAIUE_CONTENT_LOAD_FULL;
    ContentRead *read = NULL;
    for (uint32_t i = 0u; i < loader->count; ++i)
    {
        ContentRead *current = TicketAt(loader, i)->read;
        if (current->pathLength == length && memcmp(current + 1, loader->path, length) == 0)
        {
            read = current;
            break;
        }
    }
    if (read == NULL)
    {
        read = PlatformAllocate(sizeof(*read) + length + 1u, true);
        if (read == NULL)
            return LAIUE_CONTENT_LOAD_OUT_OF_MEMORY;
        memcpy(read + 1, loader->path, length + 1u);
        read->pathLength = length;
        read->status = LAIUE_CONTENT_LOAD_PENDING;
        read->order = loader->sequence;
        PlatformConditionVariableWakeOne(&loader->work);
    }
    const uint16_t index = loader->tickets[loader->count].slot;
    ContentTicket *slot = &loader->tickets[index];
    slot->position = (uint16_t)loader->count;
    ++loader->count;
    ++read->references;
    slot->read = read;
    slot->priority = priority;
    loader->sequence += LAIUE_CONTENT_LOADER_MAX_CAPACITY;
    if (loader->sequence == 0u)
        loader->sequence = LAIUE_CONTENT_LOADER_MAX_CAPACITY;
    slot->id = loader->sequence + index;
    *ticket = slot->id;
    return LAIUE_CONTENT_LOAD_OK;
}

uint32_t LaiueContentLoaderRequest(LaiueContentLoader *loader, uint32_t type,
                                   const wchar_t *packName, const wchar_t *resourcePath,
                                   uint32_t priority, uint64_t *ticket)
{
    if (loader == NULL || packName == NULL || ticket == NULL || type >= LAIUE_CONTENT_TYPE_COUNT ||
        LaiueContentTypeIsPack((LaiueContentType)type) != (resourcePath != NULL))
        return LAIUE_CONTENT_LOAD_INVALID;
    PlatformMutexLock(&loader->mutex);
    const uint32_t status =
        Enqueue(loader, (LaiueContentType)type, packName, resourcePath, priority, ticket);
    PlatformMutexUnlock(&loader->mutex);
    return status;
}

static ContentTicket *FindTicket(const LaiueContentLoader *loader, uint64_t ticket)
{
    const uint32_t index = (uint32_t)(ticket % LAIUE_CONTENT_LOADER_MAX_CAPACITY);
    if (ticket == 0u || index >= loader->capacity || loader->tickets[index].id != ticket)
        return NULL;
    return &loader->tickets[index];
}

uint32_t LaiueContentLoaderPoll(LaiueContentLoader *loader, uint64_t ticket, const uint8_t **bytes,
                                uint64_t *size)
{
    if (bytes != NULL)
        *bytes = NULL;
    if (size != NULL)
        *size = 0u;
    if (loader == NULL || bytes == NULL || size == NULL)
        return LAIUE_CONTENT_LOAD_INVALID;
    PlatformMutexLock(&loader->mutex);
    const ContentTicket *slot = FindTicket(loader, ticket);
    const uint32_t status = slot == NULL ? LAIUE_CONTENT_LOAD_INVALID : slot->read->status;
    if (status == LAIUE_CONTENT_LOAD_OK)
    {
        *bytes = slot->read->bytes;
        *size = slot->read->size;
    }
    PlatformMutexUnlock(&loader->mutex);
    return status;
}

uint32_t LaiueContentLoaderRelease(LaiueContentLoader *loader, uint64_t ticket)
{
    if (loader == NULL)
        return LAIUE_CONTENT_LOAD_INVALID;
    PlatformMutexLock(&loader->mutex);
    ContentTicket *slot = FindTicket(loader, ticket);
    if (slot != NULL)
    {
        ContentRead *read = slot->read;
        /* Only the index moves when filling a hole. All other ids stay valid. */
        --loader->count;
        if (slot->position != loader->count)
        {
            const uint16_t last = loader->tickets[loader->count].slot;
            loader->tickets[slot->position].slot = last;
            loader->tickets[last].position = slot->position;
            loader->tickets[loader->count].slot =
                (uint16_t)(ticket % LAIUE_CONTENT_LOADER_MAX_CAPACITY);
        }
        slot->read = NULL;
        slot->id = 0u;
        if (--read->references == 0u && loader->active != read)
            DropRead(loader, read);
    }
    PlatformMutexUnlock(&loader->mutex);
    return slot != NULL ? LAIUE_CONTENT_LOAD_OK : LAIUE_CONTENT_LOAD_INVALID;
}
