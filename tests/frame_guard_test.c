#include "platform/frame_guard.h"
#include "platform/system.h"
#include "platform/window_service.h"
#include "test_runtime.h"

static volatile uint32_t step;
static uint32_t prompts;
static uint32_t quits;

static void Expect(bool ok)
{
    if (!ok)
    {
        LaiueTestRuntimeWrite("Unexpected frame guard state\n");
        LaiueTestRuntimeExit(1);
    }
}

static void Await(uint32_t value)
{
    const uint64_t deadline = PlatformMonotonicMilliseconds() + 5000u;
    while (PlatformAtomicLoadU32Acquire(&step) < value)
    {
        Expect(PlatformMonotonicMilliseconds() < deadline);
        PlatformSleepMilliseconds(1u);
    }
}

static bool Prompt(const volatile uint32_t *active, uint32_t frame)
{
    ++prompts;
    Expect(frame == prompts);
    if (frame == 1u)
    {
        PlatformAtomicStoreU32Release(&step, 1u);
        Await(2u);
        Expect(PlatformAtomicLoadU32Acquire(active) != frame);
        return true; /* Late response to a frame that has recovered. */
    }
    if (frame == 2u)
    {
        PlatformAtomicStoreU32Release(&step, 3u);
        return false; /* Wait. */
    }
    return true;
}

static void Quit(void)
{
    ++quits;
    Expect(prompts == 3u);
    PlatformAtomicStoreU32Release(&step, 4u);
}

static void Stall(void *context)
{
    unsigned *index = context;
    ++*index;
    if (*index == 2u)
        PlatformAtomicStoreU32Release(&step, 2u);
    Await(*index == 1u ? 1u : *index + 1u);
}

static void Run(Window *window, FrameCallback frame, void *data)
{
    (void)window;
    PlatformSleepMilliseconds(160u); /* No callback in flight during idle. */
    frame(data);
    frame(data);
    frame(data);
}

static void Count(Window *window, FrameCallback frame, void *data)
{
    (void)window;
    (void)frame;
    ++*(unsigned *)data;
}

static void Unexpected(Window *window, FrameCallback frame, void *data, uint32_t timeoutMs)
{
    (void)window;
    (void)frame;
    (void)data;
    (void)timeoutMs;
    Expect(false);
}

static bool TaskPrompt(const volatile uint32_t *active, uint32_t frame)
{
    Expect(frame == 1u && PlatformAtomicLoadU32Acquire(active) == frame);
    PlatformAtomicStoreU32Release(&step, 5u);
    return false;
}

static void GuardTask(Window *window, FrameCallback task, void *data, uint32_t timeoutMs)
{
    Expect(timeoutMs == 20u);
    FrameGuardRun(window, task, data, timeoutMs, NULL, TaskPrompt, Quit);
}

static void Finish(void *context)
{
    Await(5u);
    ++*(unsigned *)context;
}

LAIUE_TEST_ENTRY(FrameGuardTestEntryPoint)
{
    unsigned index = 0u;
    FrameGuardRun(NULL, Stall, &index, 20u, Run, Prompt, Quit);
    Expect(index == 3u && quits == 1u && prompts == 3u);

    unsigned calls = 0u;
    const uint32_t old = LAIUE_WINDOW_SERVICE_V1_FRAMES_SIZE;
    const uint32_t full = LAIUE_WINDOW_SERVICE_V1_GUARD_SIZE;
    LaiueWindowServiceV1 service = {
        .structSize = old, .runLoop = Count, .runGuardedLoop = Unexpected};
    LaiueWindowRunGuardedV1(&service, full, NULL, Stall, &calls, 10u);
    service.structSize = full;
    LaiueWindowRunGuardedV1(&service, old, NULL, Stall, &calls, 10u);
    LaiueWindowRunGuardedV1(&service, full, NULL, Stall, &calls, 0u);
    service.runGuardedLoop = NULL;
    LaiueWindowRunGuardedV1(&service, full, NULL, Stall, &calls, 10u);
    Expect(calls == 4u);

    /* A blocked cleanup can finish in response to its own prompt, even
     * when the native window and its event loop are already gone. */
    unsigned cleanups = 0u;
    const uint32_t taskSize = LAIUE_WINDOW_SERVICE_V1_TASK_SIZE;
    service.structSize = taskSize;
    service.runGuardedTask = GuardTask;
    LaiueWindowRunGuardedTaskV1(&service, taskSize, NULL, Finish, &cleanups, 20u);
    Expect(cleanups == 1u && quits == 1u);
    FrameGuardRun(NULL, Finish, &cleanups, 0u, NULL, TaskPrompt, Quit);
    Expect(cleanups == 2u);

    service.structSize = full;
    LaiueWindowRunGuardedTaskV1(&service, taskSize, NULL, Finish, &cleanups, 10u);
    service.structSize = taskSize;
    LaiueWindowRunGuardedTaskV1(&service, full, NULL, Finish, &cleanups, 10u);
    LaiueWindowRunGuardedTaskV1(&service, taskSize, NULL, Finish, &cleanups, 0u);
    service.runGuardedTask = NULL;
    LaiueWindowRunGuardedTaskV1(&service, taskSize, NULL, Finish, &cleanups, 10u);
    Expect(cleanups == 6u);
    LAIUE_TEST_SUCCESS();
}
