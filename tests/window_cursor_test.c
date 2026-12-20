/* Dispatch real messages to an invisible HWND. Intercept the desktop-wide
 * cursor calls so this test never confines, moves or hides the user's mouse. */
#include "test_runtime.h"
#include <windows.h>
#include <stdbool.h>

static RECT clip;
static HWND testForeground;
static int visibility;
static bool clipped, inputDesktop = true, rejectClip;

static BOOL SetClip(const RECT *area)
{
    if (area && rejectClip)
        return FALSE;
    clipped = area != NULL;
    if (area)
        clip = *area;
    return TRUE;
}

static int SetVisibility(BOOL show)
{
    visibility += show ? 1 : -1;
    return visibility;
}

#define ShowWindow(hwnd, mode) ((void)0)
#define IsWindowVisible(hwnd) ((hwnd) != NULL)
#define GetForegroundWindow() testForeground
#define GetFocus() testForeground
#define GetUserObjectInformationW(obj, index, info, length, written)                               \
    (*(BOOL *)(info) = inputDesktop, TRUE)
#define ClipCursor SetClip
#define GetClipCursor(out) (*(out) = clip, (BOOL)clipped)
#define ShowCursor SetVisibility
#include "platform/window.c"

static unsigned failures;

static void Check(bool ok, const char *why)
{
    if (!ok)
    {
        ++failures;
        LaiueTestRuntimeWrite(why);
        LaiueTestRuntimeWrite("\n");
    }
}

static void Acquire(Window *window)
{
    testForeground = window->handle;
    window->focused = true;
    WindowSetMouseLook(window, true);
    UpdateMouseLookState(window);
    Check(clipped && visibility < 0, "focused window did not acquire the cursor");
}

static void Released(Window *window, const char *why)
{
    Check(!clipped && visibility == 0, why);
    /* Isolate later scenarios even when running against a broken version. */
    if (window)
    {
        WindowSetMouseLook(window, false);
        UpdateMouseLookState(window);
    }
    clipped = false;
    visibility = 0;
}

static void CloseFrame(void *data)
{
    Window *window = data;
    Check(clipped, "missing clip in frame");
    WindowRequestClose(window);
}

LAIUE_TEST_ENTRY(WindowCursorTestEntryPoint)
{
    const WindowConfiguration config = {L"Hidden cursor test", 320, 200};
    Window *window = WindowCreate(&config);
    if (!window)
        LaiueTestRuntimeExit(1);
    Acquire(window);
    WindowRunLoop(window, CloseFrame, window);
    Released(window, "WM_CLOSE left the cursor confined after the loop");
    WindowDestroy(window);

    window = WindowCreate(&config);
    if (!window)
        LaiueTestRuntimeExit(1);
    Acquire(window);
    WindowSetMouseLook(window, false);
    Released(window, "disabling mouse look requires an extra frame");
    Acquire(window);
    SendMessageW(window->handle, WM_ACTIVATE, WA_INACTIVE, 0);
    Released(window, "deactivation requires an extra frame");
    Acquire(window);
    SendMessageW(window->handle, WM_KILLFOCUS, 0, 0);
    Released(window, "focus loss left the cursor confined");
    Acquire(window);
    SendMessageW(window->handle, WM_SHOWWINDOW, FALSE, 0);
    Released(window, "hiding the window left the cursor confined");
    Acquire(window);
    SendMessageW(window->handle, WM_ENTERMENULOOP, FALSE, 0);
    Released(window, "system menu left the cursor confined");
    SendMessageW(window->handle, WM_EXITMENULOOP, FALSE, 0);
    Acquire(window);
    SendMessageW(window->handle, WM_SIZE, SIZE_MINIMIZED, 0);
    Released(window, "minimizing left the cursor confined");
    Acquire(window);
    SendMessageW(window->handle, WM_ACTIVATEAPP, FALSE, 0);
    Released(window, "switching to another app left the cursor confined");
    testForeground = NULL;
    WindowSetMouseLook(window, true);
    UpdateMouseLookState(window);
    Released(window, "a background window confined the cursor");
    testForeground = window->handle;
    inputDesktop = false;
    WindowSetMouseLook(window, true);
    UpdateMouseLookState(window);
    Released(window, "a background desktop confined the cursor");
    inputDesktop = true;
    rejectClip = true;
    WindowSetMouseLook(window, true);
    UpdateMouseLookState(window);
    Released(window, "a rejected clip left the cursor invisible");
    rejectClip = false;
    for (int initial = -2; initial <= 2; ++initial)
    {
        visibility = initial;
        Acquire(window);
        WindowSetMouseLook(window, false);
        Check(!clipped && visibility == initial, "did not restore the host visibility counter");
    }
    visibility = 0;
    Acquire(window);
    ++clip.left;
    WindowSetMouseLook(window, false);
    UpdateMouseLookState(window);
    Check(clipped && visibility == 0, "released another application's clip");
    clipped = false;
    Acquire(window);
    WindowDestroy(window);
    Released(NULL, "direct destruction left the cursor confined");
    if (failures)
        LaiueTestRuntimeExit(1);
    LAIUE_TEST_SUCCESS();
}
