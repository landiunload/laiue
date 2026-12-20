/* The child opens the same file independently. After the owner releases
 * it, a second child exits without Close immediately after a durable append.
 * This exercises OS lock lifetime, not loss of power or the disk cache. */
#include "journal/journal.h"
#include "platform/system.h"
#include "test_runtime.h"

#include <string.h>
#if !defined(_WIN32)
#include <errno.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

enum
{
    CONTENDED = 31,
    COMMITTED = 32,
    CHILD_FAILED = 33
};
static char path[] = "journal_process_00000000000000000000000000000000";

static void Expect(bool ok, const char *why)
{
    if (!ok)
    {
        LaiueTestRuntimeWrite(why);
        LaiueTestRuntimeWrite("\n");
        LaiueTestRuntimeExit(1);
    }
}

static int Child(void)
{
    LaiueJournal *journal = NULL;
    const uint32_t status = LaiueJournalOpen(path, 8u, 1u, &journal);
    if (status == LAIUE_JOURNAL_BUSY && journal == NULL)
        return CONTENDED;
    if (status == LAIUE_JOURNAL_OK &&
        LaiueJournalAppend(journal, 1u, "second", 6u) == LAIUE_JOURNAL_OK)
        return COMMITTED;
    return CHILD_FAILED;
}

#if defined(_WIN32)
/* Use a private command line for the no-CRT child. Pass just the random
 * suffix, never a path that could select another directory. */
static bool ChildCommand(void)
{
    const wchar_t *arg = GetCommandLineW();
    if (arg[0] != L'!')
        return false;
    for (size_t i = 0u; i < 32u; ++i)
    {
        const wchar_t c = arg[i + 1u];
        Expect((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f'), "bad child token");
        path[sizeof(path) - 33u + i] = (char)c;
    }
    Expect(arg[33] == 0, "bad child token length");
    return true;
}

static int Probe(void)
{
    static wchar_t executable[32768];
    const DWORD capacity = (DWORD)(sizeof(executable) / sizeof(*executable));
    const DWORD length = GetModuleFileNameW(NULL, executable, capacity);
    Expect(length != 0u && length < capacity, "resolve probe executable");
    wchar_t command[34] = L"!";
    for (size_t i = 0u; i < 32u; ++i)
        command[i + 1u] = (wchar_t)path[sizeof(path) - 33u + i];
    STARTUPINFOW startup = {.cb = sizeof(startup)};
    PROCESS_INFORMATION process = {0};
    Expect(CreateProcessW(executable, command, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL,
                          &startup, &process) != 0,
           "start independent journal opener");
    CloseHandle(process.hThread);
    const DWORD wait = WaitForSingleObject(process.hProcess, 12000u);
    if (wait != WAIT_OBJECT_0)
        TerminateProcess(process.hProcess, CHILD_FAILED);
    DWORD code = CHILD_FAILED;
    const BOOL queried = GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hProcess);
    Expect(wait == WAIT_OBJECT_0 && queried, "second opener must not wait for the owner");
    return (int)code;
}
#else
static int Probe(void)
{
    /* Single-threaded test. The child never touches the inherited handle. */
    const pid_t child = fork();
    Expect(child >= 0, "start independent journal opener");
    if (child == 0)
        _exit(Child());
    int status = 0;
    pid_t waited;
    do
        waited = waitpid(child, &status, 0);
    while (waited < 0 && errno == EINTR);
    Expect(waited == child && WIFEXITED(status), "wait for journal opener");
    return WEXITSTATUS(status);
}
#endif

static bool Verify(void *context, uint64_t sequence, const void *bytes, uint32_t size)
{
    uint32_t *seen = context;
    const char *value = sequence == 1u ? "first" : "second";
    ++*seen;
    return *seen == sequence && sequence <= 2u && size == sequence + 4u && bytes != NULL &&
           memcmp(bytes, value, size) == 0;
}

LAIUE_TEST_ENTRY(JournalProcessEntryPoint)
{
#if defined(_WIN32)
    if (ChildCommand())
        ExitProcess((UINT)Child());
#endif
    static const char digits[] = "0123456789abcdef";
    uint8_t random[16];
    Expect(PlatformRandomBytes(random, sizeof(random)), "choose unique journal name");
    for (size_t i = 0u; i < sizeof(random); ++i)
    {
        path[sizeof(path) - 33u + 2u * i] = digits[random[i] >> 4u];
        path[sizeof(path) - 32u + 2u * i] = digits[random[i] & 15u];
    }
    LaiueJournal *owner = NULL;
    Expect(LaiueJournalCreate(path, 8u, &owner) == LAIUE_JOURNAL_OK &&
               LaiueJournalAppend(owner, 0u, "first", 5u) == LAIUE_JOURNAL_OK,
           "prepare owner");
    Expect(Probe() == CONTENDED, "another process cannot append during ownership");
    LaiueJournalClose(owner);
    Expect(Probe() == COMMITTED, "new owner committed before abrupt exit");
    Expect(LaiueJournalOpen(path, 8u, 2u, &owner) == LAIUE_JOURNAL_OK,
           "OS releases lock on process death");
    uint32_t seen = 0u;
    Expect(LaiueJournalReplay(owner, Verify, &seen) == LAIUE_JOURNAL_OK && seen == 2u,
           "both acknowledged records survive process death");
    Expect(LaiueJournalAppend(owner, 2u, "third", 5u) == LAIUE_JOURNAL_OK,
           "append continues after recovery");
    LaiueJournalClose(owner);
    Expect(PlatformFileDeleteUtf8(path), "remove process fixture");
    LAIUE_TEST_SUCCESS();
}
