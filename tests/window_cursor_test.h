/* Dispatch real messages to an invisible HWND. Intercept the desktop-wide
 * cursor calls so this test never confines, moves or hides the user's mouse. */
#include "platform/window.h"
#include "test_runtime.h"
#include <windows.h>
#include <stdbool.h>

static RECT clip;
static HWND testForeground;
static int visibility;
static bool clipped, inputDesktop = true, rejectClip;
static unsigned waits, timers;

static void UpdateMouseLookState(Window *window);

static BOOL GetTestDesktop(BOOL *result)
{
    *result = inputDesktop;
    return TRUE;
}

static BOOL GetTestClip(RECT *result)
{
    *result = clip;
    return clipped;
}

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
#define GetUserObjectInformationW(obj, index, info, length, written) GetTestDesktop(info)
#define ClipCursor SetClip
#define GetClipCursor GetTestClip
#define ShowCursor SetVisibility
#define MsgWaitForMultipleObjectsEx(...) (++waits, MsgWaitForMultipleObjectsEx(__VA_ARGS__))
#define CreateWaitableTimerExW(...) (++timers, CreateWaitableTimerExW(__VA_ARGS__))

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
    testForeground = WindowGetNativeHandle(window);
    SendMessageW(testForeground, WM_ACTIVATE, WA_ACTIVE, 0);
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

static unsigned frames;

static void CloseFrame(void *data)
{
    Window *window = data;
    Check(clipped, "missing clip in frame");
    if (++frames == 1u)
    {
        Check(PostMessageW(WindowGetNativeHandle(window), WM_CHAR, 'x', 0) != FALSE,
              "could not queue input");
        WindowWakeFrame(window);
    }
    else
    {
        uint32_t character = 0u;
        Check(WindowConsumeText(window, &character, 1u) == 1u && character == 'x',
              "immediate frame skipped queued input");
        WindowRequestClose(window);
    }
    WindowDeferNextFrame(window, 0.0);
}

LAIUE_TEST_ENTRY(WindowCursorTestEntryPoint)
{
    const WindowConfiguration config = {L"Hidden cursor test", 320, 200};
    Window *window = WindowCreate(&config);
    if (!window)
        LaiueTestRuntimeExit(1);
    Acquire(window);
    WindowRunLoop(window, CloseFrame, window);
    Check(frames == 2u, "immediate frame skipped close");
    Check(waits == 0u && timers == 0u, "zero deadline entered a wait");
    Released(window, "WM_CLOSE left the cursor confined after the loop");
    WindowDestroy(window);

    window = WindowCreate(&config);
    if (!window)
        LaiueTestRuntimeExit(1);
    Acquire(window);
    WindowSetMouseLook(window, false);
    Released(window, "disabling mouse look requires an extra frame");
    Acquire(window);
    SendMessageW(testForeground, WM_ACTIVATE, WA_INACTIVE, 0);
    Released(window, "deactivation requires an extra frame");
    Acquire(window);
    SendMessageW(testForeground, WM_KILLFOCUS, 0, 0);
    Released(window, "focus loss left the cursor confined");
    Acquire(window);
    SendMessageW(testForeground, WM_SHOWWINDOW, FALSE, 0);
    Released(window, "hiding the window left the cursor confined");
    Acquire(window);
    SendMessageW(testForeground, WM_ENTERMENULOOP, FALSE, 0);
    Released(window, "system menu left the cursor confined");
    SendMessageW(testForeground, WM_EXITMENULOOP, FALSE, 0);
    Acquire(window);
    SendMessageW(testForeground, WM_SIZE, SIZE_MINIMIZED, 0);
    Released(window, "minimizing left the cursor confined");
    Acquire(window);
    SendMessageW(testForeground, WM_ACTIVATEAPP, FALSE, 0);
    Released(window, "switching to another app left the cursor confined");
    testForeground = NULL;
    WindowSetMouseLook(window, true);
    UpdateMouseLookState(window);
    Released(window, "a background window confined the cursor");
    testForeground = WindowGetNativeHandle(window);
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
