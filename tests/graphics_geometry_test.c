/* Public V2 geometry behavior, checked from the completed GPU image. The
 * first-frame-only mode intentionally needs no new tail, so this same
 * executable can demonstrate the pre-native-index Vulkan regression. */
#include "graphics/graphics_device_service.h"
#include "mod/module_host.h"
#include "platform/system.h"
#include "test_runtime.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>

#include <psapi.h>
#elif defined(__linux__)
#include <stdio.h>
#endif

#if defined(_WIN32)
#define RENDER_MODULE_NAME L"laiue_render.dll"
#elif defined(__APPLE__)
#define RENDER_MODULE_NAME L"liblaiue_render.dylib"
#else
#define RENDER_MODULE_NAME L"liblaiue_render.so"
#endif

#ifndef LAIUE_GRAPHICS_TEST_VULKAN_BACKEND
#define LAIUE_GRAPHICS_TEST_VULKAN_BACKEND LAIUE_GRAPHICS_BACKEND_VULKAN
#endif
#ifndef LAIUE_GRAPHICS_TEST_D3D12
#define LAIUE_GRAPHICS_TEST_D3D12 0
#endif
#ifndef LAIUE_GRAPHICS_TEST_REQUIRE_DRIVER
#define LAIUE_GRAPHICS_TEST_REQUIRE_DRIVER 0
#endif

#define FRAME_WIDTH 96u
#define FRAME_HEIGHT 96u
#define FRAME_BYTES ((size_t)FRAME_WIDTH * FRAME_HEIGHT * 4u)
#define GUARD_BYTES 16u
#define INSTANCE_LIMIT (64u * 1024u * 1024u / 32u)
#define RETIREMENT_MESH_COUNT 300u
#define RETIREMENT_UPLOAD_BATCH 50u
/* Six 3 MiB buffers fill the 1 MiB and 8 MiB staging rings of a frame and
 * spill into two overflow blocks, the second one started by the last buffer. */
#define SPILL_BUFFER_COUNT 6u
#define SPILL_VERTEX_COUNT (3u * 1024u * 1024u / (uint32_t)sizeof(LaiueGraphicsVertexV2))
/* More turns of every frame slot than an idle upload arena lasts. */
#define BURST_IDLE_FRAMES 400u
#define UPLOAD_RING_BYTES (UINT64_C(1) << 20)
#define UPLOAD_ARENA_BYTES (UINT64_C(8) << 20)
#define MOST_FRAME_SLOTS 3u
/* A program that stopped drawing goes on replacing a 3 MiB buffer. Without a
 * limit all 360 MiB stay in staging, and on Vulkan in the geometry pool too. */
#define UNDRAWN_UPLOAD_COUNT 120u
#define UNDRAWN_GROWTH_LIMIT_BYTES (UINT64_C(200) << 20)

typedef struct LegacyDeviceV2
{
    uint32_t structSize, abiVersion;
    void *context;
    LaiueGraphicsV2CreateBufferFn createBuffer;
    LaiueGraphicsV2CreateTextureFn createTexture;
    LaiueGraphicsV2CreateSamplerFn createSampler;
    LaiueGraphicsV2CreatePipelineFn createPipeline;
    LaiueGraphicsV2UploadBufferFn uploadBuffer;
    LaiueGraphicsV2DestroyHandleFn destroyHandle;
    LaiueGraphicsV2BeginFrameFn beginFrame;
    LaiueGraphicsV2SubmitFn submit;
    LaiueGraphicsV2EndFrameFn endFrame;
    LaiueGraphicsV2CreateShaderFn createShader;
    LaiueGraphicsV2SubmitUiFn submitUi;
    LaiueGraphicsV2SetUiFontAtlasFn setUiFontAtlas;
    LaiueGraphicsV2SetCameraFn setCamera;
    LaiueGraphicsV2UploadTextureFn uploadTexture;
    LaiueGraphicsV2GetDiagnosticsFn getDiagnostics;
    LaiueGraphicsV2ReadbackFrameFn readbackFrame;
    LaiueGraphicsV2RequestFrameReadbackFn requestFrameReadback;
} LegacyDeviceV2;

_Static_assert(sizeof(LegacyDeviceV2) == offsetof(LaiueGraphicsDeviceV2, getCapabilities),
               "the legacy provider has physically no new callback tail");
_Static_assert(offsetof(LaiueGraphicsInstanceV2, rotation) == 16u &&
                   offsetof(LaiueGraphicsInstanceV2, scale) == 12u,
               "the public instance layout matches the GPU ring");

static uint8_t pixels[GUARD_BYTES + FRAME_BYTES + GUARD_BYTES];
static uint8_t referencePixels[FRAME_BYTES];
static LaiueGraphicsVertexV2 vertices[8];
static LaiueGraphicsInstanceV2 instances[3];
static LaiueGraphicsHandle retirementMeshes[RETIREMENT_MESH_COUNT];
static LaiueGraphicsVertexV2 spillVertices[SPILL_VERTEX_COUNT];
static const uint32_t indicesA[12] = {0u, 1u, 2u, 0u, 2u, 3u, 4u, 5u, 6u, 4u, 6u, 7u};
static const uint32_t indicesB[12] = {4u, 5u, 6u, 4u, 6u, 7u, 0u, 1u, 2u, 0u, 2u, 3u};

static void Expect(bool condition, const char *message)
{
    if (condition)
        return;
    LaiueTestRuntimeWrite("Graphics geometry check failed: ");
    LaiueTestRuntimeWrite(message);
    LaiueTestRuntimeWrite("\n");
    LaiueTestRuntimeExit(1);
}

static void Stage(const char *message)
{
    LaiueTestRuntimeWrite("Graphics geometry: ");
    LaiueTestRuntimeWrite(message);
    LaiueTestRuntimeWrite("\n");
}

static void WriteHex(uint32_t value)
{
    static const char digits[] = "0123456789abcdef";
    char text[11] = "0x00000000";
    for (uint32_t i = 0u; i < 8u; ++i)
        text[2u + i] = digits[(value >> ((7u - i) * 4u)) & 15u];
    LaiueTestRuntimeWrite(text);
}

static bool Join(wchar_t *out, const wchar_t *directory, const wchar_t *name)
{
    uint32_t count = 0u;
    while (*directory != L'\0' && count + 1u < LAIUE_PLATFORM_PATH_CAPACITY)
        out[count++] = *directory++;
    if (*directory != L'\0')
        return false;
    if (count != 0u && out[count - 1u] != L'/' && out[count - 1u] != L'\\')
        out[count++] = L'/';
    while (*name != L'\0' && count + 1u < LAIUE_PLATFORM_PATH_CAPACITY)
        out[count++] = *name++;
    out[count] = L'\0';
    return *name == L'\0';
}

#if defined(_WIN32)
static HWND CreateTestWindow(void)
{
    const wchar_t *name = L"LaiueGraphicsGeometryTestWindow";
    HINSTANCE module = GetModuleHandleW(NULL);
    WNDCLASSEXW windowClass = {0};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.lpfnWndProc = DefWindowProcW;
    windowClass.hInstance = module;
    windowClass.lpszClassName = name;
    if (!RegisterClassExW(&windowClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return NULL;
    /* A window with a frame cannot be this narrow, and a Vulkan swap chain takes
     * the size of the client area. */
    return CreateWindowExW(0u, name, L"laiue geometry pixels", WS_POPUP, 0, 0, (int)FRAME_WIDTH,
                           (int)FRAME_HEIGHT, NULL, NULL, module, NULL);
}
#endif

static LaiueGraphicsDiagnosticsV2 Diagnostics(LaiueGraphicsDeviceV2 *device)
{
    LaiueGraphicsDiagnosticsV2 value = {.structSize = sizeof(value)};
    Expect(device->getDiagnostics(device, &value) != 0u, "real device diagnostics are available");
    return value;
}

#if defined(_WIN32)
// Only a device with a window has a swap chain. Android checks the same counter
// on a rotated screen.
static void SwapChainRebuilds(const LaiueGraphicsDeviceServiceV2 *service,
                              LaiueGraphicsDeviceV2 *device)
{
    Expect(device->beginFrame(device, FRAME_WIDTH, FRAME_HEIGHT) != 0u &&
               device->endFrame(device) != 0u,
           "a frame draws before the resize");
    Expect((Diagnostics(device).flags & LAIUE_GRAPHICS_DIAGNOSTICS_DRAWS_INTO_SWAPCHAIN) != 0u,
           "a window of the frame size takes the frame without a copy");
    const uint32_t before = Diagnostics(device).swapchainRebuilds;
    service->resize(device, FRAME_WIDTH, FRAME_HEIGHT);
    Expect((Diagnostics(device).flags & LAIUE_GRAPHICS_DIAGNOSTICS_FRAME_VALID) == 0u,
           "even a repeated size invalidates frame readback");
    service->resize(device, FRAME_WIDTH - 1u, FRAME_HEIGHT);
    service->resize(device, FRAME_WIDTH, FRAME_HEIGHT);
    Expect(device->beginFrame(device, FRAME_WIDTH, FRAME_HEIGHT) != 0u &&
               device->endFrame(device) != 0u && Diagnostics(device).swapchainRebuilds == before,
           "returning to the current size before recording keeps the swap chain");
#if LAIUE_GRAPHICS_TEST_D3D12
    service->resize(device, INT32_MAX, FRAME_HEIGHT);
    Expect(!device->beginFrame(device, INT32_MAX, FRAME_HEIGHT) &&
               Diagnostics(device).swapchainRebuilds == before,
           "an impossible extent does not discard working targets");
    const uint32_t width = FRAME_WIDTH - 7u;
    const uint32_t height = FRAME_HEIGHT - 3u;
    service->resize(device, (int32_t)width, (int32_t)height);
    Expect(device->requestFrameReadback(device) != 0u &&
               device->beginFrame(device, width, height) != 0u && device->endFrame(device) != 0u,
           "draw inside a larger swap chain");
    const uint32_t bytes = width * height * 4u;
    memset(pixels, 0xa5, sizeof(pixels));
    LaiueGraphicsFrameReadbackV2 capture = {
        .structSize = sizeof(capture),
        .expectedFrameIndex = Diagnostics(device).frameIndex,
        .pixels = pixels + GUARD_BYTES,
        .capacityBytes = bytes,
    };
    Expect(device->readbackFrame(device, &capture) != 0u && capture.width == width &&
               capture.height == height && capture.rowPitchBytes == width * 4u &&
               capture.writtenBytes == bytes && pixels[GUARD_BYTES + bytes - 1u] == 255u &&
               pixels[GUARD_BYTES + bytes] == 0xa5,
           "readback copies exactly the visible part including the last pixel");
    service->resize(device, FRAME_WIDTH, FRAME_HEIGHT);
    Expect(device->beginFrame(device, FRAME_WIDTH, FRAME_HEIGHT) != 0u &&
               device->endFrame(device) != 0u && Diagnostics(device).swapchainRebuilds == before,
           "a small shrink and restore reuse the swap chain");
#endif
    service->resize(device, FRAME_WIDTH / 2u, FRAME_HEIGHT / 2u);
    for (uint32_t frame = 0u; frame < 3u; ++frame)
        Expect(device->beginFrame(device, FRAME_WIDTH / 2u, FRAME_HEIGHT / 2u) != 0u &&
                   device->endFrame(device) != 0u,
               "frames draw after the resize");
    Expect(Diagnostics(device).swapchainRebuilds == before + 1u,
           "a resize rebuilds the swap chain once, and frames after it do not");
#if LAIUE_GRAPHICS_TEST_D3D12
    // Both axes cross their previous capacities on different frames.
    for (uint32_t delta = 1u; delta <= 10u; ++delta)
    {
        const uint32_t w = FRAME_WIDTH / 2u + delta;
        const uint32_t h = FRAME_HEIGHT / 2u + delta / 2u;
        service->resize(device, (int32_t)w, (int32_t)h);
        Expect(device->beginFrame(device, w, h) != 0u && device->endFrame(device) != 0u,
               "the growing viewport stays usable");
    }
    Expect(Diagnostics(device).swapchainRebuilds <= before + 4u,
           "growing one axis preserves spare capacity on the other");
    service->resize(device, FRAME_WIDTH, FRAME_HEIGHT);
    Expect(device->beginFrame(device, FRAME_WIDTH, FRAME_HEIGHT) != 0u &&
               device->endFrame(device) != 0u,
           "a larger jump returns to an exact-size frame");
#endif
}
#endif

static void Begin(LaiueGraphicsDeviceV2 *device)
{
    if (device->structSize >= LAIUE_GRAPHICS_DEVICE_V2_READBACK_REQUEST_SIZE &&
        device->requestFrameReadback != NULL)
        Expect(device->requestFrameReadback(device) != 0u, "capture requested before recording");
    LaiueGraphicsCameraV2 camera = {.structSize = sizeof(camera)};
    camera.viewProjection[0] = camera.viewProjection[5] = camera.viewProjection[10] =
        camera.viewProjection[15] = 1.0f;
    Expect(device->setCamera(device, &camera) != 0u, "identity camera is accepted");
    Expect(device->beginFrame(device, FRAME_WIDTH, FRAME_HEIGHT) != 0u, "frame begins");
}

static void Capture(LaiueGraphicsDeviceV2 *device, uint64_t expectedDraws)
{
    Expect(device->endFrame(device) != 0u, "recorded frame completes");
    memset(pixels, 0xa5, sizeof(pixels));
    LaiueGraphicsDiagnosticsV2 stats = Diagnostics(device);
    Expect(((stats.flags & LAIUE_GRAPHICS_DIAGNOSTICS_PACING_VALID) != 0u) ==
               (LAIUE_GRAPHICS_TEST_D3D12 != 0),
           "only D3D12 reports frame pacing for completed frames");
    if (!LAIUE_GRAPHICS_TEST_D3D12)
        Expect((stats.flags & (LAIUE_GRAPHICS_DIAGNOSTICS_SLOT_WAITED |
                               LAIUE_GRAPHICS_DIAGNOSTICS_PRESENT_DEFERRED)) == 0u,
               "unsupported pacing has no waiting or presentation flags");
    Expect(stats.drawCalls == expectedDraws &&
               (stats.flags & LAIUE_GRAPHICS_DIAGNOSTICS_FRAME_VALID) != 0u,
           "successful commands and diagnostics agree without silent drops");
    LaiueGraphicsFrameReadbackV2 request = {
        .structSize = sizeof(request),
        .expectedFrameIndex = stats.frameIndex,
        .pixels = pixels + GUARD_BYTES,
        .capacityBytes = FRAME_BYTES,
    };
    Expect(device->readbackFrame(device, &request) != 0u && request.width == FRAME_WIDTH &&
               request.height == FRAME_HEIGHT && request.rowPitchBytes == FRAME_WIDTH * 4u &&
               request.writtenBytes == FRAME_BYTES,
           "the exact completed frame is captured");
    for (uint32_t i = 0u; i < GUARD_BYTES; ++i)
        Expect(pixels[i] == 0xa5 && pixels[GUARD_BYTES + FRAME_BYTES + i] == 0xa5,
               "readback does not overwrite surrounding guards");
}

static void ColorAt(float x, float y, uint32_t rgba, const char *reason)
{
    const uint32_t px = (uint32_t)((x + 1.0f) * 0.5f * FRAME_WIDTH);
    const uint32_t py = (uint32_t)((1.0f - y) * 0.5f * FRAME_HEIGHT);
    Expect(px < FRAME_WIDTH && py < FRAME_HEIGHT, "a probe lies inside the image");
    const uint8_t *pixel = pixels + GUARD_BYTES + ((size_t)py * FRAME_WIDTH + px) * 4u;
    for (uint32_t channel = 0u; channel < 3u; ++channel)
    {
        const uint32_t expected = (rgba >> (8u * channel)) & 255u;
        const uint32_t delta =
            pixel[channel] > expected ? pixel[channel] - expected : expected - pixel[channel];
        if (delta >= 12u)
        {
            const uint32_t actual = (uint32_t)pixel[0] | ((uint32_t)pixel[1] << 8u) |
                                    ((uint32_t)pixel[2] << 16u) | ((uint32_t)pixel[3] << 24u);
            LaiueTestRuntimeWrite("Graphics geometry pixel: actual=");
            WriteHex(actual);
            LaiueTestRuntimeWrite(" expected=");
            WriteHex(rgba);
            LaiueTestRuntimeWrite("\n");
        }
        Expect(delta < 12u, reason);
    }
}

static LaiueGraphicsHandle Buffer(LaiueGraphicsDeviceV2 *device, uint32_t usage, const void *bytes,
                                  uint32_t size)
{
    LaiueGraphicsHandle handle = 0u;
    const LaiueGraphicsBufferDescV1 desc = {sizeof(desc), usage, size};
    Expect(device->createBuffer(device, &desc, &handle) != 0u && handle != 0u,
           "a buffer with explicit usage is created");
    const LaiueGraphicsBufferUploadV1 upload = {
        .structSize = sizeof(upload),
        .buffer = handle,
        .offsetBytes = 0u,
        .data = bytes,
        .sizeBytes = size,
    };
    Expect(device->uploadBuffer(device, &upload) != 0u, "geometry uploads before beginFrame");
    return handle;
}

static LaiueGraphicsDrawItemV2 Item(LaiueGraphicsHandle vb, LaiueGraphicsHandle ib, uint32_t first,
                                    int32_t offset, float x, float y, float scale)
{
    LaiueGraphicsDrawItemV2 item = {
        .structSize = sizeof(item),
        .vertexBuffer = vb,
        .indexBuffer = ib,
        .indexCount = ib != 0u ? 6u : 3u,
        .firstIndex = first,
        .vertexOffset = offset,
        .originRelative = {x, y, 0.5f},
        .scale = scale,
    };
    return item;
}

static void Submit(LaiueGraphicsDeviceV2 *device, const LaiueGraphicsDrawItemV2 *item)
{
    Expect(device->submit(device, item, 1u) != 0u, "valid geometry is submitted");
}

static void InitializeVertices(void)
{
    static const float corners[4][2] = {{0.0f, 0.0f}, {0.25f, 0.0f}, {0.25f, 0.25f}, {0.0f, 0.25f}};
    for (uint32_t i = 0u; i < 8u; ++i)
    {
        vertices[i].position[0] = corners[i & 3u][0];
        vertices[i].position[1] = corners[i & 3u][1];
        vertices[i].uv[0] = corners[i & 3u][0] * 4.0f;
        vertices[i].uv[1] = corners[i & 3u][1] * 4.0f;
        vertices[i].colorRGBA = i < 4u ? UINT32_C(0xff0000ff) : UINT32_C(0xff00ff00);
    }
}

static void FirstIndexedFrame(LaiueGraphicsDeviceV2 *device, LaiueGraphicsHandle vb,
                              LaiueGraphicsHandle ib)
{
    Stage("FIRST indexed frame (no warm-up)");
    const LaiueGraphicsDrawItemV2 item = Item(vb, ib, 6u, 0, -0.125f, -0.125f, 1.0f);
    Begin(device);
    Submit(device, &item);
    Capture(device, 1u);
    /* Interior points in BOTH triangles catch a triangle-list fallback too. */
    ColorAt(-0.0625f, 0.0625f, UINT32_C(0xff00ff00),
            "first indexed frame shows the selected green range, including triangle two");
    ColorAt(0.0625f, -0.0625f, UINT32_C(0xff00ff00),
            "first indexed frame shows triangle one without a second-frame upload");
}

static void AlternatingRanges(LaiueGraphicsDeviceV2 *device, LaiueGraphicsHandle vb,
                              LaiueGraphicsHandle ia, LaiueGraphicsHandle ib)
{
    Stage("independent index buffers, signed offsets and alternating ranges");
    const uint64_t used = Diagnostics(device).geometryPoolUsedBytes;
    for (uint32_t frame = 0u; frame < 3u; ++frame)
    {
        const bool reverse = (frame & 1u) != 0u;
        LaiueGraphicsDrawItemV2 draws[4] = {
            Item(vb, ia, reverse ? 6u : 0u, reverse ? -4 : 4, -0.875f, 0.5f, 1.0f),
            Item(vb, ia, reverse ? 0u : 6u, reverse ? 4 : -4, -0.375f, 0.5f, 1.0f),
            Item(vb, ib, reverse ? 6u : 0u, 0, 0.125f, 0.5f, 1.0f),
            Item(vb, ib, reverse ? 0u : 6u, 0, 0.625f, 0.5f, 1.0f),
        };
        Begin(device);
        Expect(device->submit(device, draws, 4u) != 0u, "multiple ranges coexist in one frame");
        Capture(device, 4u);
        ColorAt(-0.75f, 0.625f, reverse ? UINT32_C(0xff0000ff) : UINT32_C(0xff00ff00),
                "first signed index range retains its own vertex base");
        ColorAt(-0.25f, 0.625f, reverse ? UINT32_C(0xff00ff00) : UINT32_C(0xff0000ff),
                "second range does not replace the first mesh");
        ColorAt(0.25f, 0.625f, reverse ? UINT32_C(0xff0000ff) : UINT32_C(0xff00ff00),
                "another index buffer selects the expected range");
        ColorAt(0.75f, 0.625f, reverse ? UINT32_C(0xff00ff00) : UINT32_C(0xff0000ff),
                "the last range survives command ordering");
        Expect(Diagnostics(device).geometryPoolUsedBytes == used,
               "indexed submits do not allocate expanded vertex meshes");
    }
}

static void LargeRawIndices(LaiueGraphicsDeviceV2 *device, LaiueGraphicsHandle vb)
{
    Stage("full uint32 raw indices with INT32_MIN base vertex");
    const uint32_t raw[6] = {UINT32_C(0x80000000), UINT32_C(0x80000001), UINT32_C(0x80000002),
                             UINT32_C(0x80000000), UINT32_C(0x80000002), UINT32_C(0x80000003)};
    LaiueGraphicsHandle handle = 0u;
    const LaiueGraphicsBufferDescV1 desc = {sizeof(desc), LAIUE_GRAPHICS_BUFFER_USAGE_INDEX,
                                            sizeof(raw)};
    Expect(device->createBuffer(device, &desc, &handle) != 0u,
           "large raw indices have a small typed buffer");
    const uint64_t used = Diagnostics(device).geometryPoolUsedBytes;
    (void)used; /* Only Vulkan may reject an unsupported raw index range. */
    const LaiueGraphicsBufferUploadV1 upload = {
        .structSize = sizeof(upload), .buffer = handle, .data = raw, .sizeBytes = sizeof(raw)};
    if (device->uploadBuffer(device, &upload) == 0u)
    {
        Expect(!LAIUE_GRAPHICS_TEST_D3D12 && Diagnostics(device).geometryPoolUsedBytes == used,
               "limited Vulkan drivers reject unsupported raw indices without GPU allocation");
        device->destroyHandle(device, handle);
        Stage("driver raw-index limit rejected the upload atomically");
        return;
    }
    const LaiueGraphicsDrawItemV2 draw = Item(vb, handle, 0u, INT32_MIN, -0.125f, -0.125f, 1.0f);
    Begin(device);
    Submit(device, &draw);
    Capture(device, 1u);
    ColorAt(
        -0.0625f, 0.0625f, UINT32_C(0xff0000ff),
        "large raw indices plus the signed base resolve triangle two to vertices zero to three");
    ColorAt(0.0625f, -0.0625f, UINT32_C(0xff0000ff),
            "large raw indices plus the signed base resolve triangle one without overflow");
    device->destroyHandle(device, handle);
}

static void PartialIndexUpload(LaiueGraphicsDeviceV2 *device, LaiueGraphicsHandle vb,
                               LaiueGraphicsHandle ib)
{
    Stage("partial index upload affects its FIRST following frame");
    const LaiueGraphicsBufferUploadV1 patch = {
        .structSize = sizeof(patch),
        .offsetBytes = 6u * sizeof(uint32_t),
        .buffer = ib,
        .data = indicesA + 6u,
        .sizeBytes = 6u * sizeof(uint32_t),
    };
    Expect(device->uploadBuffer(device, &patch) != 0u, "half of an IB is updated independently");
    const LaiueGraphicsDrawItemV2 item = Item(vb, ib, 6u, 0, 0.375f, -0.125f, 1.0f);
    Begin(device);
    Submit(device, &item);
    Capture(device, 1u);
    ColorAt(0.4375f, 0.0625f, UINT32_C(0xff00ff00), "patched triangle two is immediately green");
    ColorAt(0.5625f, -0.0625f, UINT32_C(0xff00ff00), "patched triangle one is immediately green");
}

static void WholeVertexUpload(LaiueGraphicsDeviceV2 *device)
{
    Stage("a vertex buffer keeps no CPU copy and takes whole uploads only");
    const LaiueGraphicsDiagnosticsV2 before = Diagnostics(device);
    const LaiueGraphicsHandle buffer =
        Buffer(device, LAIUE_GRAPHICS_BUFFER_USAGE_VERTEX, vertices, sizeof(vertices));
    Expect(Diagnostics(device).cpuShadowBytes == before.cpuShadowBytes,
           "the bytes of a vertex buffer stay only in the GPU");
    const LaiueGraphicsBufferUploadV1 part = {
        .structSize = sizeof(part),
        .buffer = buffer,
        .offsetBytes = sizeof(vertices[0]),
        .data = vertices + 4u,
        .sizeBytes = sizeof(vertices[0]),
    };
    Expect(device->uploadBuffer(device, &part) == 0u, "a part of a vertex buffer is refused");
    const LaiueGraphicsDrawItemV2 item = Item(buffer, 0u, 0u, 0, 0.375f, -0.125f, 1.0f);
    Begin(device);
    Submit(device, &item);
    Capture(device, 1u);
    ColorAt(0.5625f, -0.0625f, UINT32_C(0xff0000ff), "the refused part changes nothing");
    device->destroyHandle(device, buffer);
}

static void TexturedIndices(LaiueGraphicsDeviceV2 *device, LaiueGraphicsHandle ib)
{
    Stage("indexed UV/color and texture bindings");
    LaiueGraphicsVertexV2 white[4];
    memcpy(white, vertices, sizeof(white));
    for (uint32_t i = 0u; i < 4u; ++i)
        white[i].colorRGBA = UINT32_C(0xffffffff);
    LaiueGraphicsHandle vb =
        Buffer(device, LAIUE_GRAPHICS_BUFFER_USAGE_VERTEX, white, sizeof(white));
    static const uint8_t texels[16] = {255u, 0u, 0u,   255u, 0u,   255u, 0u, 255u,
                                       0u,   0u, 255u, 255u, 255u, 255u, 0u, 255u};
    LaiueGraphicsTextureDescV1 textureDesc = {
        sizeof(textureDesc), LAIUE_GRAPHICS_FORMAT_RGBA8_UNORM, {2u, 2u, 1u}, 1u, 0u};
    LaiueGraphicsHandle texture = 0u, sampler = 0u;
    Expect(device->createTexture(device, &textureDesc, &texture) != 0u && texture != 0u,
           "checker texture creates");
    LaiueGraphicsTextureUploadV1 upload = {.structSize = sizeof(upload),
                                           .texture = texture,
                                           .data = texels,
                                           .sizeBytes = sizeof(texels),
                                           .rowPitchBytes = 8u};
    Expect(device->uploadTexture(device, &upload) != 0u, "checker texture uploads");
    LaiueGraphicsSamplerDescV1 samplerDesc = {
        sizeof(samplerDesc),          LAIUE_GRAPHICS_FILTER_NEAREST, LAIUE_GRAPHICS_FILTER_NEAREST,
        LAIUE_GRAPHICS_ADDRESS_CLAMP, LAIUE_GRAPHICS_ADDRESS_CLAMP,  LAIUE_GRAPHICS_ADDRESS_CLAMP};
    Expect(device->createSampler(device, &samplerDesc, &sampler) != 0u && sampler != 0u,
           "explicit nearest sampler creates");
    LaiueGraphicsDrawItemV2 item = Item(vb, ib, 0u, 0, -0.5f, -0.5f, 4.0f);
    item.texture = texture;
    item.sampler = sampler;
    Begin(device);
    Submit(device, &item);
    Capture(device, 1u);
    ColorAt(-0.25f, -0.25f, UINT32_C(0xff0000ff), "indexed bottom left retains UV (0,0)");
    ColorAt(0.25f, -0.25f, UINT32_C(0xff00ff00), "indexed bottom right retains UV (1,0)");
    ColorAt(-0.25f, 0.25f, UINT32_C(0xffff0000), "indexed top left retains UV (0,1)");
    ColorAt(0.25f, 0.25f, UINT32_C(0xff00ffff), "indexed top right retains UV (1,1)");

    // Sample past the right edge. Each draw changes just one binding and
    // the next command list starts with the same bindings as the last draw.
    for (uint32_t i = 0u; i < 4u; ++i)
        white[i].uv[0] += 1.0f;
    const LaiueGraphicsHandle shifted =
        Buffer(device, LAIUE_GRAPHICS_BUFFER_USAGE_VERTEX, white, sizeof(white));
    LaiueGraphicsHandle repeat = 0u;
    samplerDesc.addressModeU = LAIUE_GRAPHICS_ADDRESS_REPEAT;
    Expect(device->createSampler(device, &samplerDesc, &repeat) != 0u, "repeat sampler creates");
    for (uint32_t frame = 0u; frame < 2u; ++frame)
    {
        Begin(device);
        item = Item(vb, ib, 0u, 0, -1.0f, -0.5f, 2.0f);
        item.texture = texture;
        item.sampler = sampler;
        Submit(device, &item);
        item.originRelative[0] += 0.5f;
        item.vertexBuffer = shifted;
        Submit(device, &item);
        item.originRelative[0] += 0.5f;
        item.sampler = repeat;
        Submit(device, &item);
        item.originRelative[0] += 0.5f;
        item.texture = 0u;
        Submit(device, &item);
        item = Item(vb, ib, 0u, 0, -1.0f, 0.0f, 2.0f);
        item.texture = texture;
        item.sampler = sampler;
        Submit(device, &item);
        Capture(device, 5u);
        ColorAt(-0.875f, -0.375f, UINT32_C(0xff0000ff), "the first draw binds every input");
        ColorAt(-0.375f, -0.375f, UINT32_C(0xff00ff00), "new UVs use the same clamp sampler");
        ColorAt(0.125f, -0.375f, UINT32_C(0xff0000ff), "repeat applies to the same texture");
        ColorAt(0.625f, -0.375f, UINT32_C(0xffffffff), "removing a texture selects the fallback");
        ColorAt(-0.875f, 0.125f, UINT32_C(0xff0000ff), "the original bindings can be restored");
    }
    device->destroyHandle(device, repeat);
    device->destroyHandle(device, shifted);
    device->destroyHandle(device, sampler);
    device->destroyHandle(device, texture);
    device->destroyHandle(device, vb);
}

#define BRIEF_TEXTURE_SIDE 2048u

static void UploadTexel(LaiueGraphicsDeviceV2 *device, LaiueGraphicsHandle texture,
                        const uint8_t texel[4])
{
    const LaiueGraphicsTextureUploadV1 upload = {.structSize = sizeof(upload),
                                                 .texture = texture,
                                                 .data = texel,
                                                 .sizeBytes = 4u,
                                                 .rowPitchBytes = 4u};
    Expect(device->uploadTexture(device, &upload) != 0u, "a texel uploads");
}

/* Uploads wait for the start of a frame. More of them than the queue holds
 * reach the GPU on the spot, and the order must survive that split. */
static void QueuedTextureUploads(LaiueGraphicsDeviceV2 *device, LaiueGraphicsHandle ib)
{
    Stage("queued texture uploads keep their order and survive a destroyed texture");
    LaiueGraphicsVertexV2 white[4];
    memcpy(white, vertices, sizeof(white));
    for (uint32_t i = 0u; i < 4u; ++i)
        white[i].colorRGBA = UINT32_C(0xffffffff);
    LaiueGraphicsHandle vb =
        Buffer(device, LAIUE_GRAPHICS_BUFFER_USAGE_VERTEX, white, sizeof(white));
    LaiueGraphicsTextureDescV1 textureDesc = {
        sizeof(textureDesc), LAIUE_GRAPHICS_FORMAT_RGBA8_UNORM, {1u, 1u, 1u}, 1u, 0u};
    LaiueGraphicsHandle texture = 0u, dropped = 0u, sampler = 0u;
    Expect(device->createTexture(device, &textureDesc, &texture) != 0u && texture != 0u &&
               device->createTexture(device, &textureDesc, &dropped) != 0u && dropped != 0u,
           "single texel textures create");
    LaiueGraphicsSamplerDescV1 samplerDesc = {
        sizeof(samplerDesc),          LAIUE_GRAPHICS_FILTER_NEAREST, LAIUE_GRAPHICS_FILTER_NEAREST,
        LAIUE_GRAPHICS_ADDRESS_CLAMP, LAIUE_GRAPHICS_ADDRESS_CLAMP,  LAIUE_GRAPHICS_ADDRESS_CLAMP};
    Expect(device->createSampler(device, &samplerDesc, &sampler) != 0u && sampler != 0u,
           "explicit nearest sampler creates");
    LaiueGraphicsDrawItemV2 item = Item(vb, ib, 0u, 0, -0.5f, -0.5f, 4.0f);
    item.texture = texture;
    item.sampler = sampler;

    static const uint8_t red[4] = {255u, 0u, 0u, 255u};
    static const uint8_t green[4] = {0u, 255u, 0u, 255u};
    static const uint8_t blue[4] = {0u, 0u, 255u, 255u};
    // Distinct destinations force two full upload queues to use the same
    // allocator without a frame, even when consecutive writes are folded.
    for (uint32_t i = 0u; i < 256u; ++i)
    {
        UploadTexel(device, texture, red);
        UploadTexel(device, dropped, blue);
    }
    UploadTexel(device, texture, red);
    UploadTexel(device, texture, green);
    Begin(device);
    Submit(device, &item);
    Capture(device, 1u);
    ColorAt(0.0f, 0.0f, UINT32_C(0xff00ff00), "the last of more uploads than the queue holds wins");

    item.texture = dropped;
    Begin(device);
    Submit(device, &item);
    Capture(device, 1u);
    ColorAt(0.0f, 0.0f, UINT32_C(0xffff0000), "a previously flushed texture keeps its own pixels");
    item.texture = texture;
    UploadTexel(device, dropped, red);
    UploadTexel(device, texture, blue);
    device->destroyHandle(device, dropped);
    Begin(device);
    Submit(device, &item);
    Capture(device, 1u);
    ColorAt(0.0f, 0.0f, UINT32_C(0xffff0000), "a new upload reaches its first following frame");

    /* Large enough that the GPU is often still copying it after endFrame, so
     * the texture dies while the frame that reads it is in flight. */
    static uint32_t briefTexels[BRIEF_TEXTURE_SIDE * BRIEF_TEXTURE_SIDE];
    for (uint32_t i = 0u; i < BRIEF_TEXTURE_SIDE * BRIEF_TEXTURE_SIDE; ++i)
        briefTexels[i] = UINT32_C(0xff00ff00);
    LaiueGraphicsTextureDescV1 briefDesc = textureDesc;
    briefDesc.extent.width = briefDesc.extent.height = BRIEF_TEXTURE_SIDE;
    for (uint32_t i = 0u; i < 8u; ++i)
    {
        LaiueGraphicsHandle brief = 0u;
        Expect(device->createTexture(device, &briefDesc, &brief) != 0u && brief != 0u,
               "a short-lived texture creates");
        const LaiueGraphicsTextureUploadV1 upload = {.structSize = sizeof(upload),
                                                     .texture = brief,
                                                     .data = briefTexels,
                                                     .sizeBytes = sizeof(briefTexels)};
        Expect(device->uploadTexture(device, &upload) != 0u, "a short-lived texture uploads");
        LaiueGraphicsDrawItemV2 briefItem = item;
        briefItem.texture = brief;
        Begin(device);
        Submit(device, &briefItem);
        Expect(device->endFrame(device) != 0u, "a frame with a short-lived texture ends");
        device->destroyHandle(device, brief);
    }
    Begin(device);
    Submit(device, &item);
    Capture(device, 1u);
    ColorAt(0.0f, 0.0f, UINT32_C(0xffff0000), "frames go on after textures destroyed in flight");

    device->destroyHandle(device, sampler);
    device->destroyHandle(device, texture);
    device->destroyHandle(device, vb);
}

static void FillInstances(void)
{
    memset(instances, 0, sizeof(instances));
    instances[0].originRelative[0] = -0.75f;
    instances[1].originRelative[0] = -0.125f;
    instances[2].originRelative[0] = 0.5f;
    for (uint32_t i = 0u; i < 3u; ++i)
    {
        instances[i].originRelative[1] = -0.5f;
        instances[i].scale = 0.5f;
    }
    /* A quarter turn cannot be reproduced by merely negating the scale. */
    instances[1].rotation[2] = instances[1].rotation[3] = 0.7071067811865475f;
    instances[2].rotation[2] = 1.0f;
    instances[2].scale = -0.5f;
}

static void InstancePixels(LaiueGraphicsDeviceV2 *device, LaiueGraphicsHandle vb,
                           LaiueGraphicsHandle ib)
{
    Stage("GPU instances match scalar pixels; quaternion, signed scale and mixed state");
    const LaiueGraphicsHandle triangle =
        Buffer(device, LAIUE_GRAPHICS_BUFFER_USAGE_VERTEX, vertices + 4u, 3u * sizeof(vertices[0]));
    LaiueGraphicsVertexV2 rotatedVertices[8];
    memcpy(rotatedVertices, vertices, sizeof(rotatedVertices));
    for (uint32_t i = 0u; i < 8u; ++i)
    {
        rotatedVertices[i].position[0] = -vertices[i].position[1];
        rotatedVertices[i].position[1] = vertices[i].position[0];
    }
    const LaiueGraphicsHandle quarterTurn = Buffer(device, LAIUE_GRAPHICS_BUFFER_USAGE_VERTEX,
                                                   rotatedVertices, sizeof(rotatedVertices));
    const LaiueGraphicsDrawItemV2 before = Item(vb, ib, 0u, 0, -0.25f, 0.75f, -1.0f);
    const LaiueGraphicsDrawItemV2 after = Item(vb, ib, 0u, 0, 0.75f, 0.75f, -1.0f);
    const LaiueGraphicsDrawItemV2 batch = Item(vb, ib, 6u, 0, 0.0625f, 0.03125f, 2.0f);
    const LaiueGraphicsDrawItemV2 plain = Item(triangle, 0u, 0u, 0, 0.0f, 0.0f, 1.0f);
    LaiueGraphicsInstanceV2 last = {.originRelative = {0.625f, -0.875f, -0.1f}, .scale = 0.5f};
    FillInstances();
    Begin(device);
    Submit(device, &before);
    for (uint32_t i = 0u; i < 3u; ++i)
    {
        LaiueGraphicsDrawItemV2 scalar = batch;
        scalar.originRelative[0] += instances[i].originRelative[0];
        scalar.originRelative[1] += instances[i].originRelative[1];
        scalar.scale *= instances[i].scale * (i == 2u ? -1.0f : 1.0f);
        if (i == 1u)
            scalar.vertexBuffer = quarterTurn;
        Submit(device, &scalar);
    }
    LaiueGraphicsDrawItemV2 lastScalar = plain;
    lastScalar.originRelative[0] += last.originRelative[0];
    lastScalar.originRelative[1] += last.originRelative[1];
    lastScalar.originRelative[2] += last.originRelative[2];
    lastScalar.scale = last.scale;
    Submit(device, &lastScalar);
    Submit(device, &after);
    Capture(device, 6u);
    memcpy(referencePixels, pixels + GUARD_BYTES, FRAME_BYTES);
    ColorAt(-0.5625f, -0.34375f, UINT32_C(0xff00ff00), "identity instance reference is visible");
    ColorAt(-0.1875f, -0.34375f, UINT32_C(0xff00ff00), "quarter-turn reference is visible");
    ColorAt(0.6875f, -0.34375f, UINT32_C(0xff00ff00),
            "negative-scale rotated reference is visible");
    ColorAt(-0.375f, 0.625f, UINT32_C(0xff0000ff),
            "ordinary negative scale before the batch is visible");
    ColorAt(0.625f, 0.625f, UINT32_C(0xff0000ff),
            "ordinary negative scale after the batch is visible");
    ColorAt(0.71875f, -0.84375f, UINT32_C(0xff00ff00), "non-indexed instance reference is visible");
    const LaiueGraphicsDiagnosticsV2 original = Diagnostics(device);
    for (uint32_t frame = 0u; frame < 3u; ++frame)
    {
        FillInstances();
        Begin(device);
        Submit(device, &before);
        Expect(device->submitInstances(device, &batch, instances, 3u) != 0u,
               "indexed GPU instance batch submits");
        memset(instances, 0, sizeof(instances));
        Expect(device->submitInstances(device, &plain, &last, 1u) != 0u,
               "a following non-indexed batch retains its own ring offset");
        Expect(device->submitInstances(device, NULL, NULL, 0u) != 0u,
               "zero instances is an explicit no-op");
        Submit(device, &after);
        Capture(device, 4u);
        Expect(memcmp(referencePixels, pixels + GUARD_BYTES, FRAME_BYTES) == 0,
               "GPU instance image equals scalar placements after caller memory overwrite");
        const LaiueGraphicsDiagnosticsV2 current = Diagnostics(device);
        Expect(current.geometryPoolUsedBytes <= original.geometryPoolUsedBytes &&
                   current.cpuShadowBytes == original.cpuShadowBytes &&
                   current.resourceHandleCount == original.resourceHandleCount,
               "GPU instance calls retain one mesh without expanded CPU or geometry-pool copies");
    }
    device->destroyHandle(device, triangle);
    device->destroyHandle(device, quarterTurn);
}

static void SkyColor(LaiueGraphicsDeviceV2 *device)
{
    Stage("the clear colour shows behind the scene");
    Expect(device->structSize >= LAIUE_GRAPHICS_DEVICE_V2_CLEAR_COLOR_SIZE &&
               device->setClearColor != NULL,
           "provider publishes the clear colour tail");
    const float sky[3] = {0.0f, 1.0f, 1.0f};
    const float tooBright[3] = {0.0f, 1.5f, 0.0f};
    const float negative[3] = {-0.25f, 0.0f, 0.0f};
    float notFinite[3] = {0.0f, 0.0f, 0.0f};
    const uint32_t quietNan = UINT32_C(0x7fc00000);
    memcpy(&notFinite[1], &quietNan, sizeof(quietNan));
    Expect(device->setClearColor(device, sky) != 0u, "a colour in range is accepted");
    Expect(device->setClearColor(device, tooBright) == 0u &&
               device->setClearColor(device, negative) == 0u &&
               device->setClearColor(device, notFinite) == 0u &&
               device->setClearColor(device, NULL) == 0u,
           "colours out of range are rejected");
    Begin(device);
    Capture(device, 0u);
    ColorAt(0.0f, 0.0f, UINT32_C(0xffffff00), "an empty frame shows the last accepted colour");
    ColorAt(-0.9f, 0.9f, UINT32_C(0xffffff00), "the colour covers the whole frame");
    /* The other cases probe the default background. */
    const float original[3] = {0.035f, 0.055f, 0.09f};
    Expect(device->setClearColor(device, original) != 0u, "the default colour is restored");
}

static void VerticalSync(LaiueGraphicsDeviceV2 *device)
{
    Stage("vertical sync can be switched off and on");
    Expect(device->structSize >= LAIUE_GRAPHICS_DEVICE_V2_VERTICAL_SYNC_SIZE &&
               device->setVerticalSync != NULL && device->getVerticalSync != NULL,
           "provider publishes the vertical sync tail");
    Expect(device->getVerticalSync(device) == 1u, "vertical sync starts on");
    Expect(device->setVerticalSync(device, 2u) == 0u && device->getVerticalSync(device) == 1u,
           "a value other than 0 or 1 is rejected");
    Expect(device->setVerticalSync(device, 0u) != 0u && device->getVerticalSync(device) == 0u,
           "vertical sync turns off");
    for (uint32_t frame = 0u; frame < 3u; ++frame)
    {
        Begin(device);
        Expect(device->endFrame(device) != 0u, "frames present without vertical sync");
    }
    Expect(device->setVerticalSync(device, 1u) != 0u && device->getVerticalSync(device) == 1u,
           "vertical sync turns back on");
}

static void Reject(LaiueGraphicsDeviceV2 *device, const LaiueGraphicsDrawItemV2 *item,
                   const char *reason)
{
    Expect(device->submit(device, item, 1u) == 0u, reason);
    const LaiueGraphicsInstanceV2 valid = {.scale = 1.0f};
    Expect(device->submitInstances(device, item, &valid, 1u) == 0u, reason);
}

static void RejectNonfiniteFields(LaiueGraphicsDeviceV2 *device,
                                  const LaiueGraphicsDrawItemV2 *item)
{
    static const volatile uint32_t badBits[] = {
        UINT32_C(0x7f800000), UINT32_C(0xff800000), UINT32_C(0x7fc00000), UINT32_C(0xffc00000),
        UINT32_C(0x7f800001), UINT32_C(0xff800001), UINT32_C(0x7fffffff), UINT32_C(0xffffffff)};
    for (uint32_t encoding = 0u; encoding < sizeof(badBits) / sizeof(badBits[0]); ++encoding)
    {
        const uint32_t bits = badBits[encoding];
        for (uint32_t field = 0u; field < 8u; ++field)
        {
            LaiueGraphicsInstanceV2 instance = {.scale = 1.0f};
            float *destination = field < 3u    ? &instance.originRelative[field]
                                 : field == 3u ? &instance.scale
                                               : &instance.rotation[field - 4u];
            // Copy runtime bits into caller memory without forming a float argument.
            memcpy(destination, &bits, sizeof(bits));
            Expect(device->submitInstances(device, item, &instance, 1u) == 0u,
                   "both signs of infinity and NaN are rejected in every instance field");
        }
        for (uint32_t field = 0u; field < 4u; ++field)
        {
            LaiueGraphicsDrawItemV2 invalid = *item;
            LaiueGraphicsInstanceV2 instance = {.scale = 1.0f};
            float *destination = field < 3u ? &invalid.originRelative[field] : &invalid.scale;
            memcpy(destination, &bits, sizeof(bits));
            Expect(device->submit(device, &invalid, 1u) == 0u &&
                       device->submitInstances(device, &invalid, &instance, 1u) == 0u,
                   "both ordinary and instance draws reject nonfinite base transforms");
        }
    }
}

static void InvalidGeometry(LaiueGraphicsDeviceV2 *device, LaiueGraphicsDeviceV2 *other,
                            LaiueGraphicsHandle vb, LaiueGraphicsHandle ib)
{
    Stage("invalid ranges, wrong usage, foreign/stale handles and bounded instance preflight");
    const LaiueGraphicsHandle foreign =
        Buffer(other, LAIUE_GRAPHICS_BUFFER_USAGE_INDEX, indicesA, sizeof(indicesA));
    const LaiueGraphicsHandle stale =
        Buffer(device, LAIUE_GRAPHICS_BUFFER_USAGE_INDEX, indicesA, sizeof(indicesA));
    device->destroyHandle(device, stale);
    const LaiueGraphicsHandle replacement =
        Buffer(device, LAIUE_GRAPHICS_BUFFER_USAGE_INDEX, indicesA, sizeof(indicesA));
    Expect(replacement != stale, "reused slots have a new generation");
    LaiueGraphicsDrawItemV2 item = Item(vb, ib, 0u, 0, 0.0f, 0.0f, 1.0f);
    Begin(device);
    item.firstIndex = UINT32_MAX;
    Reject(device, &item, "overflowing first index is rejected");
    item.firstIndex = 12u;
    Reject(device, &item, "range beyond the index endpoint is rejected");
    item.firstIndex = 0u;
    item.vertexOffset = -1;
    Reject(device, &item, "negative resolved vertex index is rejected");
    item.vertexOffset = INT32_MAX;
    Reject(device, &item, "large signed vertex base is rejected before GPU access");
    item.vertexOffset = INT32_MIN;
    Reject(device, &item, "minimum signed vertex base is rejected without signed overflow");
    item.vertexOffset = 0;
    item.indexCount = 5u;
    Reject(device, &item, "non-triangle index count is rejected");
    item.indexCount = 6u;
    item.indexBuffer = vb;
    Reject(device, &item, "vertex-only buffer cannot become an index buffer");
    item.indexBuffer = foreign;
    Reject(device, &item, "index resource from another device is rejected");
    item.indexBuffer = stale;
    Reject(device, &item, "destroyed index handle remains invalid after slot reuse");
    item.indexBuffer = ib;
    item.vertexBuffer = 0u;
    Reject(device, &item, "indexed geometry requires a vertex buffer");
    item.vertexBuffer = foreign;
    Reject(device, &item, "a foreign vertex handle is rejected before slot lookup");
    item.vertexBuffer = stale;
    Reject(device, &item, "a stale vertex handle cannot reuse a live slot");
    item.vertexBuffer = replacement;
    Reject(device, &item, "index-only buffer cannot become a vertex buffer");
    item.vertexBuffer = vb;
    LaiueGraphicsInstanceV2 valid = {.scale = 1.0f};
    const LaiueGraphicsInstanceV2 *unreadable = (const LaiueGraphicsInstanceV2 *)(uintptr_t)1u;
    Expect(device->submitInstances(device, &item, unreadable, INSTANCE_LIMIT + 1u) == 0u &&
               device->submitInstances(device, &item, unreadable, UINT32_MAX) == 0u,
           "oversized ring request fails BEFORE dereferencing inaccessible instance records");
    Expect(device->submitInstances(device, &item, NULL, 1u) == 0u,
           "nonempty instance call needs records");
    union
    {
        uint32_t bits;
        float value;
    } invalid = {UINT32_C(0x7fc00000)};
    valid.originRelative[1] = invalid.value;
    Expect(device->submitInstances(device, &item, &valid, 1u) == 0u,
           "nonfinite instance translation is rejected");
    valid.originRelative[1] = 0.0f;
    valid.rotation[3] = 2.0f;
    Expect(device->submitInstances(device, &item, &valid, 1u) == 0u,
           "nonunit quaternion is rejected instead of silently distorting geometry");
    valid.rotation[3] = 0.0f;
    valid.rotation[0] = invalid.value;
    Expect(device->submitInstances(device, &item, &valid, 1u) == 0u,
           "nonfinite quaternion is rejected before recording");
    valid.rotation[0] = 0.0f;
    valid.scale = invalid.value;
    Expect(device->submitInstances(device, &item, &valid, 1u) == 0u,
           "nonfinite instance scale is rejected before recording");
    LaiueGraphicsInstanceV2 mixed[3] = {
        {.scale = 1.0f}, {.scale = -1.0f, .rotation = {0.0f, 0.0f, 0.6f, 0.8f}}, valid};
    Expect(device->submitInstances(device, &item, mixed, 3u) == 0u,
           "a bad final transform rejects the entire mixed rotation batch");
    RejectNonfiniteFields(device, &item);
    Capture(device, 0u);

    // Adjacent binary32 values straddle each end of the squared-length tolerance.
    static const uint32_t rotations[] = {0x3f7fffacu, 0x3f7fffadu, 0x3f800029u, 0x3f80002au,
                                         0x80000000u};
    Begin(device);
    valid.scale = 1.0f;
    for (uint32_t i = 0u; i < sizeof(rotations) / sizeof(rotations[0]); ++i)
    {
        memcpy(&valid.rotation[3], &rotations[i], sizeof(float));
        const bool accepted = device->submitInstances(device, &item, &valid, 1u) != 0u;
        Expect(accepted == (i != 0u && i != 3u), "quaternion length boundaries and signed zero");
    }
    Capture(device, 3u);
    device->destroyHandle(device, replacement);
    other->destroyHandle(other, foreign);

    uint32_t invalidIndex = UINT32_MAX;
    LaiueGraphicsBufferUploadV1 patch = {.structSize = sizeof(patch),
                                         .buffer = ib,
                                         .data = &invalidIndex,
                                         .sizeBytes = sizeof(invalidIndex)};
    if (device->uploadBuffer(device, &patch) == 0u)
    {
        // Спецификация обещает значения индексов только до 2^24 - 1: драйвер с таким
        // пределом не примет большее уже при загрузке.
        Expect(!LAIUE_GRAPHICS_TEST_D3D12, "only Vulkan may limit raw index values");
        invalidIndex = UINT32_C(0x00ffffff);
        Expect(device->uploadBuffer(device, &patch) != 0u,
               "index bytes may upload before range validation");
    }
    Begin(device);
    Reject(device, &item, "out-of-range uint32 element is rejected against the selected VB");
    Capture(device, 0u);
    patch.data = indicesA;
    Expect(device->uploadBuffer(device, &patch) != 0u,
           "rejected geometry does not poison later uploads");
}

static void LegacyTables(LaiueGraphicsDeviceV2 *device, LaiueGraphicsHandle vb,
                         LaiueGraphicsHandle ib)
{
    Stage("physically short tables and legacy ordinary submission");
    struct
    {
        uint32_t structSize, abiVersion;
    } shortTable = {8u, 2u};
    _Static_assert(sizeof(shortTable) == 8u, "the short provider contains only its header");
#if defined(_WIN32)
    /* End the actual eight-byte object at an inaccessible page. Reading its
     * nonexistent context or callback tail now fails even in Release. */
    SYSTEM_INFO systemInfo;
    GetSystemInfo(&systemInfo);
    const SIZE_T pageBytes = systemInfo.dwPageSize;
    uint8_t *guarded = VirtualAlloc(NULL, pageBytes * 2u, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    Expect(guarded != NULL && pageBytes >= sizeof(shortTable), "ABI guard pages allocate");
    DWORD oldProtection = 0u;
    Expect(VirtualProtect(guarded + pageBytes, pageBytes, PAGE_NOACCESS, &oldProtection) != 0,
           "the memory beyond the short provider is inaccessible");
    LaiueGraphicsDeviceV2 *shortDevice =
        (LaiueGraphicsDeviceV2 *)(guarded + pageBytes - sizeof(shortTable));
    memcpy(shortDevice, &shortTable, sizeof(shortTable));
#else
    LaiueGraphicsDeviceV2 *shortDevice = (LaiueGraphicsDeviceV2 *)&shortTable;
#endif
    const LaiueGraphicsDrawItemV2 item = Item(vb, ib, 0u, 0, -0.125f, -0.125f, 1.0f);
    const LaiueGraphicsInstanceV2 instance = {.scale = 1.0f};
    const LaiueGraphicsV2GetCapabilitiesFn capabilities = device->getCapabilities;
    const LaiueGraphicsV2SubmitInstancesFn submitInstances = device->submitInstances;
    const LaiueGraphicsV2SetClearColorFn setClearColor = device->setClearColor;
    const LaiueGraphicsV2SetVerticalSyncFn setVerticalSync = device->setVerticalSync;
    const LaiueGraphicsV2GetVerticalSyncFn getVerticalSync = device->getVerticalSync;
    const float sky[3] = {0.5f, 0.5f, 0.5f};
    Expect(capabilities(shortDevice) == 0u &&
               submitInstances(shortDevice, &item, &instance, 1u) == 0u &&
               submitInstances(shortDevice, NULL, NULL, 0u) == 0u &&
               setClearColor(shortDevice, sky) == 0u && setVerticalSync(shortDevice, 0u) == 0u &&
               getVerticalSync(shortDevice) == 0u,
           "callbacks reject an actual eight-byte table without reading context");
#if defined(_WIN32)
    Expect(VirtualFree(guarded, 0u, MEM_RELEASE) != 0, "ABI guard pages release");
#endif
    LegacyDeviceV2 old;
    memcpy(&old, device, sizeof(old));
    old.structSize = sizeof(old);
    /* This full old prefix has context, but a missing tail must be detected
     * before attempting to use it. The ordinary callback below gets the real
     * context restored and exercises this same physically old object. */
    old.context = (void *)(uintptr_t)1u;
    Expect(capabilities((const LaiueGraphicsDeviceV2 *)&old) == 0u &&
               submitInstances((LaiueGraphicsDeviceV2 *)&old, &item, &instance, 1u) == 0u &&
               submitInstances((LaiueGraphicsDeviceV2 *)&old, NULL, NULL, 0u) == 0u &&
               setClearColor((LaiueGraphicsDeviceV2 *)&old, sky) == 0u &&
               setVerticalSync((LaiueGraphicsDeviceV2 *)&old, 0u) == 0u &&
               getVerticalSync((const LaiueGraphicsDeviceV2 *)&old) == 0u,
           "missing tails return unsupported before touching the invalid context");
    old.context = device->context;
    Begin(device);
    Expect(old.submit((LaiueGraphicsDeviceV2 *)&old, &item, 1u) != 0u,
           "a physically old provider prefix still supports its ordinary draw");
    Capture(device, 1u);
    ColorAt(0.0f, 0.0f, UINT32_C(0xff0000ff), "legacy prefix draws actual pixels");
}

static void DestroyRecordedResources(LaiueGraphicsDeviceV2 *device)
{
    Stage("resource retirement preserves already recorded indexed draws");
    const LaiueGraphicsHandle vb =
        Buffer(device, LAIUE_GRAPHICS_BUFFER_USAGE_VERTEX, vertices + 4u, 4u * sizeof(vertices[0]));
    const LaiueGraphicsHandle ib =
        Buffer(device, LAIUE_GRAPHICS_BUFFER_USAGE_INDEX, indicesA, 6u * sizeof(indicesA[0]));
    const LaiueGraphicsDrawItemV2 item = Item(vb, ib, 0u, 0, -0.125f, -0.125f, 1.0f);
    Begin(device);
    Submit(device, &item);
    device->destroyHandle(device, ib);
    device->destroyHandle(device, vb);
    Reject(device, &item, "destroyed resources cannot be submitted again in the same frame");
    Capture(device, 1u);
    ColorAt(0.0f, 0.0f, UINT32_C(0xff00ff00),
            "retired GPU ranges survive until recorded work completes");
}

#if LAIUE_GRAPHICS_TEST_D3D12
static void MixedUploadAndInstances(LaiueGraphicsDeviceV2 *device, LaiueGraphicsHandle ib)
{
    Stage("a fresh mesh and two instance batches share a D3D12 frame slot");
    // The batches alone fill the upload ring. The mesh also occupies its
    // start, so the second batch cannot fit beside the first one.
    enum
    {
        count = 32768
    };
    static LaiueGraphicsInstanceV2 placements[count];
    _Static_assert(sizeof(placements) == (size_t)1024u * 1024u, "one D3D12 upload ring");
    for (uint32_t i = 0u; i < count; ++i)
        placements[i] = (LaiueGraphicsInstanceV2){.originRelative = {4.0f}, .scale = 1.0f};
    placements[0].originRelative[0] = -0.625f;
    placements[count - 1u].originRelative[0] = 0.375f;

    const LaiueGraphicsHandle vb =
        Buffer(device, LAIUE_GRAPHICS_BUFFER_USAGE_VERTEX, vertices, sizeof(vertices));
    LaiueGraphicsDrawItemV2 item = Item(vb, ib, 0u, 0, 0.0f, -0.125f, 1.0f);
    Begin(device);
    Expect(device->submitInstances(device, &item, placements, 1u) != 0u, "first instance fits");
    item.firstIndex = 6u;
    Expect(device->submitInstances(device, &item, placements + 1, count - 1u) != 0u,
           "the large batch can spill out of the occupied ring");
    Capture(device, 2u);
    ColorAt(-0.5f, -0.0625f, UINT32_C(0xff0000ff), "the mesh and first instance survive the spill");
    ColorAt(0.5f, 0.0625f, UINT32_C(0xff00ff00), "the last spilled instance keeps its position");
    device->destroyHandle(device, vb);
}

static void ReuseDescriptorSlots(LaiueGraphicsDeviceV2 *device)
{
    Stage("D3D12 descriptors can fill, retire and refill");
    const LaiueGraphicsTextureDescV1 desc = {
        sizeof(desc), LAIUE_GRAPHICS_FORMAT_RGBA8_UNORM, {1u, 1u, 1u}, 1u, 0u};
    const LaiueGraphicsSamplerDescV1 sampler = {.structSize = sizeof(sampler)};
    const uint32_t initial = Diagnostics(device).resourceHandleCount;
    LaiueGraphicsHandle textures[128] = {0};
    LaiueGraphicsHandle samplers[128] = {0};
    uint32_t count = 0u;
    while (count < 128u && device->createTexture(device, &desc, &textures[count]) != 0u)
        ++count;
    Expect(count > 1u && count < 128u && textures[count] == 0u &&
               Diagnostics(device).resourceHandleCount == initial + count,
           "a failed texture creation at the descriptor limit returns its handle slot");
    uint32_t samplerCount = 0u;
    while (samplerCount < 128u &&
           device->createSampler(device, &sampler, &samplers[samplerCount]) != 0u)
        ++samplerCount;
    Expect(samplerCount > 1u && samplerCount < 128u && samplers[samplerCount] == 0u,
           "the sampler descriptor limit is independent of texture capacity");
    Begin(device);
    Expect((Diagnostics(device).flags &
            (LAIUE_GRAPHICS_DIAGNOSTICS_PACING_VALID | LAIUE_GRAPHICS_DIAGNOSTICS_SLOT_WAITED |
             LAIUE_GRAPHICS_DIAGNOSTICS_PRESENT_DEFERRED)) == 0u,
           "the next recording clears all previous pacing observations");
    for (uint32_t i = 0u; i < count; ++i)
        device->destroyHandle(device, textures[i]);
    for (uint32_t i = 0u; i < samplerCount; ++i)
        device->destroyHandle(device, samplers[i]);
    for (uint32_t i = 0u; i < 2048u; ++i)
    {
        LaiueGraphicsHandle extra = 1u;
        Expect(device->createTexture(device, &desc, &extra) == 0u && extra == 0u &&
                   device->createSampler(device, &sampler, &extra) == 0u && extra == 0u,
               "pending descriptors cannot be reused during the frame");
    }
    const LaiueGraphicsBufferDescV1 buffer = {.structSize = sizeof(buffer), .sizeBytes = 8u};
    LaiueGraphicsHandle independent = 0u;
    Expect(device->createBuffer(device, &buffer, &independent) != 0u &&
               Diagnostics(device).resourceHandleCount == initial + count + samplerCount + 1u,
           "failed descriptor requests cannot exhaust the shared table during recording");
    device->destroyHandle(device, independent);
    Capture(device, 0u);
    Expect(Diagnostics(device).resourceHandleCount == initial, "frame releases all descriptors");
    for (uint32_t pass = 0u; pass < 3u; ++pass)
    {
        for (uint32_t i = 0u; i < samplerCount; ++i)
            Expect(device->createSampler(device, &sampler, &samplers[i]) != 0u,
                   "recycling samplers across queue wrap preserves capacity");
        for (uint32_t i = 0u; i < samplerCount; ++i)
            device->destroyHandle(device, samplers[i]);
    }
    for (uint32_t i = 0u; i < count; ++i)
        Expect(device->createTexture(device, &desc, &textures[i]) != 0u,
               "all completed descriptors can be reused before the next beginFrame");
    for (uint32_t i = 0u; i < count; ++i)
        device->destroyHandle(device, textures[i]);
}
#endif

static void OverflowRecordedRetirement(LaiueGraphicsDeviceV2 *device)
{
    Stage("more than 256 retired meshes preserve recorded work and reclaim every range");
    /* Complete both frame slots so earlier tests cannot contribute retired
     * ranges to either the baseline or the queue-overflow assertion. */
    for (uint32_t frame = 0u; frame < 2u; ++frame)
    {
        Begin(device);
        Capture(device, 0u);
    }
    const LaiueGraphicsDiagnosticsV2 baseline = Diagnostics(device);
    const uint32_t meshBytes = 3u * sizeof(vertices[0]);
    for (uint32_t first = 0u; first < RETIREMENT_MESH_COUNT; first += RETIREMENT_UPLOAD_BATCH)
    {
        for (uint32_t i = first; i < first + RETIREMENT_UPLOAD_BATCH; ++i)
            retirementMeshes[i] =
                Buffer(device, LAIUE_GRAPHICS_BUFFER_USAGE_VERTEX, vertices + 4u, meshBytes);
        /* Each upload batch stays below the bounded upload budget. No
         * resource is pending when the retirement frame starts recording. */
        Begin(device);
        Capture(device, 0u);
    }
    const LaiueGraphicsDiagnosticsV2 live = Diagnostics(device);
    Expect(live.geometryPoolUsedBytes >=
                   baseline.geometryPoolUsedBytes + (uint64_t)RETIREMENT_MESH_COUNT * meshBytes &&
               live.cpuShadowBytes == baseline.cpuShadowBytes &&
               live.resourceHandleCount == baseline.resourceHandleCount + RETIREMENT_MESH_COUNT,
           "all 300 independent meshes are resident before retirement");
    const LaiueGraphicsDrawItemV2 first =
        Item(retirementMeshes[0], 0u, 0u, 0, -0.625f, -0.125f, 1.0f);
    const LaiueGraphicsDrawItemV2 last =
        Item(retirementMeshes[RETIREMENT_MESH_COUNT - 1u], 0u, 0u, 0, 0.375f, -0.125f, 1.0f);
    Begin(device);
    Submit(device, &first);
    Submit(device, &last);
    for (uint32_t i = 0u; i < RETIREMENT_MESH_COUNT; ++i)
    {
        device->destroyHandle(device, retirementMeshes[i]);
        retirementMeshes[i] = 0u;
    }
    Capture(device, 2u);
    const LaiueGraphicsDiagnosticsV2 retired = Diagnostics(device);
    /* Readback waits for the submitted work but does not drain retirement.
     * The old full-queue path freed ranges while this frame was unsent, so
     * this completed-frame counter fails regardless of GPU scheduling or
     * whether the freed bytes happened to retain the right vertex values. */
    Expect(retired.geometryPoolUsedBytes == live.geometryPoolUsedBytes,
           "queue overflow cannot release geometry during command recording");
    Expect(retired.cpuShadowBytes == baseline.cpuShadowBytes &&
               retired.resourceHandleCount == baseline.resourceHandleCount,
           "retirement releases every public handle and CPU shadow immediately");
    ColorAt(-0.4375f, -0.0625f, UINT32_C(0xff00ff00),
            "the first retired mesh survives overflow of the fixed queue");
    ColorAt(0.5625f, -0.0625f, UINT32_C(0xff00ff00),
            "the last retired mesh survives the overflow list");
    for (uint32_t frame = 0u; frame < 2u; ++frame)
    {
        Begin(device);
        Capture(device, 0u);
    }
    Expect(Diagnostics(device).geometryPoolUsedBytes == baseline.geometryPoolUsedBytes,
           "completed frame slots reclaim both the fixed queue and every overflow node");
}

/* These resources retire after EndFrame, so Vulkan needs two later
 * submissions before the third BeginFrame drains their ranges. */
static void ExpectReclaimed(LaiueGraphicsDeviceV2 *device,
                            const LaiueGraphicsDiagnosticsV2 *baseline, const char *reason)
{
    for (uint32_t frame = 0u; frame < 3u; ++frame)
    {
        Begin(device);
        Capture(device, 0u);
    }
    const LaiueGraphicsDiagnosticsV2 reclaimed = Diagnostics(device);
    Expect(reclaimed.geometryPoolUsedBytes == baseline->geometryPoolUsedBytes &&
               reclaimed.cpuShadowBytes == baseline->cpuShadowBytes &&
               reclaimed.resourceHandleCount == baseline->resourceHandleCount,
           reason);
}

static void PendingUploadBurst(LaiueGraphicsDeviceV2 *device)
{
    Stage("300 uploads prepared between frames, a partial index edit among them, render at once");
    const LaiueGraphicsDiagnosticsV2 baseline = Diagnostics(device);
    const uint32_t meshBytes = 3u * sizeof(vertices[0]);
    /* The unused range exceeds the VB so the selected triangle must use
     * CPU subrange bounds rather than the whole-buffer bounds shortcut. */
    static const uint32_t validIndices[6] = {3u, 1u, 2u, 0u, 1u, 3u};
    const LaiueGraphicsHandle vb =
        Buffer(device, LAIUE_GRAPHICS_BUFFER_USAGE_VERTEX, vertices + 4u, meshBytes);
    const LaiueGraphicsHandle ib =
        Buffer(device, LAIUE_GRAPHICS_BUFFER_USAGE_INDEX, validIndices, sizeof(validIndices));
    Begin(device);
    Capture(device, 0u);
    for (uint32_t i = 0u; i < RETIREMENT_MESH_COUNT / 2u; ++i)
        retirementMeshes[i] =
            Buffer(device, LAIUE_GRAPHICS_BUFFER_USAGE_VERTEX, vertices + 4u, meshBytes);
    /* Index 3 lies outside the three-vertex buffer; the edit queued in the
     * middle of the burst must reach the GPU in the same first frame. */
    const uint32_t firstIndex = 0u;
    const LaiueGraphicsBufferUploadV1 edit = {.structSize = sizeof(edit),
                                              .buffer = ib,
                                              .data = &firstIndex,
                                              .sizeBytes = sizeof(firstIndex)};
    Expect(device->uploadBuffer(device, &edit) != 0u,
           "a partial index edit queues behind more uploads than any fixed batch");
    for (uint32_t i = RETIREMENT_MESH_COUNT / 2u; i < RETIREMENT_MESH_COUNT; ++i)
        retirementMeshes[i] =
            Buffer(device, LAIUE_GRAPHICS_BUFFER_USAGE_VERTEX, vertices + 4u, meshBytes);
    LaiueGraphicsDrawItemV2 indexed = Item(vb, ib, 0u, 0, -0.125f, -0.125f, 1.0f);
    indexed.indexCount = 3u;
    const LaiueGraphicsDrawItemV2 last =
        Item(retirementMeshes[RETIREMENT_MESH_COUNT - 1u], 0u, 0u, 0, 0.375f, -0.125f, 1.0f);
    Begin(device);
    Submit(device, &indexed);
    Submit(device, &last);
    Capture(device, 2u);
    Expect(Diagnostics(device).uploadedBytes ==
               (uint64_t)RETIREMENT_MESH_COUNT * meshBytes + sizeof(validIndices),
           "all 300 meshes and the edited index buffer upload in their first frame");
    ColorAt(0.0625f, -0.0625f, UINT32_C(0xff00ff00),
            "the edited indices draw from the CPU shadow and the GPU copy alike");
    ColorAt(0.5625f, -0.0625f, UINT32_C(0xff00ff00),
            "the last mesh of the burst renders without a second-frame retry");
    for (uint32_t i = 0u; i < RETIREMENT_MESH_COUNT; ++i)
    {
        device->destroyHandle(device, retirementMeshes[i]);
        retirementMeshes[i] = 0u;
    }
    device->destroyHandle(device, ib);
    device->destroyHandle(device, vb);
    ExpectReclaimed(device, &baseline, "the burst leaves no resource or pool range behind");
}

static void StagingSpill(LaiueGraphicsDeviceV2 *device)
{
    Stage("18 MiB prepared between frames spills past both staging rings and renders at once");
    for (uint32_t i = 0u; i < SPILL_VERTEX_COUNT; ++i)
        spillVertices[i] = vertices[4u + i % 3u];
    const LaiueGraphicsDiagnosticsV2 baseline = Diagnostics(device);
    LaiueGraphicsHandle buffers[SPILL_BUFFER_COUNT];
    for (uint32_t i = 0u; i < SPILL_BUFFER_COUNT; ++i)
        buffers[i] = Buffer(device, LAIUE_GRAPHICS_BUFFER_USAGE_VERTEX, spillVertices,
                            (uint32_t)sizeof(spillVertices));
    const LaiueGraphicsDrawItemV2 spilled = Item(buffers[2], 0u, 0u, 0, -0.625f, -0.125f, 1.0f);
    const LaiueGraphicsDrawItemV2 last = Item(buffers[4], 0u, 0u, 0, 0.375f, -0.125f, 1.0f);
    Begin(device);
    Submit(device, &spilled);
    Submit(device, &last);
    Capture(device, 2u);
    Expect(Diagnostics(device).uploadedBytes ==
               (uint64_t)SPILL_BUFFER_COUNT * sizeof(spillVertices),
           "every spilled byte uploads in its first frame");
    ColorAt(-0.4375f, -0.0625f, UINT32_C(0xff00ff00),
            "the first buffer past both staging rings renders");
    ColorAt(0.5625f, -0.0625f, UINT32_C(0xff00ff00),
            "the buffer that opens a second overflow block renders");
    for (uint32_t i = 0u; i < SPILL_BUFFER_COUNT; ++i)
        device->destroyHandle(device, buffers[i]);
    ExpectReclaimed(device, &baseline, "the spill leaves no resource or pool range behind");
}

/* Zero where the system does not say, and then the check passes. */
static uint64_t ProcessMemoryBytes(void)
{
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS_EX counters = {.cb = sizeof(counters)};
    return K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&counters,
                                   sizeof(counters))
               ? (uint64_t)counters.PrivateUsage
               : 0u;
#elif defined(__linux__)
    FILE *file = fopen("/proc/self/statm", "r");
    if (file == NULL)
        return 0u;
    unsigned long long size = 0u;
    unsigned long long resident = 0u;
    const int fields = fscanf(file, "%llu %llu", &size, &resident);
    fclose(file);
    return fields == 2 ? (uint64_t)resident * 4096u : 0u;
#else
    return 0u;
#endif
}

static void UploadsWithoutFrames(LaiueGraphicsDeviceV2 *device)
{
    Stage("360 MiB replaced without a frame stays within the limits and the last upload wins");
    const LaiueGraphicsDiagnosticsV2 baseline = Diagnostics(device);
    const LaiueGraphicsHandle buffer = Buffer(device, LAIUE_GRAPHICS_BUFFER_USAGE_VERTEX,
                                              spillVertices, (uint32_t)sizeof(spillVertices));
    const LaiueGraphicsBufferUploadV1 upload = {.structSize = sizeof(upload),
                                                .buffer = buffer,
                                                .data = spillVertices,
                                                .sizeBytes = sizeof(spillVertices)};
    const uint64_t before = ProcessMemoryBytes();
    for (uint32_t i = 0u; i < UNDRAWN_UPLOAD_COUNT; ++i)
        Expect(device->uploadBuffer(device, &upload) != 0u, "uploads go on without frames");
    Expect(ProcessMemoryBytes() <= before + UNDRAWN_GROWTH_LIMIT_BYTES,
           "uploads replaced without a frame do not pile up");
    for (uint32_t i = 0u; i < SPILL_VERTEX_COUNT; ++i)
        spillVertices[i] = vertices[i % 3u];
    Expect(device->uploadBuffer(device, &upload) != 0u, "the last upload is accepted");
    const LaiueGraphicsDrawItemV2 item = Item(buffer, 0u, 0u, 0, 0.375f, -0.125f, 1.0f);
    Begin(device);
    Submit(device, &item);
    Capture(device, 1u);
    ColorAt(0.5625f, -0.0625f, UINT32_C(0xff0000ff), "the frame shows the last upload");
    device->destroyHandle(device, buffer);
    ExpectReclaimed(device, &baseline, "uploads without frames leave no pool range behind");
}

static void IdleFrames(LaiueGraphicsDeviceV2 *device)
{
    for (uint32_t i = 0u; i < BURST_IDLE_FRAMES; ++i)
    {
        Begin(device);
        Expect(device->endFrame(device) != 0u, "an idle frame ends");
    }
}

#if defined(_WIN32) && !LAIUE_GRAPHICS_TEST_D3D12
/* A frame of a window is drawn into the swap chain image, which cannot be read
 * after it is shown, and such an image may be BGRA. Red tells the two apart.
 * More frames than a chain has images and the renderer has slots. */
static void WindowedFrames(const LaiueGraphicsDeviceServiceV2 *service)
{
    Stage("a frame drawn into the swap chain reads back as RGBA");
    HWND window = CreateTestWindow();
    Expect(window != NULL, "the swap chain has a hidden HWND");
    LaiueGraphicsDeviceV2 *device = NULL;
    Expect(service->createDeviceWithContext(service->context, window, FRAME_WIDTH, FRAME_HEIGHT,
                                            LAIUE_GRAPHICS_TEST_VULKAN_BACKEND, &device) != 0u,
           "a device draws to the window");
    const LaiueGraphicsHandle buffer = Buffer(device, LAIUE_GRAPHICS_BUFFER_USAGE_VERTEX,
                                              spillVertices, (uint32_t)sizeof(spillVertices));
    const LaiueGraphicsDrawItemV2 item = Item(buffer, 0u, 0u, 0, 0.375f, -0.125f, 1.0f);
    for (uint32_t frame = 0u; frame < 12u; ++frame)
    {
        Begin(device);
        Submit(device, &item);
        Capture(device, 1u);
        ColorAt(0.5625f, -0.0625f, UINT32_C(0xff0000ff), "the swap chain image holds the frame");
    }
    device->destroyHandle(device, buffer);
    SwapChainRebuilds(service, device);
    service->destroyDevice(device);
    DestroyWindow(window);
}
#endif

static void InterfaceOverScene(LaiueGraphicsDeviceV2 *device)
{
    Stage("the interface covers the scene of its frame, and only where it lies");
    static const uint8_t atlas[1] = {255u};
    Expect(device->setUiFontAtlas(device, atlas, 1u, 1u) != 0u, "the interface atlas is accepted");
    for (uint32_t i = 0u; i < SPILL_VERTEX_COUNT; ++i)
        spillVertices[i] = vertices[i % 3u];
    const LaiueGraphicsHandle buffer = Buffer(device, LAIUE_GRAPHICS_BUFFER_USAGE_VERTEX,
                                              spillVertices, (uint32_t)sizeof(spillVertices));
    const LaiueGraphicsDrawItemV2 item = Item(buffer, 0u, 0u, 0, 0.375f, -0.125f, 1.0f);
    const LaiueGraphicsUiQuadV1 quad = {
        .rect = {0.0f, 0.0f, 72.0f, (float)FRAME_HEIGHT},
        .colorRGBA = UINT32_C(0xffff0000),
    };
    Begin(device);
    Submit(device, &item);
    Expect(device->submitUi(device, &quad, 1u) != 0u, "the interface is submitted");
    Capture(device, 2u);
    ColorAt(0.4375f, -0.1042f, UINT32_C(0xffff0000), "the interface covers the triangle");
    ColorAt(0.5625f, -0.0625f, UINT32_C(0xff0000ff), "the scene stays beside the interface");
    device->destroyHandle(device, buffer);
}

static void BurstMemoryReturns(LaiueGraphicsDeviceV2 *device)
{
    Stage("the upload arena of a burst goes back when frames stop using it");
    IdleFrames(device);
    const uint64_t rings = Diagnostics(device).uploadStagingBytes;
    Expect(rings != 0u && rings <= MOST_FRAME_SLOTS * UPLOAD_RING_BYTES,
           "an idle renderer holds its upload rings and nothing more");
    const LaiueGraphicsHandle buffer = Buffer(device, LAIUE_GRAPHICS_BUFFER_USAGE_VERTEX,
                                              spillVertices, (uint32_t)sizeof(spillVertices));
    Expect(Diagnostics(device).uploadStagingBytes == rings + UPLOAD_ARENA_BYTES,
           "a burst past the ring gets an arena");
    const LaiueGraphicsDrawItemV2 item = Item(buffer, 0u, 0u, 0, 0.375f, -0.125f, 1.0f);
    Begin(device);
    Submit(device, &item);
    Capture(device, 1u);
    ColorAt(0.5625f, -0.0625f, UINT32_C(0xff0000ff), "a burst in a new arena renders");
    device->destroyHandle(device, buffer);
    IdleFrames(device);
    Expect(Diagnostics(device).uploadStagingBytes == rings, "an idle arena goes back");
}

LAIUE_TEST_ENTRY(GraphicsGeometryTestEntryPoint)
{
    static wchar_t directory[LAIUE_PLATFORM_PATH_CAPACITY];
    static wchar_t modulePath[LAIUE_PLATFORM_PATH_CAPACITY];
    char firstOnly[8] = {0};
    const bool baseline = PlatformGetEnvironmentUtf8("LAIUE_GRAPHICS_FIRST_FRAME_ONLY", firstOnly,
                                                     sizeof(firstOnly)) != 0u &&
                          firstOnly[0] == '1';
    Expect(PlatformExecutableDirectory(directory, LAIUE_PLATFORM_PATH_CAPACITY) &&
               Join(modulePath, directory, RENDER_MODULE_NAME),
           "renderer module path resolves");
    LaiueModuleHostConfigV1 config;
    LaiueModuleHostConfigInitialize(&config);
    LaiueModuleDiagnostic diagnostic;
    LaiueModuleHost *host = LaiueModuleHostCreate(&config, &diagnostic);
    Expect(host != NULL, "module host creates");
    LaiueModuleBinaryV1 binary = {modulePath, 0u, NULL};
    Expect(LaiueModuleHostLoad(host, &binary, 1u, &diagnostic) == LAIUE_MODULE_OK,
           diagnostic.message);
    const LaiueGraphicsDeviceServiceV2 *service = LaiueModuleHostQueryService(
        host, LAIUE_GRAPHICS_DEVICE_SERVICE_NAME_V2, LAIUE_GRAPHICS_DEVICE_SERVICE_ABI_VERSION_2,
        LAIUE_GRAPHICS_DEVICE_SERVICE_V2_CONTEXT_SIZE, NULL, NULL);
    Expect(service != NULL && service->createDeviceWithContext != NULL,
           "graphics V2 service exists");
    void *window = NULL, *otherWindow = NULL;
#if defined(_WIN32) && LAIUE_GRAPHICS_TEST_D3D12
    window = CreateTestWindow();
    Expect(window != NULL, "native D3D12 capture has a real hidden HWND");
#endif
    const uint32_t backend = LAIUE_GRAPHICS_TEST_D3D12 ? LAIUE_GRAPHICS_BACKEND_D3D12
                                                       : LAIUE_GRAPHICS_TEST_VULKAN_BACKEND;
    LaiueGraphicsDeviceV2 *device = NULL;
    if (!service->createDeviceWithContext(service->context, window, FRAME_WIDTH, FRAME_HEIGHT,
                                          backend, &device))
    {
        Expect(device == NULL, "driver failure clears the device output");
        LaiueModuleHostDestroy(host);
#if defined(_WIN32) && LAIUE_GRAPHICS_TEST_D3D12
        DestroyWindow(window);
#endif
        Stage(LAIUE_GRAPHICS_TEST_REQUIRE_DRIVER ? "FAIL: required native driver unavailable"
                                                 : "SKIP: requested native driver unavailable");
        LaiueTestRuntimeExit(LAIUE_GRAPHICS_TEST_REQUIRE_DRIVER ? 1 : 125);
    }
    Expect(device->structSize >= LAIUE_GRAPHICS_DEVICE_V2_READBACK_SIZE &&
               device->readbackFrame != NULL && device->getDiagnostics != NULL &&
               device->setCamera != NULL &&
               (Diagnostics(device).flags & LAIUE_GRAPHICS_DIAGNOSTICS_READBACK_SUPPORTED) != 0u,
           "test backend supports real explicit capture");
    // Слой профиля телефона, который не загрузился, загрузчик пропускает молча, и
    // тест шёл бы на полном драйвере: выдаёт это только путь рисования.
    char phoneProfile[8] = {0};
    const bool renderPassExpected = PlatformGetEnvironmentUtf8("LAIUE_GRAPHICS_PHONE_PROFILE",
                                                               phoneProfile,
                                                               sizeof(phoneProfile)) != 0u &&
                                    phoneProfile[0] == '1';
    if (renderPassExpected || backend == LAIUE_GRAPHICS_BACKEND_VULKAN_CORE)
        Expect((Diagnostics(device).flags & LAIUE_GRAPHICS_DIAGNOSTICS_DYNAMIC_RENDERING) == 0u,
               "Vulkan 1.1 draws through render passes");
    InitializeVertices();
    const LaiueGraphicsHandle vb =
        Buffer(device, LAIUE_GRAPHICS_BUFFER_USAGE_VERTEX, vertices, sizeof(vertices));
    const LaiueGraphicsHandle ia =
        Buffer(device, LAIUE_GRAPHICS_BUFFER_USAGE_INDEX, indicesA, sizeof(indicesA));
    const LaiueGraphicsHandle ib =
        Buffer(device, LAIUE_GRAPHICS_BUFFER_USAGE_INDEX, indicesB, sizeof(indicesB));
    FirstIndexedFrame(device, vb, ia);
    if (!baseline)
    {
        Expect(device->structSize >= LAIUE_GRAPHICS_DEVICE_V2_INSTANCES_SIZE &&
                   device->getCapabilities != NULL && device->submitInstances != NULL &&
                   (device->getCapabilities(device) &
                    (LAIUE_GRAPHICS_CAP_NATIVE_INDICES | LAIUE_GRAPHICS_CAP_GENERIC_INSTANCES)) ==
                       (LAIUE_GRAPHICS_CAP_NATIVE_INDICES | LAIUE_GRAPHICS_CAP_GENERIC_INSTANCES),
               "provider advertises implemented native indices and generic GPU instances");
        const LaiueGraphicsDiagnosticsV2 firstStats = Diagnostics(device);
        const uint64_t nativeBytes = sizeof(vertices) + sizeof(indicesA) + sizeof(indicesB);
        /* Vulkan allocates each resource at storage-buffer alignment (up to
         * 256 bytes); D3D12 accounts the requested bytes directly. */
        Expect(firstStats.cpuShadowBytes == sizeof(indicesA) + sizeof(indicesB) &&
                   firstStats.uploadedBytes == nativeBytes &&
                   firstStats.resourceHandleCount == 3u &&
                   firstStats.geometryPoolUsedBytes >= nativeBytes &&
                   firstStats.geometryPoolUsedBytes <= UINT64_C(3) * 256u,
               "first indexed frame uploads only its original VB and two native IB resources");
        AlternatingRanges(device, vb, ia, ib);
#if LAIUE_GRAPHICS_TEST_D3D12
        MixedUploadAndInstances(device, ia);
#endif
        LargeRawIndices(device, vb);
        PartialIndexUpload(device, vb, ib);
        WholeVertexUpload(device);
        TexturedIndices(device, ia);
        QueuedTextureUploads(device, ia);
        InstancePixels(device, vb, ia);
        SkyColor(device);
        VerticalSync(device);
#if defined(_WIN32) && LAIUE_GRAPHICS_TEST_D3D12
        otherWindow = CreateTestWindow();
        Expect(otherWindow != NULL, "second device has its own HWND");
#endif
        LaiueGraphicsDeviceV2 *other = NULL;
        Expect(service->createDeviceWithContext(service->context, otherWindow, FRAME_WIDTH,
                                                FRAME_HEIGHT, backend, &other) != 0u,
               "independent device creates");
        InvalidGeometry(device, other, vb, ia);
        service->destroyDevice(other);
        LegacyTables(device, vb, ia);
        DestroyRecordedResources(device);
#if LAIUE_GRAPHICS_TEST_D3D12
        ReuseDescriptorSlots(device);
#endif
        OverflowRecordedRetirement(device);
        PendingUploadBurst(device);
        StagingSpill(device);
        UploadsWithoutFrames(device);
        BurstMemoryReturns(device);
        InterfaceOverScene(device);
#if defined(_WIN32) && LAIUE_GRAPHICS_TEST_D3D12
        SwapChainRebuilds(service, device);
#elif defined(_WIN32)
        WindowedFrames(service);
#endif
    }
    device->destroyHandle(device, ib);
    device->destroyHandle(device, ia);
    device->destroyHandle(device, vb);
    Expect(Diagnostics(device).cpuShadowBytes == 0u &&
               Diagnostics(device).resourceHandleCount == 0u,
           "every owned test resource is released");
    service->destroyDevice(device);
    LaiueModuleHostDestroy(host);
#if defined(_WIN32) && LAIUE_GRAPHICS_TEST_D3D12
    if (otherWindow != NULL)
        DestroyWindow(otherWindow);
    DestroyWindow(window);
#else
    (void)otherWindow;
#endif
    Stage(baseline ? "FIRST_FRAME_PASS" : "PASS");
    LAIUE_TEST_SUCCESS();
}
