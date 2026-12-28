#pragma once

/* Version 2 is a deliberately separate service name.  It keeps the V1
 * facade source-compatible while exposing a complete frame/device contract
 * with camera-relative draw origins.  All handles remain owned by the
 * provider instance and carry a device namespace, generation, and slot so a
 * handle from another device cannot accidentally validate. */

#include "graphics/graphics_api.h"

#include <stddef.h>
#include <stdint.h>

#define LAIUE_GRAPHICS_DEVICE_SERVICE_NAME_V2 "laiue.graphics.device.v2"
#define LAIUE_GRAPHICS_DEVICE_SERVICE_ABI_VERSION_2 2u
#define LAIUE_GRAPHICS_DEVICE_V2_ABI_VERSION 2u

typedef struct LaiueGraphicsDeviceV2 LaiueGraphicsDeviceV2;

typedef struct LaiueGraphicsDrawItemV2
{
    uint32_t structSize;
    uint32_t flags;
    LaiueGraphicsHandle pipeline;
    LaiueGraphicsHandle vertexBuffer;
    LaiueGraphicsHandle indexBuffer;
    uint32_t indexCount;
    uint32_t firstIndex;
    int32_t vertexOffset;
    float originRelative[3];
    float scale;
    /* Optional tail: old V2 clients may omit these fields.  When present,
     * the handles are validated against the same device namespace as the
     * pipeline and vertex/index buffers. */
    LaiueGraphicsHandle texture;
    LaiueGraphicsHandle sampler;
} LaiueGraphicsDrawItemV2;

#define LAIUE_GRAPHICS_DRAW_ITEM_V2_LEGACY_SIZE \
    ((uint32_t)offsetof(LaiueGraphicsDrawItemV2, texture))
#define LAIUE_GRAPHICS_DRAW_ITEM_V2_RESOURCE_SIZE \
    ((uint32_t)sizeof(LaiueGraphicsDrawItemV2))

/* Camera state is supplied in render-local coordinates. Providers never
 * receive the application's absolute origin, which keeps float precision
 * stable even when the simulation is many cells away from zero. */
typedef struct LaiueGraphicsCameraV2
{
    uint32_t structSize;
    uint32_t flags;
    float viewProjection[16];
} LaiueGraphicsCameraV2;

typedef uint32_t (*LaiueGraphicsV2CreateBufferFn)(
    LaiueGraphicsDeviceV2 *, const LaiueGraphicsBufferDescV1 *,
    LaiueGraphicsHandle *outBuffer);
typedef uint32_t (*LaiueGraphicsV2CreateTextureFn)(
    LaiueGraphicsDeviceV2 *, const LaiueGraphicsTextureDescV1 *,
    LaiueGraphicsHandle *outTexture);
typedef uint32_t (*LaiueGraphicsV2CreateSamplerFn)(
    LaiueGraphicsDeviceV2 *, const LaiueGraphicsSamplerDescV1 *,
    LaiueGraphicsHandle *outSampler);
typedef uint32_t (*LaiueGraphicsV2CreatePipelineFn)(
    LaiueGraphicsDeviceV2 *, const LaiueGraphicsPipelineDescV1 *,
    LaiueGraphicsHandle *outPipeline);
typedef uint32_t (*LaiueGraphicsV2CreateShaderFn)(
    LaiueGraphicsDeviceV2 *, const LaiueGraphicsShaderDescV1 *,
    LaiueGraphicsHandle *outShader);
typedef uint32_t (*LaiueGraphicsV2UploadBufferFn)(
    LaiueGraphicsDeviceV2 *, const LaiueGraphicsBufferUploadV1 *upload);
/* Same contract as LaiueGraphicsDestroyHandleFn. */
typedef void (*LaiueGraphicsV2DestroyHandleFn)(
    LaiueGraphicsDeviceV2 *, LaiueGraphicsHandle handle);
typedef uint32_t (*LaiueGraphicsV2BeginFrameFn)(
    LaiueGraphicsDeviceV2 *, uint32_t width, uint32_t height);
typedef uint32_t (*LaiueGraphicsV2SetCameraFn)(
    LaiueGraphicsDeviceV2 *, const LaiueGraphicsCameraV2 *camera);
typedef uint32_t (*LaiueGraphicsV2SubmitFn)(
    LaiueGraphicsDeviceV2 *, const LaiueGraphicsDrawItemV2 *, uint32_t itemCount);
typedef uint32_t (*LaiueGraphicsV2SubmitUiFn)(
    LaiueGraphicsDeviceV2 *, const LaiueGraphicsUiQuadV1 *, uint32_t quadCount);
typedef uint32_t (*LaiueGraphicsV2SetUiFontAtlasFn)(
    LaiueGraphicsDeviceV2 *, const uint8_t *, uint32_t width, uint32_t height);
typedef uint32_t (*LaiueGraphicsV2UploadTextureFn)(
    LaiueGraphicsDeviceV2 *, const LaiueGraphicsTextureUploadV1 *upload);
typedef uint32_t (*LaiueGraphicsV2EndFrameFn)(LaiueGraphicsDeviceV2 *);

// Diagnostics never wait for the GPU. FRAME_VALID describes the last successful endFrame;
// resize or the next beginFrame clears it. GPU timing can describe an older completed frame.
// Its backend index differs from the facade's one-based frameIndex. Unsupported timing has
// absent flags; it never becomes a fabricated zero-time sample.
#define LAIUE_GRAPHICS_DIAGNOSTICS_FRAME_VALID (1u << 0)
#define LAIUE_GRAPHICS_DIAGNOSTICS_GPU_TIMING_SUPPORTED (1u << 1)
#define LAIUE_GRAPHICS_DIAGNOSTICS_GPU_TIMING_VALID (1u << 2)
#define LAIUE_GRAPHICS_DIAGNOSTICS_READBACK_SUPPORTED (1u << 3)
#define LAIUE_GRAPHICS_DIAGNOSTICS_READBACK_REQUEST_REQUIRED (1u << 4)
// The device stopped for good, as after a driver reset, and every frame will
// fail. Destroy it and create a new one, as soon as the system allows it.
#define LAIUE_GRAPHICS_DIAGNOSTICS_DEVICE_LOST (1u << 5)
// The last frame went straight into a swap chain image. Without the flag a window
// costs an extra colour target and a copy of the screen in every frame.
#define LAIUE_GRAPHICS_DIAGNOSTICS_DRAWS_INTO_SWAPCHAIN (1u << 6)
// The last frame was drawn turned the way a rotated screen keeps its images, so
// the system has nothing left to rotate when it shows the frame.
#define LAIUE_GRAPHICS_DIAGNOSTICS_DRAWS_TURNED (1u << 7)
// The device draws with dynamic rendering. Without the flag a Vulkan device uses
// render passes, as every phone below Vulkan 1.3 does.
#define LAIUE_GRAPHICS_DIAGNOSTICS_DYNAMIC_RENDERING (1u << 8)
// For the last successful endFrame only. With PACING_VALID, SLOT_WAITED
// means reuse of the next recording slot required waiting for an earlier
// submission. PRESENT_DEFERRED means endFrame skipped Present this time.
// Neither bit measures elapsed time or confirms display of a frame.
#define LAIUE_GRAPHICS_DIAGNOSTICS_PACING_VALID (1u << 9)
#define LAIUE_GRAPHICS_DIAGNOSTICS_SLOT_WAITED (1u << 10)
#define LAIUE_GRAPHICS_DIAGNOSTICS_PRESENT_DEFERRED (1u << 11)

typedef struct LaiueGraphicsDiagnosticsV2
{
    uint32_t structSize;
    uint32_t flags;
    uint64_t frameIndex;
    uint64_t gpuFrameIndex;
    uint64_t gpuDurationNanoseconds;
    uint64_t drawCalls;
    uint64_t drawnQuads;
    uint64_t uploadedBytes;
    // Backend geometry pool, excluding textures, targets, driver and transient allocations.
    // This is not total VRAM.
    uint64_t geometryPoolUsedBytes;
    uint64_t geometryPoolCapacityBytes;
    // Requested bytes of live CPU buffer/shader copies in this facade only.
    // Excludes allocator overhead, the device object and backend memory.
    uint64_t cpuShadowBytes;
    uint32_t resourceHandleCount;
    uint32_t scenePasses;
    // Physical swap chain rebuilds since device creation. Changing the visible
    // rectangle within existing buffers does not increment this counter.
    uint32_t swapchainRebuilds;
    // Live upload rings and arenas of the backend. Blocks of a single burst are not counted.
    uint64_t uploadStagingBytes;
} LaiueGraphicsDiagnosticsV2;

// Explicit synchronous diagnostic capture. Caller owns pixels and its capacity;
// the provider retains neither. RGBA8 is tightly packed, top-down. flags/reserved must be zero.
// expectedFrameIndex=0 selects the latest valid frame; a nonzero mismatch fails before
// writing pixels. Success fills output fields. Failure sets writtenBytes/frameIndex to zero;
// a short buffer can still report required width/height/rowPitch. Capture is unavailable
// while recording, after resize or failed endFrame, and without READBACK_SUPPORTED.
typedef struct LaiueGraphicsFrameReadbackV2
{
    uint32_t structSize;
    uint32_t flags;
    uint64_t expectedFrameIndex;
    uint8_t *pixels;
    uint64_t capacityBytes;
    uint64_t frameIndex;
    uint64_t writtenBytes;
    uint32_t width;
    uint32_t height;
    uint32_t rowPitchBytes;
    uint32_t reserved;
} LaiueGraphicsFrameReadbackV2;

typedef uint32_t (*LaiueGraphicsV2GetDiagnosticsFn)(LaiueGraphicsDeviceV2 *,
                                                    LaiueGraphicsDiagnosticsV2 *outDiagnostics);
typedef uint32_t (*LaiueGraphicsV2ReadbackFrameFn)(LaiueGraphicsDeviceV2 *,
                                                   LaiueGraphicsFrameReadbackV2 *readback);
typedef uint32_t (*LaiueGraphicsV2RequestFrameReadbackFn)(LaiueGraphicsDeviceV2 *);

#define LAIUE_GRAPHICS_CAP_NATIVE_INDICES (1u << 0)
#define LAIUE_GRAPHICS_CAP_GENERIC_INSTANCES (1u << 1)
typedef uint32_t (*LaiueGraphicsV2GetCapabilitiesFn)(const LaiueGraphicsDeviceV2 *);
/* One generic mesh, material and index range, with many placements. A zero
 * count is a no-op.
 * Records are copied before return, never retained. Zero
 * item.scale selects one as in submit;
 * instance.scale keeps its literal
 * signed value. Unsupported features, invalid resources and
 * exhausted
 * frame budgets return zero. Check both the optional tail and capability. */
typedef uint32_t (*LaiueGraphicsV2SubmitInstancesFn)(LaiueGraphicsDeviceV2 *,
                                                     const LaiueGraphicsDrawItemV2 *,
                                                     const LaiueGraphicsInstanceV2 *,
                                                     uint32_t instanceCount);
/* The colour every frame is cleared to before the scene: the sky behind all
 * geometry. Linear RGB, each channel in [0, 1]. It takes effect from the next
 * beginFrame and stays until changed. A value outside the range or not finite
 * returns zero and keeps the previous colour. */
typedef uint32_t (*LaiueGraphicsV2SetClearColorFn)(LaiueGraphicsDeviceV2 *, const float rgb[3]);
/* Whether presenting waits for the display's refresh. On by default. When
 * off, Vulkan prefers IMMEDIATE. Windowed D3D12 can coalesce frames on the
 * window thread. Pump messages to submit the final frame on idle and destroy
 * the device on the rendering thread. Set LAIUE_D3D12_WINDOWED_MAILBOX=0
 * before device creation to opt out. The setter returns zero on failure. The getter
 * returns 1 when it is on and 0 when it is off or unknown. */
typedef uint32_t (*LaiueGraphicsV2SetVerticalSyncFn)(LaiueGraphicsDeviceV2 *, uint32_t enabled);
typedef uint32_t (*LaiueGraphicsV2GetVerticalSyncFn)(const LaiueGraphicsDeviceV2 *);
/* Moves presentation to another native window without recreating the device:
 * every buffer, texture, pipeline and handle stays valid. NULL releases the
 * current surface (Android takes it away when the activity pauses); frames are
 * skipped until a new one is set. Returns zero when the provider cannot change
 * surfaces (D3D12, offscreen) or rejects the new one. */
typedef uint32_t (*LaiueGraphicsV2SetNativeWindowFn)(LaiueGraphicsDeviceV2 *, void *nativeWindow,
                                                     int32_t width, int32_t height);

struct LaiueGraphicsDeviceV2
{
    uint32_t structSize;
    uint32_t abiVersion;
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
    /* Optional tail: 2D-only providers may omit camera control. */
    LaiueGraphicsV2SetCameraFn setCamera;
    LaiueGraphicsV2UploadTextureFn uploadTexture;
    // Optional tail: check structSize and the individual callback before reading these fields.
    // Older V2 providers remain valid.
    LaiueGraphicsV2GetDiagnosticsFn getDiagnostics;
    LaiueGraphicsV2ReadbackFrameFn readbackFrame;
    // Request before beginFrame. Required for providers that discard their presented buffer;
    // other capture providers may acknowledge the request without doing any work.
    LaiueGraphicsV2RequestFrameReadbackFn requestFrameReadback;
    LaiueGraphicsV2GetCapabilitiesFn getCapabilities;
    LaiueGraphicsV2SubmitInstancesFn submitInstances;
    LaiueGraphicsV2SetClearColorFn setClearColor;
    LaiueGraphicsV2SetVerticalSyncFn setVerticalSync;
    LaiueGraphicsV2GetVerticalSyncFn getVerticalSync;
    LaiueGraphicsV2SetNativeWindowFn setNativeWindow;
};

#define LAIUE_GRAPHICS_DEVICE_V2_DIAGNOSTICS_SIZE                                                  \
    ((uint32_t)(offsetof(LaiueGraphicsDeviceV2, getDiagnostics) +                                  \
                sizeof(LaiueGraphicsV2GetDiagnosticsFn)))
#define LAIUE_GRAPHICS_DEVICE_V2_READBACK_SIZE                                                     \
    ((uint32_t)(offsetof(LaiueGraphicsDeviceV2, readbackFrame) +                                   \
                sizeof(LaiueGraphicsV2ReadbackFrameFn)))

#define LAIUE_GRAPHICS_DEVICE_V2_READBACK_REQUEST_SIZE                                             \
    ((uint32_t)(offsetof(LaiueGraphicsDeviceV2, requestFrameReadback) +                            \
                sizeof(LaiueGraphicsV2RequestFrameReadbackFn)))

#define LAIUE_GRAPHICS_DEVICE_V2_CAPABILITIES_SIZE                                                 \
    ((uint32_t)(offsetof(LaiueGraphicsDeviceV2, getCapabilities) +                                 \
                sizeof(LaiueGraphicsV2GetCapabilitiesFn)))
#define LAIUE_GRAPHICS_DEVICE_V2_INSTANCES_SIZE                                                    \
    ((uint32_t)(offsetof(LaiueGraphicsDeviceV2, submitInstances) +                                 \
                sizeof(LaiueGraphicsV2SubmitInstancesFn)))
#define LAIUE_GRAPHICS_DEVICE_V2_CLEAR_COLOR_SIZE                                                  \
    ((uint32_t)(offsetof(LaiueGraphicsDeviceV2, setClearColor) +                                   \
                sizeof(LaiueGraphicsV2SetClearColorFn)))
#define LAIUE_GRAPHICS_DEVICE_V2_VERTICAL_SYNC_SIZE                                                \
    ((uint32_t)(offsetof(LaiueGraphicsDeviceV2, getVerticalSync) +                                 \
                sizeof(LaiueGraphicsV2GetVerticalSyncFn)))

#define LAIUE_GRAPHICS_DEVICE_V2_NATIVE_WINDOW_SIZE                                                \
    ((uint32_t)(offsetof(LaiueGraphicsDeviceV2, setNativeWindow) +                                 \
                sizeof(LaiueGraphicsV2SetNativeWindowFn)))
typedef uint32_t (*LaiueGraphicsDeviceV2CreateFn)(void *nativeWindow, int32_t width, int32_t height,
                                                  uint32_t backend,
                                                  LaiueGraphicsDeviceV2 **outDevice);
typedef uint32_t (*LaiueGraphicsDeviceV2CreateWithContextFn)(void *moduleContext,
                                                             void *nativeWindow, int32_t width,
                                                             int32_t height, uint32_t backend,
                                                             LaiueGraphicsDeviceV2 **outDevice);
typedef void (*LaiueGraphicsDeviceV2DestroyFn)(LaiueGraphicsDeviceV2 *device);
typedef uint32_t (*LaiueGraphicsDeviceV2GetBackendFn)(const LaiueGraphicsDeviceV2 *device);
typedef void (*LaiueGraphicsDeviceV2ResizeFn)(
    LaiueGraphicsDeviceV2 *device, int32_t width, int32_t height);

typedef struct LaiueGraphicsDeviceServiceV2
{
    uint32_t structSize;
    uint32_t abiVersion;
    LaiueGraphicsDeviceV2CreateFn createDevice;
    LaiueGraphicsDeviceV2DestroyFn destroyDevice;
    LaiueGraphicsDeviceV2GetBackendFn getBackend;
    LaiueGraphicsDeviceV2ResizeFn resize;
    uintptr_t reserved[8];
    LaiueGraphicsDeviceV2CreateWithContextFn createDeviceWithContext;
    void *context;
} LaiueGraphicsDeviceServiceV2;

#define LAIUE_GRAPHICS_DEVICE_SERVICE_V2_LEGACY_SIZE \
    ((uint32_t)offsetof(LaiueGraphicsDeviceServiceV2, createDeviceWithContext))
#define LAIUE_GRAPHICS_DEVICE_SERVICE_V2_CONTEXT_SIZE \
    ((uint32_t)(offsetof(LaiueGraphicsDeviceServiceV2, context) + sizeof(void *)))
