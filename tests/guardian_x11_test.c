#define _POSIX_C_SOURCE 200809L
#include "platform/system.h"
#include "test_runtime.h"

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

/* The launcher and the game both leave if the test is interrupted. */
static bool BindToParent(void)
{
    const pid_t parent = getppid();
    return parent > 1 && prctl(PR_SET_PDEATHSIG, SIGKILL) == 0 && getppid() == parent;
}

static int Game(int argc, char **argv)
{
    if (argc != 3 || strcmp(argv[1], "argument with spaces"))
        return 1;
    if (!strcmp(argv[2], "normal"))
        return 37;
    const pid_t pid = getpid();
    if (!strcmp(argv[2], "stop") && BindToParent() &&
        write(STDOUT_FILENO, &pid, sizeof(pid)) == (ssize_t)sizeof(pid))
        raise(SIGSTOP);
    return 1;
}

static bool Stopped(pid_t pid)
{
    char path[64];
    snprintf(path, sizeof(path), "/proc/%ld/status", (long)pid);
    FILE *file = fopen(path, "r");
    if (!file)
        return false;
    char line[256];
    char state = 0;
    while (fgets(line, sizeof(line), file) && sscanf(line, "State: %c", &state) != 1)
    {
    }
    fclose(file);
    return state == 'T';
}

static Window FindMenu(Display *display, pid_t pid)
{
    Window root, parent, *windows = NULL;
    unsigned int count;
    if (!XQueryTree(display, DefaultRootWindow(display), &root, &parent, &windows, &count))
        return None;
    const Atom property = XInternAtom(display, "_NET_WM_PID", False);
    Window menu = None;
    for (unsigned int i = 0; i < count && menu == None; ++i)
    {
        Atom type;
        int format;
        unsigned long items, remaining;
        unsigned char *data = NULL;
        if (XGetWindowProperty(display, windows[i], property, 0, 1, False, XA_CARDINAL, &type,
                               &format, &items, &remaining, &data) == Success &&
            type == XA_CARDINAL && format == 32 && items == 1 && data &&
            *(unsigned long *)data == (unsigned long)pid)
            menu = windows[i];
        XFree(data);
    }
    XFree(windows);
    return menu;
}

static bool ExerciseMenu(Display *display, pid_t guardian, pid_t game)
{
    const char *titles[] = {"Laiue - Recovery", "Laiue - Confirm exit"};
    const KeySym keys[] = {XK_e, XK_Escape, XK_e, XK_y};
    const uint64_t deadline = PlatformMonotonicMilliseconds() + 5000u;
    Window menu = None;
    for (size_t step = 0; step < sizeof(keys) / sizeof(*keys);)
    {
        if (PlatformMonotonicMilliseconds() >= deadline)
            return false;
        if (menu == None)
            menu = FindMenu(display, guardian);
        char *title = NULL;
        const bool ready = menu != None && XFetchName(display, menu, &title) && title &&
                           !strcmp(title, titles[step % 2u]) && Stopped(game);
        XFree(title);
        if (!ready)
        {
            PlatformSleepMilliseconds(5u);
            continue;
        }
        XEvent event = {.xkey = {.type = KeyPress,
                                 .display = display,
                                 .window = menu,
                                 .root = DefaultRootWindow(display),
                                 .same_screen = True,
                                 .keycode = XKeysymToKeycode(display, keys[step])}};
        if (!XSendEvent(display, menu, False, KeyPressMask, &event))
            return false;
        XFlush(display);
        ++step;
    }
    return true;
}

static bool Check(Display *display, const char *guardian, const char *game, const char *mode,
                  int expected)
{
    int channel[2];
    if (pipe(channel))
        return false;
    const pid_t child = fork();
    if (!child)
    {
        close(channel[0]);
        if (BindToParent() && dup2(channel[1], STDOUT_FILENO) >= 0)
            execl(guardian, guardian, game, "argument with spaces", mode, (char *)NULL);
        _exit(1);
    }
    close(channel[1]);
    pid_t pid = 0;
    bool valid = child > 0;
    if (valid && expected == 124)
    {
        struct pollfd ready = {.fd = channel[0], .events = POLLIN};
        valid = poll(&ready, 1, 5000) > 0 &&
                read(channel[0], &pid, sizeof(pid)) == (ssize_t)sizeof(pid) && pid > 1 &&
                ExerciseMenu(display, child, pid);
    }
    close(channel[0]);
    const uint64_t deadline = PlatformMonotonicMilliseconds() + 5000u;
    while (child > 0)
    {
        int status;
        const pid_t done = waitpid(child, &status, WNOHANG);
        if (done == child)
            return valid && WIFEXITED(status) && WEXITSTATUS(status) == expected &&
                   (!pid || (kill(pid, 0) < 0 && errno == ESRCH));
        if (done < 0 && errno != EINTR)
            return false;
        if (!valid || PlatformMonotonicMilliseconds() >= deadline)
        {
            kill(child, SIGKILL);
            while (waitpid(child, NULL, 0) < 0 && errno == EINTR)
            {
            }
            return false;
        }
        PlatformSleepMilliseconds(5u);
    }
    return false;
}

int main(int argc, char **argv)
{
    if (argc > 1)
        return Game(argc, argv);
    const char *isolated = getenv("LAIUE_GUARDIAN_XVFB");
    if (!isolated || strcmp(isolated, "1"))
        return 125;
    /* A missing display is an error in the dedicated Xvfb CI step. Avoid
     * launching a second controller if a broken launcher drops argv. */
    if (!getenv("DISPLAY") || unsetenv("LAIUE_GUARDIAN_XVFB"))
        return 1;
    char self[PATH_MAX], guardian[PATH_MAX];
    const ssize_t length = readlink("/proc/self/exe", self, sizeof(self));
    if (length <= 0 || (size_t)length >= sizeof(self))
        return 1;
    self[length] = '\0';
    const char *slash = strrchr(self, '/');
    if (!slash || (size_t)(slash - self) + sizeof("/laiue_guardian") > sizeof(guardian))
        return 1;
    memcpy(guardian, self, (size_t)(slash - self));
    memcpy(guardian + (slash - self), "/laiue_guardian", sizeof("/laiue_guardian"));
    Display *display = XOpenDisplay(NULL);
    if (!display)
        return 1;
    const bool success = Check(display, guardian, self, "normal", 37) &&
                         Check(display, guardian, "/proc/self/status", "invalid", 125) &&
                         Check(display, guardian, self, "stop", 124);
    XCloseDisplay(display);
    if (!success)
    {
        LaiueTestRuntimeWrite("X11 recovery menu failed\n");
        return 1;
    }
    LAIUE_TEST_SUCCESS();
}
