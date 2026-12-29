#pragma once
#include "platform/system.h"
#include "read_window/read_window.h"

/* Shared by the file_reader provider and audio's built-in local-file path.
 * No runtime service lookup or dependency between their shared libraries. */
typedef struct PlatformFileSource
{
    PlatformReadFile file;
    LaiueReadWindowV1 window;
} PlatformFileSource;

static inline uint32_t PlatformFileSourceRead(void *context, uint64_t offset, void *bytes,
                                              uint32_t count)
{
    uint32_t read = 0u;
    return PlatformFileReadAt((PlatformReadFile *)context, offset, bytes, count, &read) &&
           read == count;
}

static inline void PlatformFileSourceClose(void *context)
{
    PlatformFileSource *source = (PlatformFileSource *)context;
    if (source)
    {
        PlatformFileClose(&source->file);
        PlatformFree(source);
    }
}

/* An embedded source stays at a fixed address. Its owner closes source->file. */
static inline bool PlatformFileSourceInit(PlatformFileSource *source, const char *path,
                                          void *storage, uint32_t capacity)
{
    source->file = (PlatformReadFile){0};
    uint64_t size = 0u;
    if (!PlatformFileOpenRead(path, &source->file, &size))
        return false;
    if (LaiueReadWindowInit(&source->window, &source->file, PlatformFileSourceRead, size, storage,
                            capacity))
        return true;
    PlatformFileClose(&source->file);
    return false;
}

static inline PlatformFileSource *PlatformFileSourceOpen(const char *path, uint32_t capacity,
                                                         bool *outOfMemory)
{
    *outOfMemory = false;
    if (!path || capacity > UINT32_MAX - sizeof(PlatformFileSource))
        return NULL;
    PlatformFileSource *source = PlatformAllocate(sizeof(*source) + capacity, false);
    if (!source)
    {
        *outOfMemory = true;
        return NULL;
    }
    if (!PlatformFileSourceInit(source, path, source + 1, capacity))
    {
        PlatformFree(source);
        return NULL;
    }
    return source;
}

static inline uint32_t PlatformFileSourceReadAt(void *context, uint64_t offset, void *bytes,
                                                uint32_t count)
{
    PlatformFileSource *source = (PlatformFileSource *)context;
    return source && LaiueReadWindowReadAt(&source->window, offset, bytes, count);
}
