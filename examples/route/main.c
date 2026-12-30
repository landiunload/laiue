/* An interactive version of the README map. The only per-frame movement
 * is one translated draw. A tap replaces the route without changing the map. */
#include "caption.h"
#include "scene.h"
#include "graphics/graphics_device_service.h"
#include "input/input_service.h"
#include "platform/system.h"
#include "platform/window_service.h"

typedef struct Demo
{
    LaiueModuleHost *host;
    const LaiueWindowServiceV1 *windows;
    const LaiueInputServiceV1 *inputs;
    const LaiueGraphicsDeviceServiceV2 *graphics;
    uint32_t windowBytes;
    Window *window;
    Input *input;
    LaiueGraphicsDeviceV2 *device;
    LaiueGraphicsHandle scenery, vertices, indices;
    Route route;
    LaiueNavSightNode *sight;
    LaiueNavCell initial;
    Caption caption;
    Mesh mesh;
    double start;
    uint32_t modes, mode;
    bool dirty, failed, recovering;
} Demo;

static void InputEvent(void *ctx, void *event)
{
    Demo *demo = ctx;
    demo->inputs->handleRawInput(demo->input, event);
}

/* A vertex buffer lives on the GPU and must be uploaded whole. Publish a
 * replacement only after its upload succeeds. The scenery stays resident. */
static bool Upload(Demo *demo, LaiueGraphicsHandle *handle, uint32_t first, uint32_t count)
{
    LaiueGraphicsDeviceV2 *device = demo->device;
    const LaiueGraphicsBufferDescV1 desc = {.structSize = sizeof(desc),
                                            .usageFlags = LAIUE_GRAPHICS_BUFFER_USAGE_VERTEX,
                                            .sizeBytes = count * sizeof(demo->mesh.vertices[0])};
    LaiueGraphicsHandle next = 0;
    if (!device->createBuffer(device, &desc, &next))
        return false;
    const LaiueGraphicsBufferUploadV1 upload = {.structSize = sizeof(upload),
                                                .buffer = next,
                                                .data = demo->mesh.vertices + first,
                                                .sizeBytes = desc.sizeBytes};
    if (!device->uploadBuffer(device, &upload))
    {
        device->destroyHandle(device, next);
        return false;
    }
    if (*handle)
        device->destroyHandle(device, *handle);
    *handle = next;
    return true;
}

static bool Prepare(Demo *demo)
{
    if (!demo->dirty)
        return true;
    if (!Compose(&demo->mesh, &demo->route))
        return false;
    const uint32_t split = demo->mesh.scenery;
    if ((!demo->scenery && !Upload(demo, &demo->scenery, 0, split)) ||
        !Upload(demo, &demo->vertices, split, demo->mesh.count - split))
        return false;
    demo->dirty = false;
    demo->start = PlatformMonotonicSeconds();
    return true;
}

static bool OpenDevice(Demo *demo)
{
    void *native = demo->windows->getNativeHandle(demo->window);
    int32_t width = 0, height = 0;
    demo->windows->getClientSize(demo->window, &width, &height);
    if (!demo->graphics->createDeviceWithContext ||
        !demo->graphics->createDeviceWithContext(demo->graphics->context, native, width, height,
                                                 LAIUE_GRAPHICS_BACKEND_AUTO, &demo->device))
        return false;
    LaiueGraphicsDeviceV2 *device = demo->device;
    if (!device ||
        device->structSize <
            offsetof(LaiueGraphicsDeviceV2, setCamera) + sizeof(device->setCamera) ||
        !device->setCamera)
        return false;
    const LaiueGraphicsBufferDescV1 indices = {.structSize = sizeof(indices),
                                               .usageFlags = LAIUE_GRAPHICS_BUFFER_USAGE_INDEX,
                                               .sizeBytes = MaxVertices * sizeof(uint32_t)};
    if (!device->createBuffer(device, &indices, &demo->indices))
        return false;
    uint32_t *order = PlatformAllocate(indices.sizeBytes, false);
    if (!order)
        return false;
    for (uint32_t i = 0; i < MaxVertices; i++)
        order[i] = i;
    const LaiueGraphicsBufferUploadV1 upload = {.structSize = sizeof(upload),
                                                .buffer = demo->indices,
                                                .data = order,
                                                .sizeBytes = indices.sizeBytes};
    const bool uploaded = device->uploadBuffer(device, &upload) != 0u;
    PlatformFree(order);
    if (!uploaded)
        return false;
    CaptionOpen(&demo->caption, demo->host);
    demo->dirty = true;
    return true;
}

static void CloseDevice(Demo *demo)
{
    CaptionClose(&demo->caption);
    if (demo->device)
    {
        if (demo->indices)
            demo->device->destroyHandle(demo->device, demo->indices);
        if (demo->vertices)
            demo->device->destroyHandle(demo->device, demo->vertices);
        if (demo->scenery)
            demo->device->destroyHandle(demo->device, demo->scenery);
        demo->graphics->destroyDevice(demo->device);
        demo->device = NULL;
    }
    demo->vertices = demo->scenery = demo->indices = 0;
}

static void Surface(void *ctx, bool available)
{
    Demo *demo = ctx;
    LaiueGraphicsDeviceV2 *device = demo->device;
    if (!device)
        return;
    int32_t w = 0, h = 0;
    demo->windows->getClientSize(demo->window, &w, &h);
    void *native = available ? demo->windows->getNativeHandle(demo->window) : NULL;
    /* A failed surface replacement can leave an otherwise healthy device
     * without a swapchain. Let Frame reopen it when the window is ready. */
    if (device->structSize < LAIUE_GRAPHICS_DEVICE_V2_NATIVE_WINDOW_SIZE ||
        !device->setNativeWindow || (available && !native) ||
        !device->setNativeWindow(device, native, w, h))
        CloseDevice(demo);
}

static void FrameFailure(Demo *demo, bool canRetry)
{
    LaiueGraphicsDeviceV2 *device = demo->device;
    LaiueGraphicsDiagnosticsV2 info = {.structSize = sizeof(info)};
    if (device && device->structSize >= LAIUE_GRAPHICS_DEVICE_V2_DIAGNOSTICS_SIZE &&
        device->getDiagnostics && device->getDiagnostics(device, &info) &&
        (info.flags & LAIUE_GRAPHICS_DIAGNOSTICS_DEVICE_LOST) != 0u)
    {
        /* Reopen once per loss. A second failure before presenting any frame
         * must not keep retrying on a broken graphics provider. */
        CloseDevice(demo);
        canRetry = !demo->recovering;
        demo->recovering = true;
    }
    if (canRetry)
        demo->windows->deferNextFrame(demo->window, 0.1);
    else
    {
        PlatformWriteConsoleUtf8("Route: cannot render the map.\n");
        demo->failed = true;
        demo->windows->requestClose(demo->window);
    }
}

static bool SelectPath(Demo *demo, uint32_t mode)
{
    Route *route = &demo->route;
    if (mode == CaptionCorners)
    {
        if (!RouteCorners(route))
            return false;
    }
    else if (mode == CaptionShortest)
    {
        if (!demo->sight)
        {
            LaiueNavSightNode *tree = PlatformAllocate(RouteCells * sizeof(*tree), false);
            if (!tree)
                return false;
            if (!RouteBuildSight(route, tree))
            {
                PlatformFree(tree);
                return false;
            }
            demo->sight = tree;
        }
        if (!RouteShortest(route, demo->sight))
            return false;
    }
    else
    {
        memcpy(route->scratch, route->path, route->pathCount * sizeof(*route->path));
        if (!RouteSmooth(route, route->pathCount))
            return false;
    }
    demo->mode = mode;
    return true;
}

static void Frame(void *ctx)
{
    Demo *demo = ctx;
    const LaiueWindowServiceV1 *windows = demo->windows;
    Window *window = demo->window;
    if (windows->consumeFocusLoss(window))
        demo->inputs->resetState(demo->input);
    if (demo->inputs->consumeKeyPress(demo->input, INPUT_KEY_ESCAPE))
    {
        windows->requestClose(window);
        return;
    }
    int32_t width = 0, height = 0;
    windows->getClientSize(window, &width, &height);
    const bool resized = windows->consumeResize(window);
    if (width <= 0 || height <= 0)
    {
        windows->deferNextFrame(window, -1.0);
        return;
    }
    if (!demo->device)
    {
        if (!OpenDevice(demo))
        {
            FrameFailure(demo, false);
            return;
        }
    }
    else if (resized)
        demo->graphics->resize(demo->device, width, height);
    const View view = Fit(width, height);
    if (demo->inputs->wasMouseButtonPressed(demo->input, INPUT_MOUSE_BUTTON_LEFT))
    {
        int32_t x = 0, y = 0;
        windows->getCursorClientPosition(window, &x, &y);
        const uint32_t button = CaptionButton(&demo->caption, width, height, x, y);
        if (button == CaptionReset)
        {
            if (RouteTarget(&demo->route, (int)demo->initial.x, (int)demo->initial.y))
                demo->mode = CaptionQuick;
            else if (demo->mode != CaptionQuick)
                (void)SelectPath(demo, CaptionQuick);
            demo->dirty = true;
        }
        else if (button != CaptionNone)
        {
            if (demo->mode != button && SelectPath(demo, button))
                demo->dirty = true;
        }
        else if (Pick(&demo->route, view, x, y))
        {
            /* Pick already prepared Quick for this flag. Keep it if the optional search fails. */
            if (demo->mode != CaptionQuick && !SelectPath(demo, demo->mode))
                demo->mode = CaptionQuick;
            demo->dirty = true;
        }
    }
    demo->inputs->endFrame(demo->input);
    LaiueGraphicsDeviceV2 *device = demo->device;
    const float xScale = 2.0f / (float)width, yScale = -2.0f / (float)height;
    const LaiueGraphicsCameraV2 camera = {
        .structSize = sizeof(camera),
        .viewProjection = {xScale * view.scale, 0, 0, 0, 0, yScale * view.scale, 0, 0, 0, 0, 1, 0,
                           xScale * view.left - 1, yScale * view.top + 1, 0, 1}};
    CaptionPrepare(&demo->caption, device, width, height, demo->route.pathCount,
                   demo->route.smoothCount, demo->modes, demo->mode);
    if (!Prepare(demo) || !device->setCamera(device, &camera))
    {
        FrameFailure(demo, false);
        return;
    }
    if (!device->beginFrame(device, (uint32_t)width, (uint32_t)height))
    {
        FrameFailure(demo, true);
        return;
    }
    bool moving = false;
    const Point p = Traveller(&demo->route,
                              (float)(PlatformMonotonicSeconds() - demo->start) * 136.0f, &moving);
    LaiueGraphicsDrawItemV2 draws[3] = {{.structSize = sizeof(draws[0]),
                                         .vertexBuffer = demo->scenery,
                                         .indexBuffer = demo->indices,
                                         .indexCount = demo->mesh.scenery,
                                         .scale = 1.0f}};
    draws[1] = draws[0];
    draws[1].vertexBuffer = demo->vertices;
    draws[1].indexCount = demo->mesh.marker - demo->mesh.scenery;
    draws[2] = draws[1];
    draws[2].firstIndex = draws[1].indexCount;
    draws[2].indexCount = demo->mesh.count - demo->mesh.marker;
    draws[2].originRelative[0] = p.x;
    draws[2].originRelative[1] = p.y;
    const bool drawn = device->submit(device, draws, moving ? 3u : 2u) != 0u;
    CaptionDraw(&demo->caption, device);
    if (!device->endFrame(device) || !drawn)
    {
        FrameFailure(demo, drawn);
        return;
    }
    demo->recovering = false;
    if (!moving)
        windows->deferNextFrame(window, -1.0);
}

static bool Open(Demo *demo, const char *provider, const char *providerId)
{
    LaiueModuleHostConfigV1 config;
    LaiueModuleHostConfigInitialize(&config);
    LaiueModuleDiagnostic error = {0};
    demo->host = LaiueModuleHostCreate(&config, &error);
    if (!demo->host)
        return false;
    const char *names[] = {"window", "input", "navigation", "ui", provider};
    const LaiueModuleProviderSelectionV1 selection = {.structSize = sizeof(selection),
                                                      .serviceName =
                                                          LAIUE_GRAPHICS_DEVICE_SERVICE_NAME_V2,
                                                      .moduleId = providerId};
    const LaiueModuleNamedProfileV1 profile = {.structSize = sizeof(profile),
                                               .flags = LAIUE_MODULE_PROFILE_ALLOW_PARTIAL,
                                               .names = names,
                                               .nameCount = 5u,
                                               .providerSelections = &selection,
                                               .providerSelectionCount = 1u};
    const LaiueModuleStatus status =
        LaiueModuleHostLoadNamedProfileV1(demo->host, &profile, NULL, &error);
    if (status != LAIUE_MODULE_OK && status != LAIUE_MODULE_PARTIAL)
        return false;
    demo->windows =
        LaiueModuleHostQueryService(demo->host, LAIUE_WINDOW_SERVICE_NAME, 1u,
                                    LAIUE_WINDOW_SERVICE_V1_FRAMES_SIZE, NULL, &demo->windowBytes);
    demo->inputs = LaiueModuleHostQueryService(demo->host, LAIUE_INPUT_SERVICE_NAME, 1u,
                                               LAIUE_INPUT_SERVICE_V1_LEGACY_SIZE, NULL, NULL);
    demo->graphics =
        LaiueModuleHostQueryService(demo->host, LAIUE_GRAPHICS_DEVICE_SERVICE_NAME_V2, 2u,
                                    LAIUE_GRAPHICS_DEVICE_SERVICE_V2_CONTEXT_SIZE, NULL, NULL);
    const LaiueNavigationServiceV1 *nav = LaiueModuleHostQueryService(
        demo->host, LAIUE_NAVIGATION_SERVICE_NAME, LAIUE_NAVIGATION_SERVICE_ABI_VERSION_1,
        LAIUE_NAVIGATION_SERVICE_V1_BASE_SIZE, NULL, NULL);
    if (!demo->windows || !demo->windows->deferNextFrame || !demo->inputs || !demo->graphics ||
        !RouteOpen(&demo->route, nav))
        return false;
    demo->initial = demo->route.goal;
    demo->modes =
        RouteSupportsSight(&demo->route) ? (RouteSupportsCorners(&demo->route) ? 3u : 2u) : 0u;
    const WindowConfiguration configuration = {
        .title = L"laiue Route", .width = 1440, .height = 720};
    demo->window = demo->windows->create(&configuration);
    if (!demo->window)
        return false;
    void *native = demo->windows->getNativeHandle(demo->window);
    demo->input = demo->inputs->create(native);
    if (!demo->input)
        return false;
    demo->windows->setRawInputCallback(demo->window, InputEvent, demo);
    if (demo->windows->setSurfaceCallback)
        demo->windows->setSurfaceCallback(demo->window, Surface, demo);
    return OpenDevice(demo);
}

static void Close(Demo *demo)
{
    CloseDevice(demo);
    if (demo->window)
        demo->windows->setRawInputCallback(demo->window, NULL, NULL);
    if (demo->input)
        demo->inputs->destroy(demo->input);
    if (demo->window)
        demo->windows->destroy(demo->window);
    if (demo->sight)
        PlatformFree(demo->sight);
    RouteClose(&demo->route);
    if (demo->host)
        LaiueModuleHostDestroy(demo->host);
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    /* Android can start another activity in the same process. Each main
     * owns its complete state, including the immutable scenery cache. */
    Demo *demo = PlatformAllocate(sizeof(*demo), true);
    if (!demo)
        return 1;
#if defined(LAIUE_USE_RENDER_MODULE)
    const bool opened = Open(demo, "render", "laiue.graphics");
#else
#if defined(_WIN32)
    if (!Open(demo, "graphics_d3d12", "laiue.graphics.d3d12"))
    {
        Close(demo);
        memset(demo, 0, sizeof(*demo));
    }
#endif
    const bool opened = demo->device || Open(demo, "graphics_vulkan", "laiue.graphics.vulkan");
#endif
    if (opened)
        LaiueWindowRunGuardedV1(demo->windows, demo->windowBytes, demo->window, Frame, demo, 4000u);
    else
        PlatformWriteConsoleUtf8("Route: missing navigation, window, input or graphics service.\n");
    const bool failed = !opened || demo->failed;
    Close(demo);
    PlatformFree(demo);
    return failed ? 1 : 0;
}
