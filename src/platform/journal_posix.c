#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1
#endif

#include "platform/journal_io.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <sys/mount.h>
#else
#include <sys/vfs.h>
#endif

static bool LocalVolume(int fd)
{
    struct statfs volume;
    if (fstatfs(fd, &volume) != 0)
        return false;
#if defined(__APPLE__)
    return (volume.f_flags & MNT_LOCAL) != 0u;
#else
    /* Linux has no MNT_LOCAL. Reject common network filesystems by their
     * statfs IDs. A local backing store still has to be chosen by the owner
     * (e.g. FUSE and stacked mounts need not expose their backing volume). */
    switch ((uint32_t)volume.f_type)
    {
    case 0x6969u:     /* NFS */
    case 0x517bu:     /* SMB */
    case 0xff534d42u: /* CIFS */
    case 0xfe534d42u: /* SMB2 */
    case 0x01021997u: /* 9P */
    case 0x00c36400u: /* Ceph */
    case 0x5346414fu: /* AFS */
    case 0x73757245u: /* Coda */
        return false;
    default:
        return true;
    }
#endif
}

static int OpenParent(const char *path, const char **name)
{
    union
    {
        wchar_t wide[LAIUE_PLATFORM_PATH_CAPACITY];
        char directory[LAIUE_PLATFORM_PATH_CAPACITY * 4u];
    } scratch;
    const size_t length = strnlen(path, sizeof(scratch.directory));
    if (length == 0u || length == sizeof(scratch.directory) || path[length - 1u] == '/' ||
        !PlatformUtf8ToWide(path, (uint32_t)length, scratch.wide, LAIUE_PLATFORM_PATH_CAPACITY,
                            NULL))
    {
        errno = EINVAL;
        return -1;
    }
    const char *slash = strrchr(path, '/');
    *name = slash == NULL ? path : slash + 1;
    if (slash != NULL)
    {
        const size_t prefix = (size_t)(*name - path);
        memcpy(scratch.directory, path, prefix);
        scratch.directory[prefix] = '\0';
    }
    int parent;
    do
    {
        parent = open(slash == NULL ? "." : scratch.directory, O_RDONLY | O_CLOEXEC | O_DIRECTORY);
    } while (parent < 0 && errno == EINTR);
    return parent;
}

bool PlatformJournalSize(PlatformJournalFile *file, uint64_t *size)
{
    if (size == NULL)
        return false;
    *size = 0u;
    if (file == NULL || file->stream.opaque[0] == 0u)
        return false;
    struct stat status;
    int result;
    do
    {
        result = fstat((int)(file->stream.opaque[0] - 1u), &status);
    } while (result < 0 && errno == EINTR);
    if (result != 0 || !S_ISREG(status.st_mode) || status.st_size < 0)
        return false;
    *size = (uint64_t)status.st_size;
    return true;
}

uint32_t PlatformJournalOpen(PlatformJournalFile *file, const char *path, bool create,
                             uint64_t *size)
{
    if (size == NULL)
        return PLATFORM_JOURNAL_ERROR;
    *size = 0u;
    if (file == NULL || file->stream.opaque[0] != 0u || path == NULL)
        return PLATFORM_JOURNAL_ERROR;
    const char *name = NULL;
    const int parent = OpenParent(path, &name);
    if (parent < 0)
        return errno == ENOENT ? PLATFORM_JOURNAL_MISSING : PLATFORM_JOURNAL_ERROR;
    if (!LocalVolume(parent))
    {
        close(parent);
        return PLATFORM_JOURNAL_ERROR;
    }
    const int flags = O_RDWR | O_APPEND | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW | O_NOCTTY |
                      (create ? O_CREAT | O_EXCL : 0);
    int fd;
    do
    {
        fd = openat(parent, name, flags, 0600);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0)
    {
        const int error = errno;
        close(parent);
        if (error == ENOENT)
            return PLATFORM_JOURNAL_MISSING;
        return error == EEXIST ? PLATFORM_JOURNAL_EXISTS : PLATFORM_JOURNAL_ERROR;
    }
    file->directory = (uintptr_t)parent + 1u;
    file->stream.opaque[0] = (uintptr_t)fd + 1u;
    /* flock belongs to the open file description, unlike process-wide
     * F_SETLK. A second open in the same process must also lose this race. */
    int result;
    do
    {
        result = flock(fd, LOCK_EX | LOCK_NB);
    } while (result < 0 && errno == EINTR);
    const bool busy = result < 0 && errno == EWOULDBLOCK;
    if (result < 0 || !LocalVolume(fd) || !PlatformJournalSize(file, size))
    {
        PlatformJournalClose(file);
        return busy ? PLATFORM_JOURNAL_BUSY : PLATFORM_JOURNAL_ERROR;
    }
    return PLATFORM_JOURNAL_OK;
}

bool PlatformJournalRead(PlatformJournalFile *file, uint64_t offset, void *data, uint32_t bytes)
{
    uint32_t count = 0u;
    return file != NULL && PlatformFileReadAt(&file->stream, offset, data, bytes, &count) &&
           count == bytes;
}

bool PlatformJournalAppend(PlatformJournalFile *file, const void *data, uint32_t bytes)
{
    if (file == NULL || file->stream.opaque[0] == 0u || (bytes != 0u && data == NULL))
        return false;
    const int fd = (int)(file->stream.opaque[0] - 1u);
    uint32_t done = 0u;
    while (done < bytes)
    {
        const uint32_t part = bytes - done > 0x7ffff000u ? 0x7ffff000u : bytes - done;
        const ssize_t count = write(fd, (const uint8_t *)data + done, part);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return false;
        done += (uint32_t)count;
    }
    return true;
}

bool PlatformJournalSync(PlatformJournalFile *file)
{
    if (file == NULL || file->stream.opaque[0] == 0u)
        return false;
    const int fd = (int)(file->stream.opaque[0] - 1u);
    int result;
    do
    {
#if defined(__APPLE__)
        result = fcntl(fd, F_FULLFSYNC);
#else
        result = fsync(fd);
#endif
    } while (result < 0 && errno == EINTR);
    if (result != 0)
        return false;
    /* A previous creator may have died before syncing the new directory
     * entry. Pin its parent via openat and sync it even on first recovery. */
    if (file->directory != 0u)
    {
        const int parent = (int)(file->directory - 1u);
        do
        {
            result = fsync(parent);
        } while (result < 0 && errno == EINTR);
        if (result != 0)
            return false;
        close(parent);
        file->directory = 0u;
    }
    return true;
}

void PlatformJournalClose(PlatformJournalFile *file)
{
    if (file == NULL)
        return;
    PlatformFileClose(&file->stream);
    if (file->directory != 0u)
    {
        close((int)(file->directory - 1u));
        file->directory = 0u;
    }
}

bool PlatformJournalRetain(PlatformJournalFile *file, PlatformJournalFile *reader)
{
    /* pread does not share a cursor. The duplicate also retains flock. */
    int fd;
    do
    {
        fd = fcntl((int)(file->stream.opaque[0] - 1u), F_DUPFD_CLOEXEC, 0);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0)
        return false;
    reader->stream.opaque[0] = (uintptr_t)fd + 1u;
    return true;
}

uint32_t PlatformJournalPublish(const char *temporary, const char *path)
{
    const char *name = NULL;
    const int parent = OpenParent(path, &name);
    if (parent < 0)
        return PLATFORM_JOURNAL_ERROR;
    /* linkat creates exclusively even if another publisher wins a race. */
    uint32_t status;
    if (linkat(AT_FDCWD, temporary, parent, name, 0) != 0)
        status = errno == EEXIST ? PLATFORM_JOURNAL_EXISTS : PLATFORM_JOURNAL_ERROR;
    else
    {
        const int removed = unlink(temporary);
        int result;
        do
        {
            result = fsync(parent);
        } while (result < 0 && errno == EINTR);
        status = removed == 0 && result == 0 ? PLATFORM_JOURNAL_OK : PLATFORM_JOURNAL_UNCERTAIN;
    }
    close(parent);
    return status;
}
