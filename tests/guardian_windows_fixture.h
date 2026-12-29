#pragma once

#include "platform/system.h"
#include "test_runtime.h"

#include <shellapi.h>
#include <string.h>

#define CHECK(condition)                                                                           \
    do                                                                                             \
    {                                                                                              \
        if (!(condition))                                                                          \
        {                                                                                          \
            LaiueTestRuntimeWrite(                                                                 \
                "Guardian failed at " LAIUE_TEST_STRINGIFY(__LINE__) " " #condition "\n");         \
            LaiueTestRuntimeExit(1);                                                               \
        }                                                                                          \
    } while (0)

#define MENU L"Laiue - Recovery"
#define CONFIRM L"Laiue - Confirm exit"
#define GAME L"Laiue guardian test game"
#define CWD_VARIABLE L"LAIUE_GUARDIAN_TEST_CWD"
#define CAPACITY 32768u

static wchar_t game[CAPACITY], launcher[CAPACITY], cwd[CAPACITY], command[CAPACITY];
static wchar_t desktopName[] = L"LaiueGuardian0000000000000000";
static HANDLE job;

static void CheckHiddenDesktop(HDESK desktop)
{
    BOOL interactive = TRUE;
    CHECK(GetUserObjectInformationW(desktop, UOI_IO, &interactive, sizeof(interactive), NULL) &&
          !interactive);
}

static void Append(wchar_t *target, const wchar_t *part)
{
    const size_t used = (size_t)lstrlenW(target);
    const size_t size = (size_t)lstrlenW(part) + 1u;
    CHECK(used + size <= CAPACITY);
    memcpy(target + used, part, size * sizeof(*target));
}

static HANDLE Start(const wchar_t *mode, bool direct, HANDLE stream)
{
    command[0] = 0;
    Append(command, L"\"");
    if (!direct)
    {
        Append(command, launcher);
        Append(command, L"\" \"");
    }
    Append(command, game);
    if (!mode)
        Append(command, L"\\invalid.exe");
    Append(command, L"\" ");
    if (mode)
    {
        Append(command, mode);
        Append(command, L" \"two words\" \"quoted\\\"value\" \"\"");
    }

    STARTUPINFOW startup = {.cb = sizeof(startup),
                            .lpDesktop = desktopName,
                            .dwFlags = direct ? 0u : STARTF_USESHOWWINDOW,
                            .wShowWindow = SW_HIDE};
    if (stream)
    {
        startup.dwFlags |= STARTF_USESTDHANDLES;
        startup.hStdOutput = stream;
        startup.hStdError = stream;
    }
    PROCESS_INFORMATION process;
    CHECK(CreateProcessW(direct ? game : launcher, command, NULL, NULL, stream != NULL,
                         CREATE_NO_WINDOW | CREATE_SUSPENDED, NULL, NULL, &startup, &process));
    if (!AssignProcessToJobObject(job, process.hProcess))
    {
        TerminateProcess(process.hProcess, 1u);
        LaiueTestRuntimeWrite("Could not contain the guardian test process\n");
        LaiueTestRuntimeExit(1);
    }
    CHECK(ResumeThread(process.hThread) != (DWORD)-1);
    CloseHandle(process.hThread);
    return process.hProcess;
}

static DWORD Finish(HANDLE process)
{
    DWORD code;
    CHECK(WaitForSingleObject(process, 5000u) == WAIT_OBJECT_0);
    CHECK(GetExitCodeProcess(process, &code));
    CloseHandle(process);
    return code;
}

static HWND Await(HANDLE guardian, const wchar_t *title)
{
    const ULONGLONG deadline = GetTickCount64() + 5000u;
    const bool child = !lstrcmpW(title, GAME);
    for (;;)
    {
        HWND window = FindWindowExW(NULL, NULL, child ? L"STATIC" : L"LaiueRecoveryWindow", title);
        if (window && IsWindowVisible(window))
        {
            DWORD pid = 0u;
            CHECK(GetWindowThreadProcessId(window, &pid));
            CHECK(child ? pid != GetProcessId(guardian) : pid == GetProcessId(guardian));
            return window;
        }
        CHECK(GetTickCount64() < deadline && WaitForSingleObject(guardian, 10u) == WAIT_TIMEOUT);
    }
}

static bool IsGame(void)
{
    const DWORD length = GetModuleFileNameW(NULL, game, CAPACITY);
    const DWORD path = GetCurrentDirectoryW(CAPACITY, cwd);
    CHECK(length && length < CAPACITY && path && path < CAPACITY);
    return GetEnvironmentVariableW(CWD_VARIABLE, command, CAPACITY) != 0u;
}

static HDESK Prepare(HDESK *original)
{
    CHECK(SetEnvironmentVariableW(CWD_VARIABLE, cwd));
    CHECK(PlatformExecutableDirectory(launcher, CAPACITY));
    Append(launcher, L"\\laiue_guardian.exe");
    uint8_t bytes[8];
    CHECK(PlatformRandomBytes(bytes, sizeof(bytes)));
    for (size_t i = 0u; i < sizeof(bytes); ++i)
    {
        desktopName[13u + 2u * i] = L"0123456789abcdef"[bytes[i] >> 4u];
        desktopName[14u + 2u * i] = L"0123456789abcdef"[bytes[i] & 15u];
    }
    *original = GetThreadDesktop(GetCurrentThreadId());
    HDESK desktop = CreateDesktopW(desktopName, NULL, NULL, 0u, GENERIC_ALL, NULL);
    CHECK(desktop && SetThreadDesktop(desktop));
    CheckHiddenDesktop(desktop);
    /* A failed assertion or CTest timeout must clean up both descendants. */
    job = CreateJobObjectW(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {0};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    CHECK(job &&
          SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)));
    return desktop;
}

static void Cleanup(HDESK original, HDESK desktop)
{
    CloseHandle(job);
    CHECK(SetThreadDesktop(original));
    CHECK(CloseDesktop(desktop));
}
