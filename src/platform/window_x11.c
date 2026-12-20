#include "platform/window.h"

#include "platform/frame_guard.h"
#include "platform/keysym.h"
#include "platform/system.h"

#define Window X11Window
#include <X11/Xlib.h>
#include <X11/XKBlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#undef Window

#include <fcntl.h>
#include <poll.h>
#include <string.h>
#include <unistd.h>

#define WINDOW_TEXT_CAPACITY 256u
/* The furthest deadline: an early frame does no harm, and a day in
 * milliseconds still fits an int. */
#define WINDOW_LONGEST_DEFER_SECONDS 86400.0

struct Window
{
    Display *display;
    bool threaded;
    X11Window handle;
    Atom protocolsAtom;
    Atom closeAtom;
    Atom stateAtom;
    Atom fullscreenAtom;
    LaiueWindowNativeHandleV1 nativeHandle;
    int32_t clientWidth;
    int32_t clientHeight;
    bool resizePending;
    bool focusLossPending;
    bool mouseLookEnabled;
    bool focused;
    /* The window manager took the window off the screen: minimized, or on
     * another workspace. It reports no size until the window is back. */
    bool unmapped;
    bool fullscreen;
    /* Enter of Alt+Enter is down: the toggle waits for its release. */
    bool fullscreenKeyHeld;
    bool closeRequested;
    /* The frame asked to wait: the run loop sleeps until an event or the
     * deadline. WindowWakeFrame writes to the pipe from any thread. */
    bool frameDeferred;
    bool redrawPending;
    double frameDeferSeconds;
    int wakeRead;
    int wakeWrite;
    float wheelSteps;
    /* Typed text until consumed: a ring of code points. */
    uint32_t text[WINDOW_TEXT_CAPACITY];
    uint32_t textHead;
    uint32_t textCount;
    RawInputCallback rawInputCallback;
    void *rawInputUserData;
};

static void ProcessEvent(Window *window, XEvent *event)
{
    if (window == NULL || event == NULL)
        return;
    switch (event->type)
    {
        case ConfigureNotify:
            /* A move reports the same size again: only a new size is a
             * resize. */
            if (event->xconfigure.width != window->clientWidth ||
                event->xconfigure.height != window->clientHeight)
            {
                window->clientWidth = event->xconfigure.width;
                window->clientHeight = event->xconfigure.height;
                window->resizePending = true;
            }
            break;
        case MapNotify:
            window->unmapped = false;
            break;
        case UnmapNotify:
            window->unmapped = true;
            break;
        case Expose:
            /* The last of a series: the frame redraws the whole window. */
            if (event->xexpose.count == 0)
                window->redrawPending = true;
            break;
        case FocusIn:
            window->focused = true;
            break;
        case FocusOut:
            if (window->focused)
                window->focusLossPending = true;
            window->focused = false;
            /* The release of a held Enter goes to the next window and would
             * leave the next Alt+Enter ignored. */
            window->fullscreenKeyHeld = false;
            break;
        case ClientMessage:
            if (event->xclient.message_type == window->protocolsAtom &&
                (Atom)event->xclient.data.l[0] == window->closeAtom)
                window->closeRequested = true;
            break;
        case KeyPress:
        {
            /* XLookupString applies Shift, Caps Lock and the layout group to
             * the keysym, but its text is Latin-1 in the C locale: the
             * character comes from the keysym, in any script. Ctrl and Alt
             * make shortcuts, not text, as on Windows. */
            char bytes[8];
            KeySym symbol = NoSymbol;
            (void)XLookupString(&event->xkey, bytes, (int)sizeof(bytes), &symbol, NULL);
            const uint32_t codepoint = (event->xkey.state & (ControlMask | Mod1Mask)) == 0u
                                           ? LaiueKeysymToCodepoint((uint32_t)symbol)
                                           : 0u;
            if (codepoint != 0u && window->textCount < WINDOW_TEXT_CAPACITY)
            {
                window->text[(window->textHead + window->textCount) % WINDOW_TEXT_CAPACITY] =
                    codepoint;
                window->textCount++;
            }
            /* Alt+Enter switches full screen, as on Windows. */
            if (symbol == XK_Return && (event->xkey.state & Mod1Mask) != 0 &&
                !window->fullscreenKeyHeld)
            {
                window->fullscreenKeyHeld = true;
                WindowSetFullscreen(window, !window->fullscreen);
            }
            break;
        }
        case KeyRelease:
            if (XLookupKeysym(&event->xkey, 0) == XK_Return)
                window->fullscreenKeyHeld = false;
            break;
        case ButtonPress:
            if (event->xbutton.button == Button4)
                window->wheelSteps += 1.0f;
            else if (event->xbutton.button == Button5)
                window->wheelSteps -= 1.0f;
            break;
        default:
            break;
    }
    if (window->rawInputCallback != NULL)
        window->rawInputCallback(window->rawInputUserData, event);
}

/* Neither end blocks: a full pipe already holds a wake, and the run loop
 * reads it empty. */
static bool CreateWakePipe(Window *window)
{
    int ends[2];
    if (pipe(ends) != 0)
        return false;
    for (int end = 0; end < 2; ++end)
    {
        (void)fcntl(ends[end], F_SETFL, O_NONBLOCK);
        (void)fcntl(ends[end], F_SETFD, FD_CLOEXEC);
    }
    window->wakeRead = ends[0];
    window->wakeWrite = ends[1];
    return true;
}

Window *WindowCreate(const WindowConfiguration *configuration)
{
    if (configuration == NULL || configuration->width <= 0 || configuration->height <= 0)
        return NULL;
    /* Recovery uses its own display connection on another thread. */
    const bool threaded = XInitThreads() != 0;
    Display *display = XOpenDisplay(NULL);
    if (display == NULL)
        return NULL;
    const int screen = DefaultScreen(display);
    Window *window = (Window *)PlatformAllocate(sizeof(*window), true);
    if (window == NULL)
    {
        XCloseDisplay(display);
        return NULL;
    }
    window->display = display;
    window->threaded = threaded;
    window->clientWidth = configuration->width;
    window->clientHeight = configuration->height;
    window->handle = XCreateSimpleWindow(display, RootWindow(display, screen), 0, 0,
                                         (unsigned int)configuration->width,
                                         (unsigned int)configuration->height, 0,
                                         BlackPixel(display, screen),
                                         BlackPixel(display, screen));
    if (window->handle == 0 || !CreateWakePipe(window))
    {
        if (window->handle != 0)
            XDestroyWindow(display, window->handle);
        PlatformFree(window);
        XCloseDisplay(display);
        return NULL;
    }
    XSelectInput(display, window->handle,
                 StructureNotifyMask | ExposureMask | FocusChangeMask | KeyPressMask |
                     KeyReleaseMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask);
    /* A held key repeats KeyPress alone. By default every repeat also sends
     * a KeyRelease, and input would count each one as a new press. */
    (void)XkbSetDetectableAutoRepeat(display, True, NULL);
    /* Every atom the window uses, in one round trip to the server. */
    char protocolsName[] = "WM_PROTOCOLS";
    char closeName[] = "WM_DELETE_WINDOW";
    char stateName[] = "_NET_WM_STATE";
    char fullscreenName[] = "_NET_WM_STATE_FULLSCREEN";
    char *atomNames[] = {protocolsName, closeName, stateName, fullscreenName};
    Atom atoms[sizeof(atomNames) / sizeof(atomNames[0])] = {0};
    (void)XInternAtoms(display, atomNames, (int)(sizeof(atoms) / sizeof(atoms[0])), False, atoms);
    window->protocolsAtom = atoms[0];
    window->closeAtom = atoms[1];
    window->stateAtom = atoms[2];
    window->fullscreenAtom = atoms[3];
    XSetWMProtocols(display, window->handle, &window->closeAtom, 1);
    char title[LAIUE_PLATFORM_PATH_CAPACITY];
    if (configuration->title == NULL ||
        !PlatformWideToUtf8(configuration->title, title, sizeof(title), NULL))
    {
        title[0] = 'L';
        title[1] = 'A';
        title[2] = 'I';
        title[3] = 'U';
        title[4] = 'E';
        title[5] = '\0';
    }
    XStoreName(display, window->handle, title);
    XMapWindow(display, window->handle);
    XFlush(display);
    window->nativeHandle.display = display;
    window->nativeHandle.window = (uintptr_t)window->handle;
    window->focused = true;
    return window;
}

void WindowDestroy(Window *window)
{
    if (window == NULL)
        return;
    if (window->display != NULL)
    {
        if (window->handle != 0)
            XDestroyWindow(window->display, window->handle);
        XCloseDisplay(window->display);
    }
    close(window->wakeRead);
    close(window->wakeWrite);
    PlatformFree(window);
}

void *WindowGetNativeHandle(const Window *window)
{
    return window == NULL ? NULL : (void *)&window->nativeHandle;
}

void WindowSetRawInputCallback(Window *window, RawInputCallback callback, void *userData)
{
    if (window == NULL)
        return;
    window->rawInputCallback = callback;
    window->rawInputUserData = userData;
}

void WindowGetClientSize(const Window *window, int32_t *width, int32_t *height)
{
    if (width != NULL)
        *width = window == NULL || window->unmapped ? 0 : window->clientWidth;
    if (height != NULL)
        *height = window == NULL || window->unmapped ? 0 : window->clientHeight;
}

bool WindowConsumeResize(Window *window)
{
    if (window == NULL || !window->resizePending)
        return false;
    window->resizePending = false;
    return true;
}

bool WindowConsumeFocusLoss(Window *window)
{
    if (window == NULL || !window->focusLossPending)
        return false;
    window->focusLossPending = false;
    return true;
}

/* Sleeps until an event, a wake or the WindowDeferNextFrame deadline. An event
 * Xlib has already read waits in its queue, where poll cannot see it. */
static void WaitForDeferredFrame(Window *window)
{
    if (XPending(window->display) != 0)
        return;
    struct pollfd sources[2] = {
        {.fd = ConnectionNumber(window->display), .events = POLLIN},
        {.fd = window->wakeRead, .events = POLLIN},
    };
    const int timeout =
        window->frameDeferSeconds < 0.0 ? -1 : (int)(window->frameDeferSeconds * 1000.0) + 1;
    (void)poll(sources, 2u, timeout);
    if ((sources[1].revents & POLLIN) == 0)
        return;
    char bytes[16];
    while (read(window->wakeRead, bytes, sizeof(bytes)) > 0)
    {
    }
}

void WindowRunLoop(Window *window, FrameCallback onFrame, void *userData)
{
    if (window == NULL)
        return;
    while (!window->closeRequested && window->handle != 0)
    {
        while (XPending(window->display) != 0)
        {
            XEvent event;
            XNextEvent(window->display, &event);
            ProcessEvent(window, &event);
        }
        window->frameDeferred = false;
        if (onFrame != NULL)
            onFrame(userData);
        if (window->closeRequested)
            break;
        /* A frame usually waits in the present. A window off the screen has
         * nothing to wait for, and efficiency mode spares frames out of focus. */
        if (window->frameDeferred)
            WaitForDeferredFrame(window);
        else if (window->unmapped ||
                 (!window->focused && WindowGetPowerPolicy() == WINDOW_POWER_EFFICIENCY))
            PlatformSleepMilliseconds(50u);
    }
}

void WindowDeferNextFrame(Window *window, double seconds)
{
    if (window == NULL)
        return;
    const double limited =
        seconds > WINDOW_LONGEST_DEFER_SECONDS ? WINDOW_LONGEST_DEFER_SECONDS : seconds;
    window->frameDeferred = true;
    window->frameDeferSeconds = limited >= 0.0 ? limited : -1.0;
}

void WindowWakeFrame(Window *window)
{
    if (window == NULL)
        return;
    /* A full pipe already holds a wake, so a failed write loses nothing. */
    const char byte = 0;
    const ssize_t written = write(window->wakeWrite, &byte, 1u);
    (void)written;
}

bool WindowConsumeRedraw(Window *window)
{
    if (window == NULL || !window->redrawPending)
        return false;
    window->redrawPending = false;
    return true;
}

void WindowSetMouseLook(Window *window, bool enabled)
{
    if (window != NULL)
        window->mouseLookEnabled = enabled;
}

bool WindowIsMouseLookEnabled(const Window *window)
{
    return window != NULL && window->mouseLookEnabled;
}

void WindowGetCursorClientPosition(const Window *window, int32_t *x, int32_t *y)
{
    if (x != NULL)
        *x = -1;
    if (y != NULL)
        *y = -1;
    if (window == NULL || window->display == NULL || window->handle == 0)
        return;
    X11Window root;
    X11Window child;
    int rootX = 0;
    int rootY = 0;
    int localX = 0;
    int localY = 0;
    unsigned int mask = 0u;
    if (XQueryPointer(window->display, window->handle, &root, &child, &rootX, &rootY,
                      &localX, &localY, &mask) != False)
    {
        if (x != NULL)
            *x = localX;
        if (y != NULL)
            *y = localY;
    }
}

float WindowConsumeMouseWheelSteps(Window *window)
{
    if (window == NULL)
        return 0.0f;
    const float result = window->wheelSteps;
    window->wheelSteps = 0.0f;
    return result;
}

uint32_t WindowConsumeText(Window *window, uint32_t *codepoints, uint32_t capacity)
{
    if (window == NULL || codepoints == NULL)
        return 0u;
    uint32_t written = 0u;
    while (written < capacity && window->textCount != 0u)
    {
        codepoints[written++] = window->text[window->textHead];
        window->textHead = (window->textHead + 1u) % WINDOW_TEXT_CAPACITY;
        window->textCount--;
    }
    return written;
}

void WindowSetFullscreen(Window *window, bool enabled)
{
    if (window == NULL || window->display == NULL || window->fullscreen == enabled)
        return;
    /* The window manager stretches the window over its monitor without a
     * frame and gives the old size back (EWMH _NET_WM_STATE). */
    XEvent event;
    memset(&event, 0, sizeof(event));
    event.xclient.type = ClientMessage;
    event.xclient.window = window->handle;
    event.xclient.message_type = window->stateAtom;
    event.xclient.format = 32;
    event.xclient.data.l[0] = enabled ? 1 : 0; /* _NET_WM_STATE_ADD or _REMOVE */
    event.xclient.data.l[1] = (long)window->fullscreenAtom;
    event.xclient.data.l[3] = 1; /* asked by an application */
    XSendEvent(window->display, DefaultRootWindow(window->display), False,
               SubstructureRedirectMask | SubstructureNotifyMask, &event);
    XFlush(window->display);
    window->fullscreen = enabled;
}

bool WindowIsFullscreen(const Window *window)
{
    return window != NULL && window->fullscreen;
}

void WindowSetSurfaceCallback(Window *window, SurfaceCallback callback, void *userData)
{
    // Поверхность окна X11 живёт вместе с окном и не меняется.
    (void)window;
    (void)callback;
    (void)userData;
}

float WindowGetContentScale(const Window *window)
{
    // Xft.dpi из ресурсов сервера — по нему масштабируют интерфейс GTK и Qt.
    // Без него точка равна пикселю.
    const char *resources =
        window != NULL && window->display != NULL ? XResourceManagerString(window->display) : NULL;
    static const char key[] = "Xft.dpi:";
    for (const char *line = resources; line != NULL && *line != '\0';)
    {
        if (strncmp(line, key, sizeof(key) - 1u) == 0)
        {
            const char *cursor = line + sizeof(key) - 1u;
            while (*cursor == ' ' || *cursor == '\t')
                ++cursor;
            // Целая часть и дробная: strtod зависит от локали процесса.
            float dpi = 0.0f;
            while (*cursor >= '0' && *cursor <= '9')
                dpi = dpi * 10.0f + (float)(*cursor++ - '0');
            if (*cursor == '.')
            {
                ++cursor;
                float unit = 0.1f;
                while (*cursor >= '0' && *cursor <= '9')
                {
                    dpi += unit * (float)(*cursor++ - '0');
                    unit *= 0.1f;
                }
            }
            return dpi >= 48.0f && dpi <= 960.0f ? dpi / 96.0f : 1.0f;
        }
        line = strchr(line, '\n');
        if (line != NULL)
            ++line;
    }
    return 1.0f;
}

// Политика энергопотребления процесса, WINDOW_POWER_*. У Linux нет режима
// эффективности, который процесс включал бы себе сам: политика только
// хранится.
static volatile uint32_t powerPolicy = WINDOW_POWER_AUTO;

bool WindowSetPowerPolicy(uint32_t policy)
{
    if (policy <= WINDOW_POWER_PERFORMANCE)
        PlatformAtomicStoreU32Release(&powerPolicy, policy);
    return false;
}

uint32_t WindowGetPowerPolicy(void)
{
    return PlatformAtomicLoadU32Acquire(&powerPolicy);
}

void WindowRequestClose(Window *window)
{
    if (window != NULL)
        window->closeRequested = true;
}

static void DrawRecovery(Display *display, X11Window dialog)
{
    const int screen = DefaultScreen(display);
    GC gc = DefaultGC(display, screen);
    static const char message[] = "The current frame has stopped responding.";
    static const char warning[] = "Force quitting will lose unsaved changes.";
    XDrawString(display, dialog, gc, 20, 32, message, (int)sizeof(message) - 1);
    XDrawString(display, dialog, gc, 20, 55, warning, (int)sizeof(warning) - 1);
    XDrawRectangle(display, dialog, gc, 44, 80, 120, 34);
    XDrawRectangle(display, dialog, gc, 196, 80, 120, 34);
    XDrawString(display, dialog, gc, 74, 101, "Wait (Esc)", 10);
    XDrawString(display, dialog, gc, 226, 101, "Force quit", 10);
}

static bool RecoveryPrompt(const volatile uint32_t *active, uint32_t frame)
{
    Display *display = XOpenDisplay(NULL);
    if (!display)
        return false;
    const int screen = DefaultScreen(display);
    X11Window dialog = XCreateSimpleWindow(
        display, RootWindow(display, screen), (DisplayWidth(display, screen) - 360) / 2,
        (DisplayHeight(display, screen) - 140) / 2, 360u, 140u, 1u, BlackPixel(display, screen),
        WhitePixel(display, screen));
    XStoreName(display, dialog, "Laiue - frame stalled");
    Atom closeAtom = XInternAtom(display, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(display, dialog, &closeAtom, 1);
    XSelectInput(display, dialog,
                 ExposureMask | KeyPressMask | ButtonPressMask | ButtonReleaseMask);
    XMapRaised(display, dialog);
    bool pressed = false;
    bool quit = false;
    while (PlatformAtomicLoadU32Acquire(active) == frame)
    {
        if (!XPending(display))
        {
            struct pollfd descriptor = {ConnectionNumber(display), POLLIN, 0};
            (void)poll(&descriptor, 1, 50);
            continue;
        }
        XEvent event;
        XNextEvent(display, &event);
        if (event.type == Expose)
            DrawRecovery(display, dialog);
        if ((event.type == ClientMessage && (Atom)event.xclient.data.l[0] == closeAtom) ||
            (event.type == KeyPress && XLookupKeysym(&event.xkey, 0) == XK_Escape))
            break;
        if ((event.type == ButtonPress || event.type == ButtonRelease) &&
            event.xbutton.button == Button1)
        {
            const int x = event.xbutton.x;
            const bool row = event.xbutton.y >= 80 && event.xbutton.y <= 114;
            const bool overQuit = row && x >= 196 && x <= 316;
            if (event.type == ButtonPress)
                pressed = overQuit;
            else if ((pressed && overQuit) || (row && x >= 44 && x <= 164))
            {
                quit = pressed && overQuit;
                break;
            }
        }
    }
    XDestroyWindow(display, dialog);
    XCloseDisplay(display);
    return quit;
}

static void ForceQuit(void)
{
    _exit(1);
}

void WindowRunGuardedLoop(Window *window, FrameCallback frame, void *context, uint32_t timeoutMs)
{
    FrameGuardRun(window, frame, context, window != NULL && window->threaded ? timeoutMs : 0u,
                  WindowRunLoop, RecoveryPrompt, ForceQuit);
}

void WindowRunGuardedTask(Window *window, FrameCallback task, void *context, uint32_t timeoutMs)
{
    FrameGuardRun(window, task, context, window != NULL && window->threaded ? timeoutMs : 0u, NULL,
                  RecoveryPrompt, ForceQuit);
}
