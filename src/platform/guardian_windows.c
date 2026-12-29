#include "platform/executable_windows.h"
#include "platform/guardian.h"
#include "platform/system.h"

#include <windows.h>
#include <shellapi.h>
#include <string.h>

enum
{
    WAIT_BUTTON = 101,
    EXIT_BUTTON,
    CANCEL_BUTTON,
    FORCE_BUTTON,
    CLOSE_BUTTON
};

typedef struct Recovery
{
    GuardianMenu menu;
    HWND window;
    HWND status;
    HANDLE child;
    DWORD pid;
    bool russian;
    bool requested;
} Recovery;

static void Refresh(Recovery *app)
{
    const bool confirm = app->menu.confirming;
    const bool ru = app->russian;
    const wchar_t *text =
        ru ? L"Игра запущена отдельно. Если она зависла, можно завершить её принудительно."
           : L"The game runs separately. If it stops responding, you can force it to quit.";
    if (app->requested)
        text = ru ? L"Запрос на выход отправлен. Если игра не отвечает, выберите «Завершить…»."
                  : L"Close requested. If the game does not respond, choose Force quit.";
    if (app->menu.failed)
        text = ru ? L"Не удалось завершить игру. Попробуйте ещё раз."
                  : L"Could not stop the game. Try again.";
    if (confirm)
        text = ru ? L"Принудительно завершить игру? Несохранённые данные будут потеряны."
                  : L"Force the game to quit? Unsaved progress will be lost.";
    if (app->menu.stopping)
        text = ru ? L"Завершение игры…" : L"Waiting for the game to stop...";

    SetWindowTextW(app->status, text);
    for (int id = WAIT_BUTTON; id <= CLOSE_BUTTON; ++id)
    {
        const bool second = id == CANCEL_BUTTON || id == FORCE_BUTTON;
        ShowWindow(GetDlgItem(app->window, id),
                   second == confirm && !app->menu.stopping ? SW_SHOWNA : SW_HIDE);
    }
    if (GetForegroundWindow() == app->window && !app->menu.stopping)
        SetFocus(GetDlgItem(app->window, confirm ? CANCEL_BUTTON : WAIT_BUTTON));
    SetWindowTextW(app->window, confirm ? L"Laiue - Confirm exit" : L"Laiue - Recovery");
}

/* No cross-process SendMessage, shared input queue or synchronous game RPC. */
static BOOL CALLBACK RequestClose(HWND window, LPARAM data)
{
    Recovery *app = (Recovery *)data;
    DWORD pid = 0u;
    if (GetWindowThreadProcessId(window, &pid) && pid == app->pid && IsWindowVisible(window) &&
        !GetWindow(window, GW_OWNER) && PostMessageW(window, WM_CLOSE, 0, 0))
        app->requested = true;
    return TRUE;
}

static void SelectAction(Recovery *app, GuardianCommand command)
{
    if (!app->child || WaitForSingleObject(app->child, 0u) != WAIT_TIMEOUT)
        return;
    GuardianAction action = GuardianSelect(&app->menu, command);
    if (action == GUARD_MINIMIZE)
        ShowWindow(app->window, SW_MINIMIZE);
    if (action == GUARD_TERMINATE && !TerminateProcess(app->child, GUARD_FORCED))
        GuardianFailed(&app->menu);
    if (action == GUARD_REDRAW || action == GUARD_TERMINATE)
        Refresh(app);
}

static LRESULT CALLBACK RecoveryProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    Recovery *app = (Recovery *)GetWindowLongPtrW(window, GWLP_USERDATA);
    if (!app)
        return DefWindowProcW(window, message, wParam, lParam);
    if (message == WM_CLOSE)
    {
        if (IsIconic(window))
            ShowWindow(window, SW_RESTORE);
        SelectAction(app, GUARD_CLOSE);
        return 0;
    }
    if (message == WM_COMMAND && HIWORD(wParam) == BN_CLICKED)
    {
        const UINT id = LOWORD(wParam);
        if (id == CLOSE_BUTTON && !app->menu.confirming && !app->menu.stopping && app->child &&
            WaitForSingleObject(app->child, 0u) == WAIT_TIMEOUT)
        {
            EnumWindows(RequestClose, (LPARAM)app);
            Refresh(app);
        }
        else if (id >= WAIT_BUTTON && id <= FORCE_BUTTON)
        {
            static const GuardianCommand buttons[] = {GUARD_WAIT, GUARD_EXIT, GUARD_CANCEL,
                                                      GUARD_FORCE};
            SelectAction(app, buttons[id - WAIT_BUTTON]);
        }
        return 0;
    }
    if (message == WM_ACTIVATE && LOWORD(wParam) != WA_INACTIVE && lParam && app->child)
    {
        /* A frozen game cannot release its mouse confinement on focus loss.
         * Never touch the cursor when switching from an unrelated program. */
        DWORD pid = 0u;
        BOOL interactive = FALSE;
        if (GetWindowThreadProcessId((HWND)lParam, &pid) && pid == app->pid &&
            WaitForSingleObject(app->child, 0u) == WAIT_TIMEOUT &&
            GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_IO, &interactive,
                                      sizeof(interactive), NULL) &&
            interactive && GetForegroundWindow() == window)
            ClipCursor(NULL);
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

static HWND Control(Recovery *app, int id, const wchar_t *caption, int x, int w)
{
    DWORD style = WS_CHILD | (id ? WS_TABSTOP | BS_PUSHBUTTON : WS_VISIBLE | SS_LEFT);
    HWND control = CreateWindowExW(0, id ? L"BUTTON" : L"STATIC", caption, style, x, id ? 96 : 22,
                                   w, id ? 36 : 62, app->window, (HMENU)(INT_PTR)id,
                                   GetModuleHandleW(NULL), NULL);
    if (control)
        SendMessageW(control, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), FALSE);
    return control;
}

static bool CreateMenuWindow(Recovery *app)
{
    const WNDCLASSW cls = {.lpfnWndProc = RecoveryProc,
                           .hInstance = GetModuleHandleW(NULL),
                           .hCursor = LoadCursorW(NULL, IDC_ARROW),
                           .hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1),
                           .lpszClassName = L"LaiueRecoveryWindow"};
    if (!RegisterClassW(&cls))
        return false;
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT rect = {0, 0, 468, 152};
    AdjustWindowRect(&rect, style, FALSE);
    app->window = CreateWindowExW(WS_EX_APPWINDOW, cls.lpszClassName, L"Laiue - Recovery", style,
                                  CW_USEDEFAULT, CW_USEDEFAULT, rect.right - rect.left,
                                  rect.bottom - rect.top, NULL, NULL, cls.hInstance, NULL);
    if (!app->window)
        return false;
    SetWindowLongPtrW(app->window, GWLP_USERDATA, (LONG_PTR)app);
    if (!GetWindowLongPtrW(app->window, GWLP_USERDATA))
        return false;
    const bool ru = app->russian;
    app->status = Control(app, 0, L"", 22, 424);
    /* Force is deliberately on the opposite side to the first exit button. */
    return app->status &&
           Control(app, WAIT_BUTTON, ru ? L"Подождать (Esc)" : L"Wait (Esc)", 20, 128) &&
           Control(app, CLOSE_BUTTON, ru ? L"Запросить выход" : L"Request close", 156, 142) &&
           Control(app, EXIT_BUTTON, ru ? L"Завершить… (E)" : L"Force quit... (E)", 306, 142) &&
           Control(app, FORCE_BUTTON, ru ? L"Завершить игру (Y)" : L"Force quit (Y)", 20, 185) &&
           Control(app, CANCEL_BUTTON, ru ? L"Отмена (Esc)" : L"Cancel (Esc)", 263, 185);
}

static bool Identify(const wchar_t *path, BY_HANDLE_FILE_INFORMATION *file)
{
    HANDLE handle = CreateFileW(path, 0u, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (handle == INVALID_HANDLE_VALUE)
        return false;
    const bool ok = GetFileInformationByHandle(handle, file) &&
                    !(file->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    CloseHandle(handle);
    return ok;
}

static bool StartGame(const wchar_t *path, wchar_t *line, PROCESS_INFORMATION *process)
{
    STARTUPINFOW parent;
    GetStartupInfoW(&parent);
    STARTUPINFOEXW startup = {0};
    STARTUPINFOW *info = &startup.StartupInfo;
    info->cb = sizeof(*info);
    info->lpDesktop = parent.lpDesktop;
    HANDLE handles[3];
    size_t count = 0u;
    bool ready = true;
    if (parent.dwFlags & STARTF_USESTDHANDLES)
    {
        HANDLE source[] = {parent.hStdInput, parent.hStdOutput, parent.hStdError};
        HANDLE *target[] = {&info->hStdInput, &info->hStdOutput, &info->hStdError};
        for (size_t i = 0u; i < 3u; ++i)
        {
            if (!source[i] || source[i] == INVALID_HANDLE_VALUE)
                continue;
            const DWORD type = GetFileType(source[i]);
            if (type != FILE_TYPE_DISK && type != FILE_TYPE_PIPE)
                continue;
            if (!DuplicateHandle(GetCurrentProcess(), source[i], GetCurrentProcess(), target[i], 0u,
                                 TRUE, DUPLICATE_SAME_ACCESS))
            {
                ready = false;
                break;
            }
            handles[count++] = *target[i];
        }
    }

    DWORD flags = CREATE_NO_WINDOW;
    if (count)
    {
        info->cb = sizeof(startup);
        info->dwFlags = STARTF_USESTDHANDLES;
        flags |= EXTENDED_STARTUPINFO_PRESENT;
        startup.lpAttributeList = ExecutableHandles(handles, count);
    }
    const BOOL created =
        ready && (!count || startup.lpAttributeList) &&
        CreateProcessW(path, line, NULL, NULL, count != 0u, flags, NULL, NULL, info, process);
    ReleaseExecutableHandles(startup.lpAttributeList);
    for (size_t i = 0; i < count; ++i)
        CloseHandle(handles[i]);
    return created != FALSE;
}

static bool Launch(Recovery *app, const wchar_t *path)
{
    const int chars = lstrlenW(path);
    if (chars <= 4 || CompareStringOrdinal(path + chars - 4, 4, L".exe", 4, TRUE) != CSTR_EQUAL)
        return false;
    /* Refuse even a hard link back to this launcher. */
    wchar_t *line = PlatformAllocate(32768u * sizeof(wchar_t), false);
    if (!line)
        return false;
    const DWORD length = GetModuleFileNameW(NULL, line, 32768u);
    BY_HANDLE_FILE_INFORMATION self, game;
    if (!length || length >= 32768u || !Identify(line, &self) || !Identify(path, &game) ||
        (self.dwVolumeSerialNumber == game.dwVolumeSerialNumber &&
         self.nFileIndexHigh == game.nFileIndexHigh && self.nFileIndexLow == game.nFileIndexLow))
    {
        PlatformFree(line);
        return false;
    }

    /* Preserve the original quoting of the game command including empty
     * arguments. Only skip the launcher's own argv[0]. */
    const wchar_t *tail = GetCommandLineW();
    bool quoted = false;
    while (*tail && (quoted || (*tail != L' ' && *tail != L'\t')))
    {
        if (*tail++ == L'"')
            quoted = !quoted;
    }
    while (*tail == L' ' || *tail == L'\t')
        ++tail;
    memcpy(line, tail, ((size_t)lstrlenW(tail) + 1u) * sizeof(*line));
    PROCESS_INFORMATION process;
    const bool created = StartGame(path, line, &process);
    PlatformFree(line);
    if (!created)
        return false;
    CloseHandle(process.hThread);
    app->child = process.hProcess;
    app->pid = process.dwProcessId;
    return true;
}

static DWORD Monitor(Recovery *app)
{
    Refresh(app);
    ShowWindow(app->window, SW_SHOWMINNOACTIVE);
    /* A caller's STARTF_USESHOWWINDOW may have hidden the first show. */
    if (!IsWindowVisible(app->window))
        ShowWindow(app->window, SW_SHOWMINNOACTIVE);
    for (;;)
    {
        const DWORD event = MsgWaitForMultipleObjectsEx(1u, &app->child, INFINITE, QS_ALLINPUT,
                                                        MWMO_INPUTAVAILABLE);
        if (event == WAIT_OBJECT_0)
        {
            DWORD code = GUARD_ERROR;
            GetExitCodeProcess(app->child, &code);
            return code;
        }
        if (event != WAIT_OBJECT_0 + 1u)
            return GUARD_ERROR;
        MSG msg;
        if (!PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
            continue;
        if (msg.message == WM_KEYDOWN)
        {
            if ((msg.lParam & 0x40000000) != 0)
                continue;
            if (msg.wParam == VK_ESCAPE)
                SelectAction(app, app->menu.confirming ? GUARD_CANCEL : GUARD_WAIT);
            else if (msg.wParam == 'E')
                SelectAction(app, GUARD_EXIT);
            else if (msg.wParam == 'Y')
                SelectAction(app, GUARD_FORCE);
            else if (msg.wParam != VK_RETURN && !IsDialogMessageW(app->window, &msg))
                DispatchMessageW(&msg);
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

void GuardianEntryPoint(void)
{
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    Recovery app = {.russian = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_RUSSIAN};
    DWORD result = GUARD_ERROR;
    if (argv && argc >= 2 && AbsoluteExecutable(argv[1]) && CreateMenuWindow(&app) &&
        Launch(&app, argv[1]))
        result = Monitor(&app);
    if (app.window)
        DestroyWindow(app.window);
    if (app.child)
        CloseHandle(app.child);
    if (argv)
        LocalFree((HLOCAL)argv);
    ExitProcess(result);
}
