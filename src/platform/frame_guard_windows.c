#include "platform/frame_guard.h"
#include "platform/system.h"

#include <windows.h>

typedef struct RecoveryDialog
{
    const volatile uint32_t *active;
    uint32_t frame;
} RecoveryDialog;

static HWND Control(HWND dialog, const wchar_t *type, const wchar_t *text, DWORD style, int id,
                    RECT bounds)
{
    MapDialogRect(dialog, &bounds);
    HWND control =
        CreateWindowExW(0, type, text, WS_CHILD | WS_VISIBLE | style, bounds.left, bounds.top,
                        bounds.right - bounds.left, bounds.bottom - bounds.top, dialog,
                        (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    if (control)
        SendMessageW(control, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE);
    return control;
}

static INT_PTR CALLBACK RecoveryProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam)
{
    if (message == WM_INITDIALOG)
    {
        const RecoveryDialog *watch = (const RecoveryDialog *)lParam;
        SetWindowLongPtrW(dialog, DWLP_USER, lParam);
        const bool russian = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_RUSSIAN;
        SetWindowTextW(dialog, russian ? L"Laiue — кадр не отвечает" : L"Laiue — frame stalled");
        const wchar_t *text =
            russian ? L"Кадр не завершился. Можно подождать или закрыть приложение. "
                      L"При закрытии несохранённые данные будут потеряны."
                    : L"The frame has stopped responding. You can wait or force quit. "
                      L"Force quitting will lose unsaved changes.";
        if (!Control(dialog, L"STATIC", text, SS_LEFT, 0, (RECT){10, 10, 225, 46}) ||
            !Control(dialog, L"BUTTON", russian ? L"Подождать" : L"Wait",
                     WS_TABSTOP | BS_DEFPUSHBUTTON, IDCANCEL, (RECT){53, 53, 128, 71}) ||
            !Control(dialog, L"BUTTON", russian ? L"Завершить" : L"Force quit",
                     WS_TABSTOP | BS_PUSHBUTTON, IDABORT, (RECT){135, 53, 225, 71}) ||
            !SetTimer(dialog, 1u, 50u, NULL) ||
            PlatformAtomicLoadU32Acquire(watch->active) != watch->frame)
        {
            EndDialog(dialog, IDCANCEL);
            return TRUE;
        }
        SetForegroundWindow(dialog);
        return TRUE;
    }
    if (message == WM_TIMER)
    {
        const RecoveryDialog *watch = (const RecoveryDialog *)GetWindowLongPtrW(dialog, DWLP_USER);
        if (watch && PlatformAtomicLoadU32Acquire(watch->active) != watch->frame)
            EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    if (message == WM_COMMAND || message == WM_CLOSE)
    {
        const int choice = message == WM_CLOSE ? IDCANCEL : LOWORD(wParam);
        if (choice == IDABORT || choice == IDCANCEL || choice == IDOK)
        {
            EndDialog(dialog, choice);
            return TRUE;
        }
    }
    return FALSE;
}

static bool Prompt(const volatile uint32_t *active, uint32_t frame)
{
    /* No owner HWND. Attaching the two input queues would block this dialog
     * on the thread it is meant to recover from. Empty menu, class and title
     * follow the native template, with controls created by WM_INITDIALOG. */
    const struct
    {
        DLGTEMPLATE dialog;
        WORD menu;
        WORD className;
        WORD title;
    } layout = {
        .dialog = {.style = WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_CENTER | DS_SETFOREGROUND,
                   .dwExtendedStyle = WS_EX_TOPMOST,
                   .cx = 235,
                   .cy = 81}};
    /* Check before the dialog takes focus. A stalled background app must
     * not release the mouse of the app the user switched to. */
    DWORD process = 0u;
    BOOL interactive = FALSE;
    HWND foreground = GetForegroundWindow();
    if (foreground && GetWindowThreadProcessId(foreground, &process) &&
        process == GetCurrentProcessId() &&
        GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_IO, &interactive,
                                  sizeof(interactive), NULL) &&
        interactive)
        ClipCursor(NULL);
    RecoveryDialog watch = {active, frame};
    return DialogBoxIndirectParamW(GetModuleHandleW(NULL), &layout.dialog, NULL, RecoveryProc,
                                   (LPARAM)&watch) == IDABORT;
}

static void ForceQuit(void)
{
    TerminateProcess(GetCurrentProcess(), 1u);
}

void WindowRunGuardedLoop(Window *window, FrameCallback frame, void *context, uint32_t timeoutMs)
{
    FrameGuardRun(window, frame, context, timeoutMs, WindowRunLoop, Prompt, ForceQuit);
}

void WindowRunGuardedTask(Window *window, FrameCallback task, void *context, uint32_t timeoutMs)
{
    FrameGuardRun(window, task, context, timeoutMs, NULL, Prompt, ForceQuit);
}
