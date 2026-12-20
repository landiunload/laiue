#pragma once

#include "platform/system.h"

#define PLATFORM_JOURNAL_OK 0u
#define PLATFORM_JOURNAL_MISSING 1u
#define PLATFORM_JOURNAL_EXISTS 2u
#define PLATFORM_JOURNAL_BUSY 3u
#define PLATFORM_JOURNAL_ERROR 4u
#define PLATFORM_JOURNAL_UNCERTAIN 5u

/* Zero-initialize. One owner, no copying or simultaneous operations. Use a
 * trusted, stable parent directory on a local filesystem. POSIX locks are
 * advisory and all writers must use this interface. */
typedef struct PlatformJournalFile
{
    PlatformReadFile stream;
#if defined(_WIN32)
    uintptr_t retained;
#else
    uintptr_t directory;
#endif
} PlatformJournalFile;

/* UTF-8. Create exclusively or open an existing regular file without
 * truncating. A second writer fails immediately, even in this process. */
uint32_t PlatformJournalOpen(PlatformJournalFile *file, const char *path, bool create,
                             uint64_t *size);
bool PlatformJournalSize(PlatformJournalFile *file, uint64_t *size);

#if defined(_WIN32)
bool PlatformJournalRead(PlatformJournalFile *file, uint64_t offset, void *data, uint32_t bytes);
#else
static inline bool PlatformJournalRead(PlatformJournalFile *file, uint64_t offset, void *data,
                                       uint32_t bytes)
{
    uint32_t count = 0u;
    return file != NULL && PlatformFileReadAt(&file->stream, offset, data, bytes, &count) &&
           count == bytes;
}
#endif

/* Append is exact on success. A failure can leave an incomplete tail.
 * Call Sync before acknowledging a commit, and after recovery on reopen. */
bool PlatformJournalAppend(PlatformJournalFile *file, const void *data, uint32_t bytes);
bool PlatformJournalSync(PlatformJournalFile *file);
void PlatformJournalClose(PlatformJournalFile *file);

/* Retain a positional reader for a stable prefix without reopening a path. */
bool PlatformJournalRetain(PlatformJournalFile *file, PlatformJournalFile *reader);
/* Publish a closed, synced sibling without replacing a destination. */
uint32_t PlatformJournalPublish(const char *temporary, const char *path);
