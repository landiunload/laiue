#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Accept and transfers return zero on would-block and -1 on failure/EOF. */
typedef struct PlatformHttpListener
{
    uintptr_t listener;
} PlatformHttpListener;

typedef struct PlatformHttpIo
{
    uintptr_t client;
} PlatformHttpIo;

bool PlatformHttpListen(PlatformHttpListener *io, uint16_t *port);
int32_t PlatformHttpAccept(const PlatformHttpListener *source, PlatformHttpIo *io);
int32_t PlatformHttpReceive(PlatformHttpIo *io, void *data, uint32_t size);
int32_t PlatformHttpSend(PlatformHttpIo *io, const void *data, uint32_t size);
void PlatformHttpDisconnect(PlatformHttpIo *io);
void PlatformHttpClose(PlatformHttpListener *io);
