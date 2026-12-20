#pragma once

#include "platform/window.h"

typedef void (*FrameLoop)(Window *window, FrameCallback frame, void *context);
typedef bool (*FramePrompt)(const volatile uint32_t *active, uint32_t frame);

/* The prompt runs on a separate thread. It must return when the frame ends.
 * True requests immediate process termination while the same frame is stuck.
 * A NULL loop runs the callback once without accessing the native window. */
void FrameGuardRun(Window *window, FrameCallback frame, void *context, uint32_t timeoutMs,
                   FrameLoop loop, FramePrompt prompt, void (*forceQuit)(void));

void WindowRunGuardedLoop(Window *window, FrameCallback frame, void *context, uint32_t timeoutMs);
void WindowRunGuardedTask(Window *window, FrameCallback task, void *context, uint32_t timeoutMs);
