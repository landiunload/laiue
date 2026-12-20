#include "platform/worker.h"
#include "platform/system.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <string.h>

#define WORKER_HANDLE_DIGITS (sizeof(uintptr_t) * 2u)

static bool AbsoluteExecutable(const wchar_t *path)
{
    if (path == NULL)
        return false;
    if ((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z'))
        return path[1] == L':' && (path[2] == L'\\' || path[2] == L'/');
    return path[0] == L'\\' && path[1] == L'\\' && path[2] != L'\0' && path[2] != L'.' &&
           path[2] != L'?';
}

static uint32_t LaunchWorker(const wchar_t *executable, HANDLE mapping,
                             PROCESS_INFORMATION *process)
{
    /* Pass only the numeric, process-local handle in argv. Neither the
     * executable path nor any request data is parsed as command text. */
    static const wchar_t prefix[] = L"laiue-worker ";
    wchar_t command[sizeof(prefix) / sizeof(*prefix) + WORKER_HANDLE_DIGITS];
    memcpy(command, prefix, sizeof(prefix));
    size_t index = sizeof(command) / sizeof(*command) - 1u;
    command[index] = L'\0';
    uintptr_t value = (uintptr_t)mapping;
    for (size_t digit = 0u; digit < WORKER_HANDLE_DIGITS; ++digit)
    {
        command[--index] = L"0123456789abcdef"[value & 15u];
        value >>= 4u;
    }

    SIZE_T bytes = 0u;
    InitializeProcThreadAttributeList(NULL, 1u, 0u, &bytes);
    if (bytes == 0u)
        return PLATFORM_WORKER_IO_ERROR;
    STARTUPINFOEXW startup = {0};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESHOWWINDOW;
    startup.StartupInfo.wShowWindow = SW_HIDE;
    startup.lpAttributeList = PlatformAllocate(bytes, false);
    if (startup.lpAttributeList == NULL)
        return PLATFORM_WORKER_IO_ERROR;
    uint32_t status = PLATFORM_WORKER_IO_ERROR;
    if (InitializeProcThreadAttributeList(startup.lpAttributeList, 1u, 0u, &bytes))
    {
        if (UpdateProcThreadAttribute(startup.lpAttributeList, 0u,
                                      PROC_THREAD_ATTRIBUTE_HANDLE_LIST, (void *)&mapping,
                                      sizeof(mapping), NULL, NULL))
        {
            const DWORD flags = EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW;
            status = CreateProcessW(executable, command, NULL, NULL, TRUE, flags, NULL, NULL,
                                    &startup.StartupInfo, process)
                         ? PLATFORM_WORKER_OK
                         : PLATFORM_WORKER_LAUNCH_FAILED;
        }
        DeleteProcThreadAttributeList(startup.lpAttributeList);
    }
    PlatformFree(startup.lpAttributeList);
    return status;
}

static uint32_t WaitForWorker(HANDLE process, uint32_t timeoutMs)
{
    const DWORD wait = WaitForSingleObject(process, timeoutMs);
    if (wait != WAIT_OBJECT_0)
    {
        /* Termination is asynchronous. The child may also have exited in
         * the interval between the timeout and TerminateProcess. */
        const DWORD reapTimeout = TerminateProcess(process, 1u) ? INFINITE : 0u;
        if (WaitForSingleObject(process, reapTimeout) != WAIT_OBJECT_0)
            return PLATFORM_WORKER_IO_ERROR;
        return wait == WAIT_TIMEOUT ? PLATFORM_WORKER_TIMEOUT : PLATFORM_WORKER_IO_ERROR;
    }
    DWORD code;
    if (!GetExitCodeProcess(process, &code))
        return PLATFORM_WORKER_IO_ERROR;
    return code == 0u ? PLATFORM_WORKER_OK : PLATFORM_WORKER_FAILED;
}

uint32_t PlatformWorkerRun(const wchar_t *executable, uint32_t timeoutMs,
                           PlatformWorkerPacket *packet)
{
    if (!AbsoluteExecutable(executable))
        return PLATFORM_WORKER_LAUNCH_FAILED;
    SECURITY_ATTRIBUTES security = {sizeof(security), NULL, TRUE};
    HANDLE mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, &security, PAGE_READWRITE, 0u,
                                        sizeof(*packet), NULL);
    if (mapping == NULL)
        return PLATFORM_WORKER_IO_ERROR;
    PlatformWorkerPacket *exchange =
        MapViewOfFile(mapping, FILE_MAP_WRITE, 0u, 0u, sizeof(*packet));
    if (exchange == NULL)
    {
        CloseHandle(mapping);
        return PLATFORM_WORKER_IO_ERROR;
    }
    *exchange = *packet;
    PROCESS_INFORMATION process;
    uint32_t status = LaunchWorker(executable, mapping, &process);
    CloseHandle(mapping);
    if (status == PLATFORM_WORKER_OK)
    {
        CloseHandle(process.hThread);
        status = WaitForWorker(process.hProcess, timeoutMs);
        CloseHandle(process.hProcess);
        if (status == PLATFORM_WORKER_OK)
            *packet = *exchange;
    }
    UnmapViewOfFile(exchange);
    return status;
}

static HANDLE ParseWorkerHandle(const char *text)
{
    uintptr_t value = 0u;
    for (size_t i = 0u; i < WORKER_HANDLE_DIGITS; ++i)
    {
        const char c = text[i];
        value <<= 4u;
        if (c >= '0' && c <= '9')
            value |= (uintptr_t)(c - '0');
        else if (c >= 'a' && c <= 'f')
            value |= (uintptr_t)(c - 'a' + 10);
        else
            return NULL;
    }
    return text[WORKER_HANDLE_DIGITS] == '\0' ? (HANDLE)value : NULL;
}

uint32_t PlatformWorkerServe(int argc, char **argv, PlatformWorkerHandler handler, void *context)
{
    if (argc != 2 || argv == NULL || argv[1] == NULL || handler == NULL)
        return PLATFORM_WORKER_PROTOCOL;
    HANDLE mapping = ParseWorkerHandle(argv[1]);
    DWORD flags;
    if (mapping == NULL || mapping == INVALID_HANDLE_VALUE ||
        !GetHandleInformation(mapping, &flags) || (flags & HANDLE_FLAG_INHERIT) == 0u)
        return PLATFORM_WORKER_PROTOCOL;
    PlatformWorkerPacket *exchange =
        MapViewOfFile(mapping, FILE_MAP_WRITE, 0u, 0u, sizeof(*exchange));
    CloseHandle(mapping);
    if (exchange == NULL)
        return PLATFORM_WORKER_PROTOCOL;
    const UINT mode = GetErrorMode();
    SetErrorMode(mode | SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    handler(exchange, context);
    SetErrorMode(mode);
    UnmapViewOfFile(exchange);
    return PLATFORM_WORKER_OK;
}
