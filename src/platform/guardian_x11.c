#define _POSIX_C_SOURCE 200809L
#include "platform/guardian.h"

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <string.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

typedef struct Dialog
{
    Display *display;
    Window window;
    Atom protocols;
    Atom close;
    GuardianMenu menu;
    int pressed;
} Dialog;

static void Draw(Dialog *dialog)
{
    Display *display = dialog->display;
    const Window window = dialog->window;
    GC gc = DefaultGC(display, DefaultScreen(display));
    const bool confirm = dialog->menu.confirming;
    const char *status =
        confirm ? "Unsaved progress will be lost." : "The game runs in a separate process.";
    if (dialog->menu.failed)
        status = "Could not stop the game. Try again.";
    if (dialog->menu.stopping)
        status = "Waiting for the game to stop...";
    XClearWindow(display, window);
    XDrawString(display, window, gc, 28, 37, status, (int)strlen(status));
    if (!dialog->menu.stopping)
    {
        /* A second click at Exit must cancel, never confirm. */
        const char *left = confirm ? "Force quit (Y)" : "Wait (Esc)";
        const char *right = confirm ? "Cancel (Esc)" : "Exit game... (E)";
        XDrawRectangle(display, window, gc, 28, 88, 152u, 38u);
        XDrawRectangle(display, window, gc, 220, 88, 152u, 38u);
        XDrawString(display, window, gc, 58, 112, left, (int)strlen(left));
        XDrawString(display, window, gc, 246, 112, right, (int)strlen(right));
    }
    XStoreName(display, window, confirm ? "Laiue - Confirm exit" : "Laiue - Recovery");
    XFlush(display);
}

static bool Input(Dialog *dialog, XEvent *event, GuardianCommand *command)
{
    const bool confirm = dialog->menu.confirming;
    if (event->type == ClientMessage && event->xclient.message_type == dialog->protocols &&
        event->xclient.format == 32 && (Atom)event->xclient.data.l[0] == dialog->close)
        *command = GUARD_CLOSE;
    else if (event->type == KeyPress)
    {
        const KeySym key = XLookupKeysym(&event->xkey, 0);
        if (key == XK_Escape)
            *command = confirm ? GUARD_CANCEL : GUARD_WAIT;
        else if (key == XK_e)
            *command = GUARD_EXIT;
        else if (key == XK_y)
            *command = GUARD_FORCE;
        else
            return false;
    }
    else if ((event->type == ButtonPress || event->type == ButtonRelease) &&
             event->xbutton.button == Button1)
    {
        const int x = event->xbutton.x;
        int hit = 0;
        if (event->xbutton.y >= 88 && event->xbutton.y <= 126)
            hit = x >= 28 && x <= 180 ? 1 : (x >= 220 && x <= 372 ? 2 : 0);
        const int pressed = dialog->pressed;
        dialog->pressed = event->type == ButtonPress ? hit : 0;
        if (event->type == ButtonPress || !hit || hit != pressed)
            return false;
        if (hit == 1)
            *command = confirm ? GUARD_FORCE : GUARD_WAIT;
        else
            *command = confirm ? GUARD_CANCEL : GUARD_EXIT;
    }
    else
        return false;
    dialog->pressed = 0;
    return true;
}

static int Monitor(Dialog *dialog, pid_t child, int signals)
{
    struct pollfd fds[] = {{ConnectionNumber(dialog->display), POLLIN, 0}, {signals, POLLIN, 0}};
    for (;;)
    {
        int status;
        const pid_t result = waitpid(child, &status, WNOHANG);
        if (result == child)
        {
            if (WIFEXITED(status))
                return WEXITSTATUS(status);
            if (WIFSIGNALED(status))
                return dialog->menu.stopping && WTERMSIG(status) == SIGKILL
                           ? GUARD_FORCED
                           : 128 + WTERMSIG(status);
        }
        if (result < 0)
        {
            if (errno == EINTR)
                continue;
            return GUARD_ERROR;
        }
        if (!XPending(dialog->display))
        {
            /* Sleep until input or child exit, even with a suspended game. */
            if (poll(fds, 2, -1) < 0)
            {
                if (errno == EINTR)
                    continue;
                return GUARD_ERROR;
            }
            if ((fds[0].revents | fds[1].revents) & (POLLERR | POLLHUP | POLLNVAL))
                return GUARD_ERROR;
            if (fds[1].revents & POLLIN)
            {
                struct signalfd_siginfo signalInfo;
                if (read(signals, &signalInfo, sizeof(signalInfo)) < 0 && errno != EINTR &&
                    errno != EAGAIN)
                    return GUARD_ERROR;
            }
            continue;
        }
        XEvent event;
        XNextEvent(dialog->display, &event);
        if (event.type == Expose && event.xexpose.count == 0)
            Draw(dialog);
        GuardianCommand command;
        if (!Input(dialog, &event, &command))
            continue;
        const GuardianAction action = GuardianSelect(&dialog->menu, command);
        if (action == GUARD_MINIMIZE)
            XIconifyWindow(dialog->display, dialog->window, DefaultScreen(dialog->display));
        if (action == GUARD_TERMINATE && kill(child, SIGKILL) < 0 && errno != ESRCH)
            GuardianFailed(&dialog->menu);
        if (action == GUARD_TERMINATE || action == GUARD_REDRAW)
            Draw(dialog);
    }
}

static int Launch(Display *display, char **args)
{
    /* No other reaper can release this PID between waitpid and kill, even
     * when our own launcher inherited SIG_IGN or SA_NOCLDWAIT. */
    struct sigaction action = {.sa_handler = SIG_DFL, .sa_flags = SA_NOCLDSTOP};
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGCHLD, &action, NULL) != 0 ||
        fcntl(ConnectionNumber(display), F_SETFD, FD_CLOEXEC) < 0)
        return GUARD_ERROR;
    sigset_t mask, original;
    sigemptyset(&mask);
    sigaddset(&mask, SIGCHLD);
    if (sigprocmask(SIG_BLOCK, &mask, &original) != 0)
        return GUARD_ERROR;
    const int signals = signalfd(-1, &mask, SFD_CLOEXEC | SFD_NONBLOCK);
    if (signals < 0)
        return GUARD_ERROR;

    const int screen = DefaultScreen(display);
    Dialog dialog = {.display = display,
                     .protocols = XInternAtom(display, "WM_PROTOCOLS", False),
                     .close = XInternAtom(display, "WM_DELETE_WINDOW", False)};
    dialog.window = XCreateSimpleWindow(display, RootWindow(display, screen),
                                        (DisplayWidth(display, screen) - 400) / 2,
                                        (DisplayHeight(display, screen) - 154) / 2, 400u, 154u, 1u,
                                        BlackPixel(display, screen), WhitePixel(display, screen));
    XSizeHints hints = {.flags = PMinSize | PMaxSize,
                        .min_width = 400,
                        .max_width = 400,
                        .min_height = 154,
                        .max_height = 154};
    XSetWMNormalHints(display, dialog.window, &hints);
    const unsigned long pid = (unsigned long)getpid();
    XChangeProperty(display, dialog.window, XInternAtom(display, "_NET_WM_PID", False), XA_CARDINAL,
                    32, PropModeReplace, (const unsigned char *)&pid, 1);
    if (!XSetWMProtocols(display, dialog.window, &dialog.close, 1))
    {
        close(signals);
        return GUARD_ERROR;
    }
    XSelectInput(display, dialog.window,
                 ExposureMask | KeyPressMask | ButtonPressMask | ButtonReleaseMask);
    XMapWindow(display, dialog.window);
    Draw(&dialog);
    XSync(display, False);

    int code = GUARD_ERROR;
    pid_t child = -1;
    /* Only the guardian needs to route SIGCHLD through signalfd. */
    posix_spawnattr_t attributes;
    if (posix_spawnattr_init(&attributes) == 0)
    {
        const bool launched = posix_spawnattr_setsigmask(&attributes, &original) == 0 &&
                              posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETSIGMASK) == 0 &&
                              posix_spawn(&child, args[0], NULL, &attributes, args, environ) == 0;
        posix_spawnattr_destroy(&attributes);
        if (launched && child > 0)
            code = Monitor(&dialog, child, signals);
    }
    close(signals);
    return code;
}

int main(int argc, char **argv)
{
    struct stat game, self;
    if (argc < 2 || argv[1][0] != '/' || stat(argv[1], &game) || !S_ISREG(game.st_mode) ||
        stat("/proc/self/exe", &self) || (self.st_dev == game.st_dev && self.st_ino == game.st_ino))
        return GUARD_ERROR;
    Display *display = XOpenDisplay(NULL);
    if (!display)
        return GUARD_ERROR;
    const int code = Launch(display, argv + 1);
    XCloseDisplay(display);
    return code;
}
