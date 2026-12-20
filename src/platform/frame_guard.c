#include "platform/frame_guard.h"
#include "platform/system.h"

typedef struct FrameGuard
{
    FrameCallback frame;
    void *context;
    FramePrompt prompt;
    void (*forceQuit)(void);
    uint32_t timeoutMs;
    uint32_t serial;
    volatile uint32_t active;
} FrameGuard;

#define GUARD_STOP UINT32_MAX

/* Only the window owner writes the serial. No clocks, locks or system UI
 * calls on the normal frame path. Idle event loops never count as a stall. */
static void GuardedFrame(void *context)
{
    FrameGuard *guard = context;
    if (++guard->serial == GUARD_STOP)
        guard->serial = 1u;
    PlatformAtomicStoreU32Release(&guard->active, guard->serial);
    guard->frame(guard->context);
    PlatformAtomicStoreU32Release(&guard->active, 0u);
}

static uint32_t Monitor(void *context)
{
    FrameGuard *guard = context;
    uint32_t observed = 0u;
    uint64_t deadline = 0u;
    for (;;)
    {
        const uint32_t active = PlatformAtomicLoadU32Acquire(&guard->active);
        if (active == GUARD_STOP)
            return 0u;
        if (active != observed)
        {
            observed = active;
            deadline = PlatformMonotonicMilliseconds() + guard->timeoutMs;
        }
        else if (active != 0u && PlatformMonotonicMilliseconds() >= deadline)
        {
            if (guard->prompt(&guard->active, active) &&
                PlatformAtomicLoadU32Acquire(&guard->active) == active)
                guard->forceQuit();
            /* Wait or dismissal buys time, but the user can still quit later. */
            deadline = PlatformMonotonicMilliseconds() + 15000u;
        }
        PlatformSleepMilliseconds(50u);
    }
}

static void RunOnce(Window *window, FrameCallback task, void *context)
{
    (void)window;
    if (task != NULL)
        task(context);
}

void FrameGuardRun(Window *window, FrameCallback frame, void *context, uint32_t timeoutMs,
                   FrameLoop loop, FramePrompt prompt, void (*forceQuit)(void))
{
    if (loop == NULL)
        loop = RunOnce;
    FrameGuard guard = {.frame = frame,
                        .context = context,
                        .timeoutMs = timeoutMs,
                        .prompt = prompt,
                        .forceQuit = forceQuit};
    PlatformThread thread;
    if (frame == NULL || timeoutMs == 0u || !PlatformThreadStart(&thread, Monitor, &guard))
    {
        loop(window, frame, context);
        return;
    }
    loop(window, GuardedFrame, &guard);
    PlatformAtomicStoreU32Release(&guard.active, GUARD_STOP);
    PlatformThreadJoin(&thread);
}
