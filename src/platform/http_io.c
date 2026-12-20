#if defined(__linux__)
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#elif defined(__APPLE__)
#define _DARWIN_C_SOURCE 1
#endif

#include "platform/http_io.h"

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>

typedef SOCKET HttpSocket;
typedef int AddressSize;
#define CloseSocket closesocket
#define NO_SOCKET INVALID_SOCKET

static bool NoProgress(void)
{
    const int error = WSAGetLastError();
    return error == WSAEWOULDBLOCK || error == WSAEINTR;
}
#else
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

typedef int HttpSocket;
typedef socklen_t AddressSize;
#define CloseSocket close
#define NO_SOCKET (-1)

static bool NoProgress(void)
{
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
}
#endif

static bool Prepare(HttpSocket fd)
{
#if defined(_WIN32)
    u_long enabled = 1u;
    return SetHandleInformation((HANDLE)fd, HANDLE_FLAG_INHERIT, 0) != 0 &&
           ioctlsocket(fd, FIONBIO, &enabled) == 0;
#elif defined(__APPLE__)
    const int enabled = 1;
    return fcntl(fd, F_SETFD, FD_CLOEXEC) == 0 && fcntl(fd, F_SETFL, O_NONBLOCK) == 0 &&
           setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled)) == 0;
#else
    (void)fd; /* Linux sets both flags atomically at socket/accept4. */
    return true;
#endif
}

bool PlatformHttpListen(PlatformHttpIo *io, uint16_t *port)
{
#if defined(_WIN32)
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0)
        return false;
#endif
#if defined(__linux__)
    HttpSocket fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_TCP);
#else
    HttpSocket fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
#endif
    struct sockaddr_in local = {0};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    local.sin_port = htons(*port);
    AddressSize length = (AddressSize)sizeof(local);
    if (fd == NO_SOCKET || !Prepare(fd))
        goto fail;
#if defined(_WIN32)
    const int exclusive = 1;
    if (setsockopt(fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&exclusive,
                   (int)sizeof(exclusive)) != 0)
        goto fail;
#endif
    if (bind(fd, (const struct sockaddr *)&local, length) != 0 || listen(fd, 8) != 0 ||
        getsockname(fd, (struct sockaddr *)&local, &length) != 0)
        goto fail;
    io->listener = (uintptr_t)fd;
    io->client = (uintptr_t)NO_SOCKET;
    *port = ntohs(local.sin_port);
    return true;

fail:
    if (fd != NO_SOCKET)
        CloseSocket(fd);
#if defined(_WIN32)
    WSACleanup();
#endif
    return false;
}

int32_t PlatformHttpAccept(PlatformHttpIo *io)
{
    struct sockaddr_in peer = {0};
    AddressSize length = (AddressSize)sizeof(peer);
#if defined(__linux__)
    HttpSocket fd = accept4((HttpSocket)io->listener, (struct sockaddr *)&peer, &length,
                            SOCK_NONBLOCK | SOCK_CLOEXEC);
#else
    HttpSocket fd = accept((HttpSocket)io->listener, (struct sockaddr *)&peer, &length);
#endif
    if (fd == NO_SOCKET)
        return NoProgress() ? 0 : -1;
    if (peer.sin_family != AF_INET || peer.sin_addr.s_addr != htonl(INADDR_LOOPBACK) ||
        !Prepare(fd))
    {
        CloseSocket(fd);
        return -1;
    }
    io->client = (uintptr_t)fd;
    return 1;
}

int32_t PlatformHttpReceive(PlatformHttpIo *io, void *data, uint32_t size)
{
#if defined(_WIN32)
    const int n = recv((HttpSocket)io->client, data, (int)size, 0);
#else
    const ssize_t n = recv((HttpSocket)io->client, data, size, 0);
#endif
    if (n < 0 && NoProgress())
        return 0;
    return n > 0 ? (int32_t)n : -1;
}

int32_t PlatformHttpSend(PlatformHttpIo *io, const void *data, uint32_t size)
{
#if defined(_WIN32)
    const int n = send((HttpSocket)io->client, data, (int)size, 0);
#elif defined(__APPLE__)
    const ssize_t n = send((HttpSocket)io->client, data, size, 0);
#else
    const ssize_t n = send((HttpSocket)io->client, data, size, MSG_NOSIGNAL);
#endif
    if (n < 0 && NoProgress())
        return 0;
    return n > 0 ? (int32_t)n : -1;
}

void PlatformHttpDisconnect(PlatformHttpIo *io)
{
    if (io->client != (uintptr_t)NO_SOCKET)
    {
        CloseSocket((HttpSocket)io->client);
        io->client = (uintptr_t)NO_SOCKET;
    }
}

void PlatformHttpClose(PlatformHttpIo *io)
{
    PlatformHttpDisconnect(io);
    CloseSocket((HttpSocket)io->listener);
#if defined(_WIN32)
    WSACleanup();
#endif
}
