#pragma once

#include <stdbool.h>
#include <stdint.h>

/* One owner, one IPv4 loopback listener and at most one accepted socket.
 * Accept and transfers return zero on would-block and -1 on failure/EOF. */
typedef struct PlatformHttpIo
{
    uintptr_t listener;
    uintptr_t client;
} PlatformHttpIo;

bool PlatformHttpListen(PlatformHttpIo *io, uint16_t *port);
int32_t PlatformHttpAccept(PlatformHttpIo *io);
int32_t PlatformHttpReceive(PlatformHttpIo *io, void *data, uint32_t size);
int32_t PlatformHttpSend(PlatformHttpIo *io, const void *data, uint32_t size);
void PlatformHttpDisconnect(PlatformHttpIo *io);
void PlatformHttpClose(PlatformHttpIo *io);
