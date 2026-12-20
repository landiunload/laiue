#include "platform/worker.h"
#include "platform/system.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <string.h>

#define WORKER_HANDLE_DIGITS (sizeof(uintptr_t) * 2u)

/* One-shot workers inherit just the first handle. Persistent workers also
 * inherit the three events and a wait-only handle to their parent. */
enum WorkerHandle
{
    WORKER_MAPPING,
    WORKER_REQUEST,
    WORKER_REPLY,
    WORKER_STOP,
    WORKER_PARENT,
    WORKER_HANDLE_COUNT
};

struct PlatformWorkerSession
{
    HANDLE process;
    HANDLE request;
    HANDLE reply;
    HANDLE stop;
    PlatformWorkerPacket *exchange;
    bool active;
};

static bool AbsoluteExecutable(const wchar_t *path)
{
    if (path == NULL)
        return false;
    if ((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z'))
        return path[1] == L':' && (path[2] == L'\\' || path[2] == L'/');
    return path[0] == L'\\' && path[1] == L'\\' && path[2] != L'\0' && path[2] != L'.' &&
           path[2] != L'?';
}

static uint32_t LaunchWorker(const wchar_t *executable, HANDLE *handles, size_t count,
                             PROCESS_INFORMATION *process)
{
    /* Pass only numeric, process-local handles in argv. Neither the
     * executable path nor any request data is parsed as command text. */
    static const wchar_t prefix[] = L"laiue-worker";
    wchar_t command[sizeof(prefix) / sizeof(*prefix) +
                    WORKER_HANDLE_COUNT * (WORKER_HANDLE_DIGITS + 1u)];
    memcpy(command, prefix, sizeof(prefix));
    size_t index = sizeof(prefix) / sizeof(*prefix) - 1u;
    for (size_t i = 0u; i < count; ++i)
    {
        command[index++] = L' ';
        uintptr_t value = (uintptr_t)handles[i];
        for (size_t digit = WORKER_HANDLE_DIGITS; digit != 0u; --digit)
        {
            command[index + digit - 1u] = L"0123456789abcdef"[value & 15u];
            value >>= 4u;
        }
        index += WORKER_HANDLE_DIGITS;
    }
    command[index] = L'\0';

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
                                      PROC_THREAD_ATTRIBUTE_HANDLE_LIST, (void *)handles,
                                      count * sizeof(*handles), NULL, NULL))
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
        TerminateProcess(process, 1u);
        if (WaitForSingleObject(process, 1000u) != WAIT_OBJECT_0)
            return PLATFORM_WORKER_IO_ERROR;
        return wait == WAIT_TIMEOUT ? PLATFORM_WORKER_TIMEOUT : PLATFORM_WORKER_IO_ERROR;
    }
    DWORD code;
    if (!GetExitCodeProcess(process, &code))
        return PLATFORM_WORKER_IO_ERROR;
    return code == 0u ? PLATFORM_WORKER_OK : PLATFORM_WORKER_FAILED;
}

static void CloseHandles(HANDLE *handles, size_t count)
{
    for (size_t i = 0u; i < count; ++i)
        if (handles[i] != NULL)
            CloseHandle(handles[i]);
}

static bool Inherit(HANDLE source, DWORD access, HANDLE *target)
{
    HANDLE self = GetCurrentProcess();
    return DuplicateHandle(self, source, self, target, access, TRUE, 0u) != 0;
}

/* A one-shot child reads the request immediately. A persistent child waits
 * for its first request just as for every subsequent one. */
static uint32_t StartWorker(PlatformWorkerSession *session, const wchar_t *executable,
                            const PlatformWorkerPacket *oneShot)
{
    if (!AbsoluteExecutable(executable))
        return PLATFORM_WORKER_LAUNCH_FAILED;
    SECURITY_ATTRIBUTES security = {sizeof(security), NULL, TRUE};
    HANDLE inherited[WORKER_HANDLE_COUNT] = {0};
    inherited[WORKER_MAPPING] = CreateFileMappingW(INVALID_HANDLE_VALUE, &security, PAGE_READWRITE,
                                                   0u, sizeof(*session->exchange), NULL);
    if (inherited[WORKER_MAPPING] == NULL)
        return PLATFORM_WORKER_IO_ERROR;
    session->exchange = MapViewOfFile(inherited[WORKER_MAPPING], FILE_MAP_WRITE, 0u, 0u,
                                      sizeof(*session->exchange));
    if (session->exchange == NULL)
    {
        CloseHandle(inherited[WORKER_MAPPING]);
        return PLATFORM_WORKER_IO_ERROR;
    }
    if (oneShot != NULL)
        *session->exchange = *oneShot;
    else
    {
        session->request = CreateEventW(NULL, FALSE, FALSE, NULL);
        session->reply = CreateEventW(NULL, FALSE, FALSE, NULL);
        session->stop = CreateEventW(NULL, FALSE, FALSE, NULL);
        if (!session->request || !session->reply || !session->stop ||
            !Inherit(session->request, SYNCHRONIZE, &inherited[WORKER_REQUEST]) ||
            !Inherit(session->reply, EVENT_MODIFY_STATE, &inherited[WORKER_REPLY]) ||
            !Inherit(session->stop, SYNCHRONIZE, &inherited[WORKER_STOP]) ||
            !Inherit(GetCurrentProcess(), SYNCHRONIZE, &inherited[WORKER_PARENT]))
        {
            CloseHandles(inherited, WORKER_HANDLE_COUNT);
            return PLATFORM_WORKER_IO_ERROR;
        }
    }
    PROCESS_INFORMATION process;
    const size_t count = oneShot != NULL ? 1u : WORKER_HANDLE_COUNT;
    uint32_t status = LaunchWorker(executable, inherited, count, &process);
    CloseHandles(inherited, count);
    if (status == PLATFORM_WORKER_OK)
    {
        CloseHandle(process.hThread);
        session->process = process.hProcess;
    }
    return status;
}

uint32_t PlatformWorkerRun(const wchar_t *executable, uint32_t timeoutMs,
                           PlatformWorkerPacket *packet)
{
    PlatformWorkerSession session = {0};
    uint32_t status = StartWorker(&session, executable, packet);
    if (status == PLATFORM_WORKER_OK)
    {
        status = WaitForWorker(session.process, timeoutMs);
        CloseHandle(session.process);
        if (status == PLATFORM_WORKER_OK)
            *packet = *session.exchange;
    }
    if (session.exchange != NULL)
        UnmapViewOfFile(session.exchange);
    return status;
}

static uint32_t FinishWorker(PlatformWorkerSession *session)
{
    /* Idle workers can clean up. Active requests already consumed their deadline. */
    const bool graceful = !session->active && SetEvent(session->stop);
    const uint32_t status = WaitForWorker(session->process, graceful ? 500u : 0u);
    CloseHandle(session->process);
    session->process = NULL;
    return status;
}

void PlatformWorkerClose(PlatformWorkerSession *session)
{
    if (session == NULL)
        return;
    if (session->process != NULL)
        (void)FinishWorker(session);
    HANDLE events[] = {session->request, session->reply, session->stop};
    CloseHandles(events, 3u);
    if (session->exchange != NULL)
        UnmapViewOfFile(session->exchange);
    PlatformFree(session);
}

uint32_t PlatformWorkerExchange(PlatformWorkerSession **session, const wchar_t *executable,
                                uint32_t timeoutMs, PlatformWorkerPacket *packet)
{
    /* Replacing a dead idle worker is safe before submitting this request.
     * After signaling it, only the caller may decide to retry. */
    if (*session != NULL && WaitForSingleObject((*session)->process, 0u) == WAIT_OBJECT_0)
    {
        PlatformWorkerClose(*session);
        *session = NULL;
    }
    if (*session == NULL)
    {
        *session = PlatformAllocate(sizeof(**session), true);
        if (*session == NULL)
            return PLATFORM_WORKER_IO_ERROR;
        uint32_t status = StartWorker(*session, executable, NULL);
        if (status != PLATFORM_WORKER_OK)
            return status;
    }
    PlatformWorkerSession *worker = *session;
    *worker->exchange = *packet;
    worker->active = true;
    if (!SetEvent(worker->request))
        return PLATFORM_WORKER_IO_ERROR;
    HANDLE waits[] = {worker->reply, worker->process};
    const DWORD wait = WaitForMultipleObjects(2u, waits, FALSE, timeoutMs);
    if (wait == WAIT_OBJECT_0)
    {
        worker->active = false;
        *packet = *worker->exchange;
        return PLATFORM_WORKER_OK;
    }
    if (wait == WAIT_OBJECT_0 + 1u)
    {
        DWORD code;
        if (!GetExitCodeProcess(worker->process, &code))
            return PLATFORM_WORKER_IO_ERROR;
        return code == 0u ? PLATFORM_WORKER_PROTOCOL : PLATFORM_WORKER_FAILED;
    }
    /* Never permit timeout replay before the previous process is known dead. */
    if (wait != WAIT_TIMEOUT || FinishWorker(worker) == PLATFORM_WORKER_IO_ERROR)
        return PLATFORM_WORKER_IO_ERROR;
    return PLATFORM_WORKER_TIMEOUT;
}

static HANDLE ParseWorkerHandle(const char *text)
{
    if (text == NULL)
        return NULL;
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

static uint32_t ServeLoop(HANDLE *handles, PlatformWorkerPacket *exchange,
                          PlatformWorkerHandler handler, void *context)
{
    HANDLE waits[] = {handles[WORKER_PARENT], handles[WORKER_STOP], handles[WORKER_REQUEST]};
    for (;;)
    {
        const DWORD wait = WaitForMultipleObjects(3u, waits, FALSE, INFINITE);
        if (wait == WAIT_OBJECT_0 || wait == WAIT_OBJECT_0 + 1u)
            return PLATFORM_WORKER_OK;
        if (wait != WAIT_OBJECT_0 + 2u)
            return PLATFORM_WORKER_IO_ERROR;
        handler(exchange, context);
        if (!SetEvent(handles[WORKER_REPLY]))
            return PLATFORM_WORKER_IO_ERROR;
    }
}

uint32_t PlatformWorkerServe(int argc, char **argv, PlatformWorkerHandler handler, void *context)
{
    if ((argc != 2 && argc != WORKER_HANDLE_COUNT + 1) || argv == NULL || handler == NULL)
        return PLATFORM_WORKER_PROTOCOL;
    const size_t count = (size_t)argc - 1u;
    HANDLE handles[WORKER_HANDLE_COUNT] = {0};
    for (size_t i = 0u; i < count; ++i)
    {
        HANDLE handle = ParseWorkerHandle(argv[i + 1u]);
        DWORD flags;
        if (handle == NULL || handle == INVALID_HANDLE_VALUE ||
            !GetHandleInformation(handle, &flags) || (flags & HANDLE_FLAG_INHERIT) == 0u ||
            !SetHandleInformation(handle, HANDLE_FLAG_INHERIT, 0u))
        {
            CloseHandles(handles, i);
            return PLATFORM_WORKER_PROTOCOL;
        }
        handles[i] = handle;
    }
    PlatformWorkerPacket *exchange =
        MapViewOfFile(handles[WORKER_MAPPING], FILE_MAP_WRITE, 0u, 0u, sizeof(*exchange));
    if (exchange == NULL)
    {
        CloseHandles(handles, count);
        return PLATFORM_WORKER_PROTOCOL;
    }
    const UINT mode = GetErrorMode();
    SetErrorMode(mode | SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    uint32_t status = PLATFORM_WORKER_OK;
    if (count == 1u)
        handler(exchange, context);
    else
        status = ServeLoop(handles, exchange, handler, context);
    SetErrorMode(mode);
    UnmapViewOfFile(exchange);
    CloseHandles(handles, count);
    return status;
}
