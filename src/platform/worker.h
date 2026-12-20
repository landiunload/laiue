#pragma once

#include <stdint.h>
#include <wchar.h>

#define PLATFORM_WORKER_OK 0u
#define PLATFORM_WORKER_LAUNCH_FAILED 1u
#define PLATFORM_WORKER_FAILED 2u
#define PLATFORM_WORKER_TIMEOUT 3u
#define PLATFORM_WORKER_PROTOCOL 4u
#define PLATFORM_WORKER_IO_ERROR 5u

/* Private transport between two processes on the same machine. */
typedef struct PlatformWorkerPacket
{
    uint32_t marker;
    uint32_t attempt;
    uint32_t code;
    uint32_t size;
    uint8_t bytes[4096];
} PlatformWorkerPacket;

typedef void (*PlatformWorkerHandler)(PlatformWorkerPacket *packet, void *context);
uint32_t PlatformWorkerRun(const wchar_t *executable, uint32_t timeoutMs,
                           PlatformWorkerPacket *packet);
uint32_t PlatformWorkerServe(int argc, char **argv, PlatformWorkerHandler handler, void *context);

/* One coordinating thread owns a session. Exchange starts it lazily.
 * After any failed exchange the owner closes it before trying again. */
typedef struct PlatformWorkerSession PlatformWorkerSession;
uint32_t PlatformWorkerExchange(PlatformWorkerSession **session, const wchar_t *executable,
                                uint32_t timeoutMs, PlatformWorkerPacket *packet);
void PlatformWorkerClose(PlatformWorkerSession *session);
