#include "platform/journal_io.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

static bool LocalPath(const char *path, wchar_t *wide)
{
    uint32_t length = 0u;
    while (length < LAIUE_PLATFORM_PATH_CAPACITY * 4u && path[length] != '\0')
        ++length;
    if (length == 0u || length == LAIUE_PLATFORM_PATH_CAPACITY * 4u ||
        !PlatformUtf8ToWide(path, length, wide, LAIUE_PLATFORM_PATH_CAPACITY, NULL))
        return false;
    /* Reject UNC, device namespaces and alternate data streams. */
    if ((wide[0] == L'\\' || wide[0] == L'/') && (wide[1] == L'\\' || wide[1] == L'/'))
        return false;
    const bool drive = wide[1] == L':' && ((wide[0] >= L'A' && wide[0] <= L'Z') ||
                                           (wide[0] >= L'a' && wide[0] <= L'z'));
    for (uint32_t i = drive ? 2u : 0u; wide[i] != L'\0'; ++i)
        if (wide[i] == L':')
            return false;
    const wchar_t root[] = {wide[0], L':', L'\\', L'\0'};
    return GetDriveTypeW(drive ? root : NULL) != DRIVE_REMOTE;
}

bool PlatformJournalSize(PlatformJournalFile *file, uint64_t *size)
{
    if (size == NULL)
        return false;
    *size = 0u;
    LARGE_INTEGER length;
    if (file == NULL || !file->stream.opaque[0] ||
        !GetFileSizeEx((HANDLE)file->stream.opaque[0], &length) || length.QuadPart < 0)
        return false;
    *size = (uint64_t)length.QuadPart;
    return true;
}

uint32_t PlatformJournalOpen(PlatformJournalFile *file, const char *path, bool create,
                             uint64_t *size)
{
    if (size == NULL)
        return PLATFORM_JOURNAL_ERROR;
    *size = 0u;
    wchar_t wide[LAIUE_PLATFORM_PATH_CAPACITY];
    if (file == NULL || file->stream.opaque[0] != 0u || path == NULL || !LocalPath(path, wide))
        return PLATFORM_JOURNAL_ERROR;
    HANDLE handle = CreateFileW(wide, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, NULL,
                                create ? CREATE_NEW : OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (handle == INVALID_HANDLE_VALUE)
    {
        switch (GetLastError())
        {
        case ERROR_FILE_NOT_FOUND:
        case ERROR_PATH_NOT_FOUND:
            return PLATFORM_JOURNAL_MISSING;
        case ERROR_FILE_EXISTS:
        case ERROR_ALREADY_EXISTS:
            return PLATFORM_JOURNAL_EXISTS;
        case ERROR_SHARING_VIOLATION:
        case ERROR_LOCK_VIOLATION:
            return PLATFORM_JOURNAL_BUSY;
        default:
            return PLATFORM_JOURNAL_ERROR;
        }
    }
    BY_HANDLE_FILE_INFORMATION info;
    file->stream.opaque[0] = (uintptr_t)handle;
    if (GetFileType(handle) != FILE_TYPE_DISK || !GetFileInformationByHandle(handle, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0u ||
        !PlatformJournalSize(file, size))
    {
        PlatformJournalClose(file);
        return PLATFORM_JOURNAL_ERROR;
    }
    return PLATFORM_JOURNAL_OK;
}

bool PlatformJournalAppend(PlatformJournalFile *file, const void *data, uint32_t bytes)
{
    if (file == NULL || !file->stream.opaque[0] || (bytes != 0u && data == NULL))
        return false;
    uint32_t done = 0u;
    while (done < bytes)
    {
        /* Synchronous handle. The special EOF offset appends atomically,
         * independent of the file position left by PlatformFileReadAt. */
        OVERLAPPED end = {0};
        end.Offset = MAXDWORD;
        end.OffsetHigh = MAXDWORD;
        DWORD written = 0u;
        const DWORD part = bytes - done > 0x7ffff000u ? 0x7ffff000u : bytes - done;
        if (!WriteFile((HANDLE)file->stream.opaque[0], (const uint8_t *)data + done, part, &written,
                       &end) ||
            written == 0u)
            return false;
        done += written;
    }
    return true;
}

bool PlatformJournalSync(PlatformJournalFile *file)
{
    return file != NULL && file->stream.opaque[0] != 0u &&
           FlushFileBuffers((HANDLE)file->stream.opaque[0]) != FALSE;
}

void PlatformJournalClose(PlatformJournalFile *file)
{
    if (file != NULL)
        PlatformFileClose(&file->stream);
}
