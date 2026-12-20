#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1
#endif

#include "platform/worker.h"
#include "platform/system.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <crt_externs.h>
#elif defined(__GLIBC__)
#if __GLIBC_PREREQ(2, 34)
#define WORKER_HAS_CLOSEFROM 1
#endif
#endif

#define WORKER_SOCKET 3
#define WORKER_ARGUMENT "--laiue-worker-v1"

/* Queue each complete message before the other end reads it. Nonblocking
 * I/O makes an unusually small socket buffer a failure, never a deadlock.
 * A stream avoids Darwin's smaller local datagram size limit. */
static bool Transfer(int descriptor, PlatformWorkerPacket *packet, bool writing)
{
    unsigned char *data = (unsigned char *)packet;
    size_t remaining = sizeof(*packet);
    while (remaining != 0u)
    {
        ssize_t count = writing ? send(descriptor, data, remaining, MSG_DONTWAIT | MSG_NOSIGNAL)
                                : recv(descriptor, data, remaining, MSG_DONTWAIT);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return false;
        data += count;
        remaining -= (size_t)count;
    }
    return true;
}

#if !defined(__APPLE__) && !defined(WORKER_HAS_CLOSEFROM)
/* musl has no closefrom spawn action. Linux applications opening other
 * descriptors concurrently with this snapshot must use O_CLOEXEC. */
static bool CloseOthers(posix_spawn_file_actions_t *actions)
{
    DIR *directory = opendir("/proc/self/fd");
    if (directory == NULL)
        return false;
    bool ok = false;
    for (;;)
    {
        errno = 0;
        const struct dirent *entry = readdir(directory);
        if (entry == NULL)
        {
            ok = errno == 0;
            break;
        }
        char *end = NULL;
        long fd = strtol(entry->d_name, &end, 10);
        if (*end == '\0' && fd > WORKER_SOCKET && fd <= INT_MAX && fd != dirfd(directory) &&
            posix_spawn_file_actions_addclose(actions, (int)fd) != 0)
            break;
    }
    closedir(directory);
    return ok;
}
#endif

static bool Spawn(char *path, int source, pid_t *child)
{
    posix_spawn_file_actions_t actions;
    if (posix_spawn_file_actions_init(&actions) != 0)
        return false;
    /* Remap the socket first, even if a closed standard descriptor was
     * reused for it. Never wire the caller's terminal to a provider. */
    bool ok =
        posix_spawn_file_actions_adddup2(&actions, source, WORKER_SOCKET) == 0 &&
        posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDWR, 0) == 0 &&
        posix_spawn_file_actions_adddup2(&actions, STDIN_FILENO, STDOUT_FILENO) == 0 &&
        posix_spawn_file_actions_adddup2(&actions, STDIN_FILENO, STDERR_FILENO) == 0;
    char *args[] = {path, WORKER_ARGUMENT, NULL};
#if defined(__APPLE__)
    posix_spawnattr_t attributes;
    if (ok && posix_spawnattr_init(&attributes) == 0)
    {
        ok = posix_spawnattr_setflags(&attributes, POSIX_SPAWN_CLOEXEC_DEFAULT) == 0 &&
             posix_spawn(child, path, &actions, &attributes, args, *_NSGetEnviron()) == 0;
        posix_spawnattr_destroy(&attributes);
    }
    else
        ok = false;
#else
#if defined(WORKER_HAS_CLOSEFROM)
    ok = ok && posix_spawn_file_actions_addclosefrom_np(&actions, WORKER_SOCKET + 1) == 0;
#else
    ok = ok && CloseOthers(&actions);
#endif
    ok = ok && posix_spawn(child, path, &actions, NULL, args, environ) == 0;
#endif
    posix_spawn_file_actions_destroy(&actions);
    return ok;
}

static uint32_t WaitForWorker(pid_t child, uint32_t timeoutMs)
{
    uint64_t start = PlatformMonotonicMilliseconds();
    int status = 0;
    for (;;)
    {
        pid_t result = waitpid(child, &status, WNOHANG);
        if (result == child)
            return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? PLATFORM_WORKER_OK
                                                                 : PLATFORM_WORKER_FAILED;
        if (result < 0 && errno != EINTR)
            return PLATFORM_WORKER_IO_ERROR;
        if (PlatformMonotonicMilliseconds() - start >= timeoutMs)
            break;
        PlatformSleepMilliseconds(1u);
    }
    if (kill(child, SIGKILL) != 0 && errno != ESRCH)
        return PLATFORM_WORKER_IO_ERROR;
    pid_t result;
    do
    {
        result = waitpid(child, &status, 0);
    } while (result < 0 && errno == EINTR);
    return result == child ? PLATFORM_WORKER_TIMEOUT : PLATFORM_WORKER_IO_ERROR;
}

uint32_t PlatformWorkerRun(const wchar_t *executable, uint32_t timeoutMs,
                           PlatformWorkerPacket *packet)
{
    char path[LAIUE_PLATFORM_PATH_CAPACITY * 4u];
    if (executable == NULL || executable[0] != L'/' ||
        !PlatformWideToUtf8(executable, path, sizeof(path), NULL))
        return PLATFORM_WORKER_LAUNCH_FAILED;
    /* Keep exclusive ownership of the child's wait status through timeout.
     * The application must not change this policy or reap our worker. */
    struct sigaction action;
    if (sigaction(SIGCHLD, NULL, &action) != 0 || action.sa_handler == SIG_IGN ||
        (action.sa_flags & SA_NOCLDWAIT) != 0)
        return PLATFORM_WORKER_LAUNCH_FAILED;

    int pair[2];
#if defined(__APPLE__)
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0)
        return PLATFORM_WORKER_IO_ERROR;
    bool ready =
        fcntl(pair[0], F_SETFD, FD_CLOEXEC) == 0 && fcntl(pair[1], F_SETFD, FD_CLOEXEC) == 0;
#else
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0)
        return PLATFORM_WORKER_IO_ERROR;
    bool ready = true;
#endif
    /* dup2 must clear close-on-exec on the child's descriptor. */
    int local = pair[1] == WORKER_SOCKET ? pair[1] : pair[0];
    int remote = pair[1] == WORKER_SOCKET ? pair[0] : pair[1];
    uint32_t status = PLATFORM_WORKER_IO_ERROR;
    pid_t child;
    if (ready && Transfer(local, packet, true))
        status = Spawn(path, remote, &child) ? PLATFORM_WORKER_OK : PLATFORM_WORKER_LAUNCH_FAILED;
    close(remote);
    if (status == PLATFORM_WORKER_OK)
    {
        status = WaitForWorker(child, timeoutMs);
        if (status == PLATFORM_WORKER_OK && !Transfer(local, packet, false))
            status = PLATFORM_WORKER_PROTOCOL;
    }
    close(local);
    return status;
}

uint32_t PlatformWorkerServe(int argc, char **argv, PlatformWorkerHandler handler, void *context)
{
    if (argc != 2 || argv == NULL || argv[1] == NULL || strcmp(argv[1], WORKER_ARGUMENT) != 0 ||
        handler == NULL)
        return PLATFORM_WORKER_PROTOCOL;
    PlatformWorkerPacket packet;
    uint32_t status = PLATFORM_WORKER_PROTOCOL;
    if (fcntl(WORKER_SOCKET, F_SETFD, FD_CLOEXEC) == 0 && Transfer(WORKER_SOCKET, &packet, false))
    {
        handler(&packet, context);
        status =
            Transfer(WORKER_SOCKET, &packet, true) ? PLATFORM_WORKER_OK : PLATFORM_WORKER_IO_ERROR;
    }
    close(WORKER_SOCKET);
    return status;
}
