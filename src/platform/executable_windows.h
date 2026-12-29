#pragma once

#include "platform/system.h"
#include <windows.h>
#include <stdbool.h>
#include <wchar.h>

static inline bool AbsoluteExecutable(const wchar_t *path)
{
    if (path == NULL)
        return false;
    if ((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z'))
        return path[1] == L':' && (path[2] == L'\\' || path[2] == L'/');
    return path[0] == L'\\' && path[1] == L'\\' && path[2] != L'\0' && path[2] != L'.' &&
           path[2] != L'?';
}

/* Even when a caller redirects a stream, unrelated inheritable handles
 * in the process must never reach the child. Keep handles live until spawn. */
static inline LPPROC_THREAD_ATTRIBUTE_LIST ExecutableHandles(HANDLE *handles, size_t count)
{
    SIZE_T bytes = 0u;
    InitializeProcThreadAttributeList(NULL, 1u, 0u, &bytes);
    if (!bytes)
        return NULL;
    LPPROC_THREAD_ATTRIBUTE_LIST list = PlatformAllocate(bytes, false);
    if (list && InitializeProcThreadAttributeList(list, 1u, 0u, &bytes))
    {
        if (UpdateProcThreadAttribute(list, 0u, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, (void *)handles,
                                      count * sizeof(*handles), NULL, NULL))
            return list;
        DeleteProcThreadAttributeList(list);
    }
    PlatformFree(list);
    return NULL;
}

static inline void ReleaseExecutableHandles(LPPROC_THREAD_ATTRIBUTE_LIST list)
{
    if (list)
    {
        DeleteProcThreadAttributeList(list);
        PlatformFree(list);
    }
}
