#include "guardian_windows_fixture.h"

static void Child(void)
{
    CheckHiddenDesktop(GetThreadDesktop(GetCurrentThreadId()));
    int count = 0;
    wchar_t **args = CommandLineToArgvW(GetCommandLineW(), &count);
    CHECK(args && count == 5 && !lstrcmpW(args[0], game) && !lstrcmpW(args[2], L"two words") &&
          !lstrcmpW(args[3], L"quoted\"value") && !*args[4] && !lstrcmpW(cwd, command));
    if (!lstrcmpW(args[1], L"log"))
    {
        LaiueTestRuntimeWrite("ok");
        ExitProcess(0u);
    }
    const bool frozen = !lstrcmpW(args[1], L"freeze");
    CHECK(frozen || !lstrcmpW(args[1], L"close"));
    LocalFree((HLOCAL)args);
    HWND window = CreateWindowExW(0, L"STATIC", L"Starting", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0,
                                  240, 120, NULL, NULL, GetModuleHandleW(NULL), NULL);
    CHECK(window && SetWindowTextW(window, GAME));
    if (frozen)
    {
        /* This process has no other game thread. Never pump another message. */
        WaitForSingleObject(GetCurrentProcess(), 20000u);
        ExitProcess(2u);
    }
    MSG message;
    while (GetMessageW(&message, NULL, 0, 0) > 0)
    {
        if (message.message == WM_CLOSE)
            ExitProcess(37u);
        DispatchMessageW(&message);
    }
    ExitProcess(3u);
}

static void Exercise(bool frozen)
{
    HANDLE guardian = Start(frozen ? L"freeze" : L"close", false, NULL);
    HWND menu = Await(guardian, MENU);
    HWND window = Await(guardian, GAME);
    CHECK(ShowWindowAsync(menu, SW_RESTORE));
    const ULONGLONG deadline = GetTickCount64() + 5000u;
    while (IsIconic(menu))
        CHECK(GetTickCount64() < deadline && WaitForSingleObject(guardian, 10u) == WAIT_TIMEOUT);
    DWORD pid;
    CHECK(GetWindowThreadProcessId(window, &pid));
    HANDLE child = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_INFORMATION, FALSE, pid);
    BOOL owned = FALSE;
    CHECK(child && IsProcessInJob(child, job, &owned) && owned);
    CHECK(PostMessageW(menu, WM_COMMAND, 105u, 0)); /* Request a graceful close. */
    if (frozen)
    {
        /* A stuck game must not block recovery. A stale force command or
         * pressing Enter in the confirmation must not authorize termination. */
        CHECK(PostMessageW(menu, WM_COMMAND, 104u, 0));
        CHECK(PostMessageW(menu, WM_KEYDOWN, 'E', 1));
        CHECK(Await(guardian, CONFIRM) == menu);
        CHECK(PostMessageW(menu, WM_KEYDOWN, 'Y', 0x40000001));
        CHECK(PostMessageW(menu, WM_KEYDOWN, VK_RETURN, 1));
        CHECK(PostMessageW(menu, WM_KEYDOWN, VK_ESCAPE, 1));
        CHECK(Await(guardian, MENU) == menu);
        CHECK(PostMessageW(menu, WM_CLOSE, 0, 0));
        CHECK(Await(guardian, CONFIRM) == menu);
        CHECK(WaitForSingleObject(child, 0u) == WAIT_TIMEOUT);
        CHECK(PostMessageW(menu, WM_COMMAND, 104u, 0));
    }
    CHECK(Finish(guardian) == (frozen ? 124u : 37u));
    CHECK(WaitForSingleObject(child, 0u) == WAIT_OBJECT_0);
    CloseHandle(child);
}

LAIUE_TEST_ENTRY(GuardianWindowsTestEntryPoint)
{
    if (IsGame())
        Child();
    HDESK original;
    HDESK desktop = Prepare(&original);
    CHECK(Finish(Start(NULL, false, NULL)) == 125u);
    memcpy(game, launcher, sizeof(game));
    CHECK(Finish(Start(L"self", false, NULL)) == 125u);
    CHECK(GetModuleFileNameW(NULL, game, CAPACITY));
    HANDLE input, output;
    CHECK(CreatePipe(&input, &output, NULL, 0u) &&
          SetHandleInformation(output, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT));
    CHECK(Finish(Start(L"log", false, output)) == 0u);
    CloseHandle(output);
    char text[2];
    DWORD read;
    CHECK(ReadFile(input, text, sizeof(text), &read, NULL) && read == 2u && text[0] == 'o' &&
          text[1] == 'k');
    CloseHandle(input);
    Exercise(false);
    Exercise(true);
    Cleanup(original, desktop);
    LAIUE_TEST_SUCCESS();
}
