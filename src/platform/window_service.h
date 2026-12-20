#pragma once

#include "platform/window.h"
#include "mod/module_api.h"

#include <stddef.h>
#include <stdint.h>

#define LAIUE_WINDOW_SERVICE_NAME "laiue.window"
#define LAIUE_WINDOW_SERVICE_ABI_VERSION_1 1u

typedef struct LaiueWindowServiceV1
{
    uint32_t structSize;
    uint32_t abiVersion;
    Window *(*create)(const WindowConfiguration *configuration);
    void (*destroy)(Window *window);
    void *(*getNativeHandle)(const Window *window);
    void (*setRawInputCallback)(Window *window, RawInputCallback callback,
                                void *userData);
    void (*getClientSize)(const Window *window, int32_t *width, int32_t *height);
    bool (*consumeResize)(Window *window);
    bool (*consumeFocusLoss)(Window *window);
    void (*runLoop)(Window *window, FrameCallback onFrame, void *userData);
    void (*setMouseLook)(Window *window, bool enabled);
    bool (*isMouseLookEnabled)(const Window *window);
    void (*getCursorClientPosition)(const Window *window, int32_t *x, int32_t *y);
    void (*requestClose)(Window *window);
    float (*consumeMouseWheelSteps)(Window *window);
    void (*setFullscreen)(Window *window, bool enabled);
    bool (*isFullscreen)(const Window *window);
    /* Optional tail: check LAIUE_WINDOW_SERVICE_V1_TEXT_SIZE. Text typed
     * since the last call, as WindowConsumeText. */
    uint32_t (*consumeText)(Window *window, uint32_t *codepoints, uint32_t capacity);
    /* Optional tail: check LAIUE_WINDOW_SERVICE_V1_SURFACE_SIZE. Surface
     * loss and return, as WindowSetSurfaceCallback. */
    void (*setSurfaceCallback)(Window *window, SurfaceCallback callback, void *userData);
    /* Optional tail: check LAIUE_WINDOW_SERVICE_V1_SCALE_SIZE. Window
     * pixels per interface point, as WindowGetContentScale. */
    float (*getContentScale)(const Window *window);
    /* Optional tail: check LAIUE_WINDOW_SERVICE_V1_POWER_SIZE. How the
     * process spends power, WINDOW_POWER_*, as WindowSetPowerPolicy. */
    bool (*setPowerPolicy)(uint32_t policy);
    uint32_t (*getPowerPolicy)(void);
    /* Optional tail: check LAIUE_WINDOW_SERVICE_V1_FRAMES_SIZE. Frames that
     * run only when there is something to show, as WindowDeferNextFrame,
     * WindowWakeFrame and WindowConsumeRedraw. */
    void (*deferNextFrame)(Window *window, double seconds);
    void (*wakeFrame)(Window *window);
    bool (*consumeRedraw)(Window *window);
    /* Optional desktop tail. An independent native prompt offers Wait and
     * Force quit if one frame callback exceeds timeoutMs. Zero disables it. */
    void (*runGuardedLoop)(Window *window, FrameCallback onFrame, void *userData,
                           uint32_t timeoutMs);
    /* Optional desktop tail. Runs task once on the caller, with the same
     * recovery prompt. Valid after runLoop returns and before destroy. */
    void (*runGuardedTask)(Window *window, FrameCallback task, void *data, uint32_t timeoutMs);
} LaiueWindowServiceV1;

/* The service before the text tail, with it, with the surface tail, with the
 * content scale, with the power policy and with frames on demand. */
#define LAIUE_WINDOW_SERVICE_V1_LEGACY_SIZE                                                  \
    ((uint32_t)offsetof(LaiueWindowServiceV1, consumeText))
#define LAIUE_WINDOW_SERVICE_V1_TEXT_SIZE                                                          \
    ((uint32_t)offsetof(LaiueWindowServiceV1, setSurfaceCallback))
#define LAIUE_WINDOW_SERVICE_V1_SURFACE_SIZE                                                       \
    ((uint32_t)offsetof(LaiueWindowServiceV1, getContentScale))
#define LAIUE_WINDOW_SERVICE_V1_SCALE_SIZE                                                         \
    ((uint32_t)offsetof(LaiueWindowServiceV1, setPowerPolicy))
#define LAIUE_WINDOW_SERVICE_V1_POWER_SIZE                                                         \
    ((uint32_t)offsetof(LaiueWindowServiceV1, deferNextFrame))
#define LAIUE_WINDOW_SERVICE_V1_FRAMES_SIZE                                                        \
    ((uint32_t)offsetof(LaiueWindowServiceV1, runGuardedLoop))
#define LAIUE_WINDOW_SERVICE_V1_GUARD_SIZE                                                         \
    ((uint32_t)offsetof(LaiueWindowServiceV1, runGuardedTask))
#define LAIUE_WINDOW_SERVICE_V1_TASK_SIZE ((uint32_t)sizeof(LaiueWindowServiceV1))

/* Opt in explicitly. Older providers keep the original run loop. */
static inline void LaiueWindowRunGuardedV1(const LaiueWindowServiceV1 *service,
                                           uint32_t publishedSize, Window *window,
                                           FrameCallback frame, void *data, uint32_t timeoutMs)
{
    if (timeoutMs != 0u && publishedSize >= LAIUE_WINDOW_SERVICE_V1_GUARD_SIZE &&
        service->structSize >= LAIUE_WINDOW_SERVICE_V1_GUARD_SIZE &&
        service->runGuardedLoop != NULL)
        service->runGuardedLoop(window, frame, data, timeoutMs);
    else
        service->runLoop(window, frame, data);
}

static inline bool LaiueWindowHasGuardedTaskV1(const LaiueWindowServiceV1 *service,
                                               uint32_t publishedSize)
{
    return service != NULL && publishedSize >= LAIUE_WINDOW_SERVICE_V1_TASK_SIZE &&
           service->structSize >= LAIUE_WINDOW_SERVICE_V1_TASK_SIZE &&
           service->runGuardedTask != NULL;
}

/* Cleanup still runs when monitoring is unavailable or disabled. */
static inline void LaiueWindowRunGuardedTaskV1(const LaiueWindowServiceV1 *service,
                                               uint32_t publishedSize, Window *window,
                                               FrameCallback task, void *data, uint32_t timeoutMs)
{
    if (task == NULL)
        return;
    if (timeoutMs != 0u && LaiueWindowHasGuardedTaskV1(service, publishedSize))
        service->runGuardedTask(window, task, data, timeoutMs);
    else
        task(data);
}

const LaiueModuleApiV1 *LaiueWindowGetStaticModuleApiV1(void);
