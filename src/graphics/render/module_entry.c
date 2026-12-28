#include "render/graphics_service.h"
#include "render/content_provider.h"
#include "render/chunk_geometry.h"
#include "render/renderer_internal.h"
#include "render/renderer_offscreen.h"
#include "graphics/graphics_device_service.h"

#include "content/content_service.h"
#include "mod/module_api.h"
#include "mod/module_service.h"
#include "platform/system.h"

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#ifndef LAIUE_RENDER_PROVIDER_ID
#define LAIUE_RENDER_PROVIDER_ID "laiue.graphics"
#endif
typedef struct LaiueGraphicsModuleState
{
    const LaiueModuleHostV1 *host;
    const LaiueContentServiceV1 *content;
    LaiueGraphicsDeviceServiceV1 deviceService;
    LaiueGraphicsDeviceServiceV2 deviceServiceV2;
} LaiueGraphicsModuleState;

/* Every buffer, texture, sampler, pipeline and shader of one device takes a
 * slot.  A world that keeps a buffer per cell and texture needs thousands;
 * the slot field of a handle has 16 bits. */
#define DEVICE_HANDLE_CAPACITY 4096u
_Static_assert(DEVICE_HANDLE_CAPACITY <= 0xFFFFu, "device slots must fit the handle slot field");

typedef struct DeviceIndexState
{
    RendererIndexBuffer *buffer;
    uint32_t minimum;
    uint32_t maximum;
    uint32_t firstIndex;
    uint32_t indexCount;
    uint32_t rangeMinimum;
    uint32_t rangeMaximum;
} DeviceIndexState;

typedef struct LaiueGraphicsDeviceState
{
    LaiueGraphicsDeviceV1 device;
    LaiueGraphicsDeviceV2 deviceV2;
    const LaiueModuleHostV1 *host;
    Renderer *renderer;
    uint32_t handleNamespace;
    uint32_t handleCount;
    uint32_t freeCount;
    uint64_t cpuShadowBytes;
    uint16_t generations[DEVICE_HANDLE_CAPACITY];
    uint16_t freeSlots[DEVICE_HANDLE_CAPACITY];
    uint64_t sizes[DEVICE_HANDLE_CAPACITY];
    uint32_t usageFlags[DEVICE_HANDLE_CAPACITY];
    LaiueGraphicsTextureDescV1 textures[DEVICE_HANDLE_CAPACITY];
    LaiueGraphicsSamplerDescV1 samplers[DEVICE_HANDLE_CAPACITY];
    LaiueGraphicsPipelineDescV1 pipelines[DEVICE_HANDLE_CAPACITY];
    uint32_t shaderRefCounts[DEVICE_HANDLE_CAPACITY];
    uint32_t shaderStages[DEVICE_HANDLE_CAPACITY];
    uint32_t vertexCounts[DEVICE_HANDLE_CAPACITY];
    void *storage[DEVICE_HANDLE_CAPACITY];
    void *backendResources[DEVICE_HANDLE_CAPACITY];
    RendererMesh *meshes[DEVICE_HANDLE_CAPACITY];
    uint8_t kinds[DEVICE_HANDLE_CAPACITY];
    /* destroyHandle came while the resource was in use; see
     * DeviceDestroyHandle. frameReleaseCount counts the textures and
     * samplers among them, released when the frame ends. */
    uint8_t releasePending[DEVICE_HANDLE_CAPACITY];
    uint32_t frameReleaseCount;
    uint32_t submittedItems;
    float viewProjection[16];
    /* Linear RGB the next frame is cleared to: the sky. */
    float clearColor[3];
    bool cameraSet;
    bool frameActive;
    bool lastFrameValid;
    bool readbackSupported;
    // Кадр окна рисуется прямо в образ цепочки и читается только по запросу.
    bool readbackNeedsRequest;
    uint64_t completedFrameIndex;
} LaiueGraphicsDeviceState;

enum
{
    DEVICE_HANDLE_BUFFER = 1u,
    DEVICE_HANDLE_TEXTURE = 2u,
    DEVICE_HANDLE_SAMPLER = 3u,
    DEVICE_HANDLE_PIPELINE = 4u,
    DEVICE_HANDLE_SHADER = 5u,
};

static volatile uint32_t g_nextHandleNamespace;

static uint32_t DeviceAllocateNamespace(void)
{
    uint32_t value = PlatformAtomicIncrementU32(&g_nextHandleNamespace);
    /* Namespace zero is reserved for an invalid handle. */
    if (value == 0u)
        value = PlatformAtomicIncrementU32(&g_nextHandleNamespace);
    return value;
}

static uint32_t DeviceHandleSlot(LaiueGraphicsHandle handle)
{
    return (uint32_t)(handle & UINT64_C(0xffff));
}

static uint32_t DeviceHandleGeneration(LaiueGraphicsHandle handle)
{
    return (uint32_t)((handle >> 16u) & UINT64_C(0xffff));
}

static uint32_t DeviceHandleNamespace(LaiueGraphicsHandle handle)
{
    return (uint32_t)(handle >> 32u);
}

static LaiueGraphicsDeviceState *DeviceState(LaiueGraphicsDeviceV1 *device)
{
    return device == NULL ? NULL : (LaiueGraphicsDeviceState *)device->context;
}

static uint32_t DeviceAllocateHandle(LaiueGraphicsDeviceState *state,
                                     uint8_t kind, uint64_t size,
                                     LaiueGraphicsHandle *outHandle)
{
    if (state == NULL || outHandle == NULL || kind == 0u ||
        state->handleCount == DEVICE_HANDLE_CAPACITY)
        return 0u;
    // Issued slots form a dense prefix of handleCount + freeCount entries.
    // Reuse a hole before extending it. Kind zero marks an unoccupied slot.
    const uint32_t index =
        state->freeCount != 0u ? state->freeSlots[--state->freeCount] : state->handleCount;
    ++state->handleCount;
    uint16_t generation = (uint16_t)(state->generations[index] + 1u);
    if (generation == 0u)
        generation = 1u;
    state->generations[index] = generation;
    state->sizes[index] = size;
    state->kinds[index] = kind;
    *outHandle = ((uint64_t)state->handleNamespace << 32u) | ((uint64_t)generation << 16u) |
                 (uint64_t)(index + 1u);
    return 1u;
}

static uint32_t DeviceHandleIsLive(const LaiueGraphicsDeviceState *state,
                                   LaiueGraphicsHandle handle, uint8_t expectedKind)
{
    const uint32_t index = DeviceHandleSlot(handle);
    const uint32_t generation = DeviceHandleGeneration(handle);
    return state != NULL && state->handleNamespace != 0u &&
                   DeviceHandleNamespace(handle) == state->handleNamespace && index != 0u &&
                   index <= DEVICE_HANDLE_CAPACITY && generation != 0u &&
                   state->kinds[index - 1u] != 0u && state->generations[index - 1u] == generation &&
                   (expectedKind == 0u || state->kinds[index - 1u] == expectedKind)
               ? 1u
               : 0u;
}

static uint32_t DeviceCreateBuffer(LaiueGraphicsDeviceV1 *,
                                   const LaiueGraphicsBufferDescV1 *,
                                   LaiueGraphicsHandle *);
static uint32_t DeviceCreateTexture(LaiueGraphicsDeviceV1 *,
                                    const LaiueGraphicsTextureDescV1 *,
                                    LaiueGraphicsHandle *);
static uint32_t DeviceCreateSampler(LaiueGraphicsDeviceV1 *,
                                    const LaiueGraphicsSamplerDescV1 *,
                                    LaiueGraphicsHandle *);
static uint32_t DeviceCreatePipeline(LaiueGraphicsDeviceV1 *,
                                     const LaiueGraphicsPipelineDescV1 *,
                                     LaiueGraphicsHandle *);
static uint32_t DeviceCreateShader(LaiueGraphicsDeviceV1 *,
                                   const LaiueGraphicsShaderDescV1 *,
                                   LaiueGraphicsHandle *);
static uint32_t DeviceCreateWithContext(void *, void *, int32_t, int32_t, uint32_t,
                                        LaiueGraphicsDeviceV1 **);
static uint32_t DeviceUploadBuffer(LaiueGraphicsDeviceV1 *,
                                   const LaiueGraphicsBufferUploadV1 *);
static uint32_t DeviceUploadTexture(LaiueGraphicsDeviceV1 *,
                                    const LaiueGraphicsTextureUploadV1 *);
static void DeviceDestroyHandle(LaiueGraphicsDeviceV1 *, LaiueGraphicsHandle);
static void DeviceReleaseSlot(LaiueGraphicsDeviceState *state, uint32_t index);
static uint32_t DeviceBeginFrame(LaiueGraphicsDeviceV1 *, uint32_t, uint32_t);
static uint32_t DeviceSubmit(LaiueGraphicsDeviceV1 *,
                             const LaiueGraphicsDrawItemV1 *, uint32_t);
static uint32_t DeviceSubmitUi(LaiueGraphicsDeviceV1 *,
                               const LaiueGraphicsUiQuadV1 *, uint32_t);
static uint32_t DeviceSetUiFontAtlas(LaiueGraphicsDeviceV1 *, const uint8_t *, uint32_t,
                                     uint32_t);
static uint32_t DeviceEndFrame(LaiueGraphicsDeviceV1 *);

static uint32_t DeviceV2Create(void *, int32_t, int32_t, uint32_t,
                               LaiueGraphicsDeviceV2 **);
static uint32_t DeviceV2CreateWithContext(void *, void *, int32_t, int32_t, uint32_t,
                                          LaiueGraphicsDeviceV2 **);
static void DeviceV2Destroy(LaiueGraphicsDeviceV2 *);
static uint32_t DeviceV2GetBackend(const LaiueGraphicsDeviceV2 *);
static void DeviceV2Resize(LaiueGraphicsDeviceV2 *, int32_t, int32_t);
static uint32_t DeviceV2CreateBuffer(LaiueGraphicsDeviceV2 *,
                                     const LaiueGraphicsBufferDescV1 *,
                                     LaiueGraphicsHandle *);
static uint32_t DeviceV2CreateTexture(LaiueGraphicsDeviceV2 *,
                                      const LaiueGraphicsTextureDescV1 *,
                                      LaiueGraphicsHandle *);
static uint32_t DeviceV2CreateSampler(LaiueGraphicsDeviceV2 *,
                                      const LaiueGraphicsSamplerDescV1 *,
                                      LaiueGraphicsHandle *);
static uint32_t DeviceV2CreatePipeline(LaiueGraphicsDeviceV2 *,
                                       const LaiueGraphicsPipelineDescV1 *,
                                       LaiueGraphicsHandle *);
static uint32_t DeviceV2CreateShader(LaiueGraphicsDeviceV2 *,
                                     const LaiueGraphicsShaderDescV1 *,
                                     LaiueGraphicsHandle *);
static uint32_t DeviceV2UploadBuffer(LaiueGraphicsDeviceV2 *,
                                     const LaiueGraphicsBufferUploadV1 *);
static uint32_t DeviceV2UploadTexture(LaiueGraphicsDeviceV2 *,
                                      const LaiueGraphicsTextureUploadV1 *);
static void DeviceV2DestroyHandle(LaiueGraphicsDeviceV2 *, LaiueGraphicsHandle);
static uint32_t DeviceV2BeginFrame(LaiueGraphicsDeviceV2 *, uint32_t, uint32_t);
static uint32_t DeviceV2SetCamera(LaiueGraphicsDeviceV2 *,
                                  const LaiueGraphicsCameraV2 *);
static uint32_t DeviceV2Submit(LaiueGraphicsDeviceV2 *,
                               const LaiueGraphicsDrawItemV2 *, uint32_t);
static uint32_t DeviceV2SubmitUi(LaiueGraphicsDeviceV2 *,
                                 const LaiueGraphicsUiQuadV1 *, uint32_t);
static uint32_t DeviceV2SetUiFontAtlas(LaiueGraphicsDeviceV2 *, const uint8_t *,
                                       uint32_t, uint32_t);
static uint32_t DeviceV2EndFrame(LaiueGraphicsDeviceV2 *);
static uint32_t DeviceV2GetDiagnostics(LaiueGraphicsDeviceV2 *, LaiueGraphicsDiagnosticsV2 *);
static uint32_t DeviceV2ReadbackFrame(LaiueGraphicsDeviceV2 *, LaiueGraphicsFrameReadbackV2 *);
static uint32_t DeviceV2RequestFrameReadback(LaiueGraphicsDeviceV2 *);
static uint32_t DeviceV2GetCapabilities(const LaiueGraphicsDeviceV2 *);
static uint32_t DeviceV2SubmitInstances(LaiueGraphicsDeviceV2 *, const LaiueGraphicsDrawItemV2 *,
                                        const LaiueGraphicsInstanceV2 *, uint32_t);
static uint32_t DeviceV2SetClearColor(LaiueGraphicsDeviceV2 *, const float[3]);
static uint32_t DeviceV2SetVerticalSync(LaiueGraphicsDeviceV2 *, uint32_t);
static uint32_t DeviceV2GetVerticalSync(const LaiueGraphicsDeviceV2 *);
static uint32_t DeviceV2SetNativeWindow(LaiueGraphicsDeviceV2 *, void *, int32_t, int32_t);

static void *DeviceAllocate(const LaiueGraphicsDeviceState *state, size_t size,
                            bool clear)
{
    if (state != NULL && state->host != NULL && state->host->allocate != NULL)
    {
        void *memory = state->host->allocate(state->host->context, size);
        if (memory != NULL && clear)
            memset(memory, 0, size);
        return memory;
    }
    return PlatformAllocate(size, clear);
}

static void DeviceFree(const LaiueGraphicsDeviceState *state, void *memory)
{
    if (memory == NULL)
        return;
    if (state != NULL && state->host != NULL && state->host->free != NULL)
        state->host->free(state->host->context, memory);
    else
        PlatformFree(memory);
}

static bool DeviceAllocateShadow(LaiueGraphicsDeviceState *state, uint32_t index, bool clear)
{
    const uint64_t size = state->sizes[index];
    if (size > UINT64_MAX - state->cpuShadowBytes)
        return false;
    state->storage[index] = DeviceAllocate(state, (size_t)size, clear);
    if (state->storage[index] == NULL)
        return false;
    state->cpuShadowBytes += size;
    return true;
}

static bool DeviceBufferIsGeneric(const LaiueGraphicsDeviceState *state,
                                  uint32_t index)
{
    return state != NULL && index < DEVICE_HANDLE_CAPACITY &&
           (state->usageFlags[index] & LAIUE_GRAPHICS_BUFFER_USAGE_VERTEX) != 0u &&
           (state->usageFlags[index] & LAIUE_GRAPHICS_BUFFER_USAGE_VERTEX_PULLING) == 0u;
}

static bool DeviceTextureExtentIsRepresentable(const LaiueGraphicsExtentV1 *extent)
{
    if (extent == NULL || extent->width == 0u || extent->height == 0u ||
        extent->depth == 0u)
        return false;
    const uint64_t area = (uint64_t)extent->width * (uint64_t)extent->height;
    return (uint64_t)extent->depth <= UINT64_MAX / area;
}

static bool DeviceTextureMipCountIsValid(const LaiueGraphicsExtentV1 *extent,
                                         uint32_t mipLevels)
{
    if (extent == NULL || mipLevels == 0u)
        return false;
    uint32_t largest = extent->width > extent->height ? extent->width : extent->height;
    uint32_t maximumLevels = 1u;
    while (largest > 1u)
    {
        largest >>= 1u;
        ++maximumLevels;
    }
    return mipLevels <= maximumLevels;
}

static bool DeviceTextureFormatIsSupported(const LaiueGraphicsTextureDescV1 *description)
{
    return description != NULL && description->format <= LAIUE_GRAPHICS_FORMAT_RGBA8_SRGB;
}

static bool DeviceSamplerIsValid(const LaiueGraphicsSamplerDescV1 *description)
{
    return description != NULL &&
           description->minFilter <= LAIUE_GRAPHICS_FILTER_LINEAR &&
           description->magFilter <= LAIUE_GRAPHICS_FILTER_LINEAR &&
           description->addressModeU <= LAIUE_GRAPHICS_ADDRESS_BORDER &&
           description->addressModeV <= LAIUE_GRAPHICS_ADDRESS_BORDER &&
           description->addressModeW <= LAIUE_GRAPHICS_ADDRESS_BORDER;
}

static bool DevicePipelineIsValid(const LaiueGraphicsPipelineDescV1 *description)
{
    return description != NULL && description->topology <= LAIUE_GRAPHICS_TOPOLOGY_POINTS;
}

static bool DevicePipelineHandlesAreLive(const LaiueGraphicsDeviceState *state,
                                         const LaiueGraphicsPipelineDescV1 *description)
{
    if (state == NULL || !DevicePipelineIsValid(description))
        return false;
    if (description->vertexShader != 0u)
    {
        if (!DeviceHandleIsLive(state, description->vertexShader, DEVICE_HANDLE_SHADER) ||
            state->shaderStages[DeviceHandleSlot(description->vertexShader) - 1u] !=
                LAIUE_GRAPHICS_SHADER_STAGE_VERTEX)
            return false;
    }
    if (description->fragmentShader != 0u)
    {
        if (!DeviceHandleIsLive(state, description->fragmentShader, DEVICE_HANDLE_SHADER) ||
            state->shaderStages[DeviceHandleSlot(description->fragmentShader) - 1u] !=
                LAIUE_GRAPHICS_SHADER_STAGE_FRAGMENT)
            return false;
    }
    return true;
}

static bool DeviceOptionalBindingsAreLive(const LaiueGraphicsDeviceState *state,
                                          LaiueGraphicsHandle texture,
                                          LaiueGraphicsHandle sampler)
{
    return state != NULL &&
           (texture == 0u || DeviceHandleIsLive(state, texture, DEVICE_HANDLE_TEXTURE)) &&
           (sampler == 0u || DeviceHandleIsLive(state, sampler, DEVICE_HANDLE_SAMPLER));
}

static bool DeviceFloatIsFinite(const float *value)
{
    // Inspect caller bytes before a floating load: fast FP may assume a
    // by-value float is finite and fold even a memcpy-based bit check.
    uint32_t bits;
    memcpy(&bits, value, sizeof(bits));
    return (bits & UINT32_C(0x7f800000)) != UINT32_C(0x7f800000);
}

static bool DeviceInstanceValid(const LaiueGraphicsInstanceV2 *instance)
{
    // Test two float exponents per word. Adding one exponent unit sets
    // the sign bit only for NaN/Inf and cannot carry into the next lane.
    uint64_t words[4];
    memcpy(words, instance, sizeof(words));
    const uint64_t exponents = UINT64_C(0x7f8000007f800000);
    const uint64_t unit = UINT64_C(0x0080000000800000);
    const uint64_t signs = UINT64_C(0x8000000080000000);
    const uint64_t transform = ((words[0] & exponents) + unit) | ((words[1] & exponents) + unit);
    if ((transform & signs) != 0u)
        return false;
    if ((words[2] | words[3]) == 0u)
        return true; // The zero quaternion is the identity.
    const uint64_t rotation = ((words[2] & exponents) + unit) | ((words[3] & exponents) + unit);
    if ((rotation & signs) != 0u)
        return false;
    double lengthSquared = 0.0;
    for (uint32_t component = 0u; component < 4u; ++component)
    {
        const double value = instance->rotation[component];
        lengthSquared += value * value;
    }
    return lengthSquared == 0.0 || (lengthSquared >= 0.99999 && lengthSquared <= 1.00001);
}

static void DeviceIndexBounds(const uint32_t *indices, uint32_t first, uint32_t count,
                              uint32_t *minimum, uint32_t *maximum)
{
    *minimum = UINT32_MAX;
    *maximum = 0u;
    for (uint32_t item = 0u; item < count; ++item)
    {
        uint32_t value;
        memcpy(&value, (const uint8_t *)indices + (size_t)(first + item) * sizeof(value),
               sizeof(value));
        if (value < *minimum)
            *minimum = value;
        if (value > *maximum)
            *maximum = value;
    }
}

static bool DeviceIndexRangeIsValid(LaiueGraphicsDeviceState *state, uint32_t slot, uint32_t first,
                                    uint32_t count, int32_t vertexOffset, uint32_t vertexCount)
{
    DeviceIndexState *index = (DeviceIndexState *)state->backendResources[slot];
    if (index == NULL || index->buffer == NULL || count == 0u || count % 3u != 0u)
        return false;
    uint32_t minimum = index->minimum;
    uint32_t maximum = index->maximum;
    if ((int64_t)minimum + vertexOffset < 0 || (int64_t)maximum + vertexOffset >= vertexCount)
    {
        if (index->firstIndex != first || index->indexCount != count)
        {
            DeviceIndexBounds((const uint32_t *)state->storage[slot], first, count,
                              &index->rangeMinimum, &index->rangeMaximum);
            index->firstIndex = first;
            index->indexCount = count;
        }
        minimum = index->rangeMinimum;
        maximum = index->rangeMaximum;
    }
    return (int64_t)minimum + vertexOffset >= 0 && (int64_t)maximum + vertexOffset < vertexCount;
}

static uint32_t DeviceCreateInternal(const LaiueModuleHostV1 *host,
                                     void *nativeWindow, int32_t width, int32_t height,
                                     uint32_t backend, LaiueGraphicsDeviceV1 **outDevice)
{
    if (outDevice == NULL)
        return 0u;
    *outDevice = NULL;
    LaiueGraphicsDeviceState *state =
        (LaiueGraphicsDeviceState *)(host != NULL && host->allocate != NULL
                                         ? host->allocate(host->context, sizeof(*state))
                                         : PlatformAllocate(sizeof(*state), true));
    if (state == NULL)
        return 0u;
    memset(state, 0, sizeof(*state));
    state->host = host;
    state->clearColor[0] = 0.035f;
    state->clearColor[1] = 0.055f;
    state->clearColor[2] = 0.09f;
    state->handleNamespace = DeviceAllocateNamespace();
    if (state->handleNamespace == 0u)
    {
        DeviceFree(state, state);
        return 0u;
    }
    Renderer *renderer = RendererCreateWithBackend(
        nativeWindow, width, height, (RendererBackendKind)backend);
    if (renderer == NULL)
    {
        DeviceFree(state, state);
        return 0u;
    }
    /* Device submissions use the same backend-owned mesh/pipeline path as
     * voxel_render.  Preparing it once here makes the device contract real:
     * a successful draw reaches D3D12/Vulkan command recording. */
    if (!RendererPrepareWorld(renderer))
    {
        RendererDestroy(renderer);
        DeviceFree(state, state);
        return 0u;
    }
    state->renderer = renderer;
    state->readbackSupported = RendererCanCaptureFrame(renderer);
    state->readbackNeedsRequest = nativeWindow != NULL;
    state->device.structSize = sizeof(state->device);
    state->device.abiVersion = LAIUE_GRAPHICS_ABI_VERSION_1;
    state->device.context = state;
    state->device.createBuffer = DeviceCreateBuffer;
    state->device.createTexture = DeviceCreateTexture;
    state->device.createSampler = DeviceCreateSampler;
    state->device.createPipeline = DeviceCreatePipeline;
    state->device.uploadBuffer = DeviceUploadBuffer;
    state->device.uploadTexture = DeviceUploadTexture;
    state->device.destroyHandle = DeviceDestroyHandle;
    state->device.beginFrame = DeviceBeginFrame;
    state->device.submit = DeviceSubmit;
    state->device.endFrame = DeviceEndFrame;
    state->device.createShader = DeviceCreateShader;
    state->device.submitUi = DeviceSubmitUi;
    state->device.setUiFontAtlas = DeviceSetUiFontAtlas;
    state->deviceV2.structSize = sizeof(state->deviceV2);
    state->deviceV2.abiVersion = LAIUE_GRAPHICS_DEVICE_V2_ABI_VERSION;
    state->deviceV2.context = state;
    state->deviceV2.createBuffer = DeviceV2CreateBuffer;
    state->deviceV2.createTexture = DeviceV2CreateTexture;
    state->deviceV2.createSampler = DeviceV2CreateSampler;
    state->deviceV2.createPipeline = DeviceV2CreatePipeline;
    state->deviceV2.uploadBuffer = DeviceV2UploadBuffer;
    state->deviceV2.uploadTexture = DeviceV2UploadTexture;
    state->deviceV2.destroyHandle = DeviceV2DestroyHandle;
    state->deviceV2.beginFrame = DeviceV2BeginFrame;
    state->deviceV2.submit = DeviceV2Submit;
    state->deviceV2.endFrame = DeviceV2EndFrame;
    state->deviceV2.createShader = DeviceV2CreateShader;
    state->deviceV2.submitUi = DeviceV2SubmitUi;
    state->deviceV2.setUiFontAtlas = DeviceV2SetUiFontAtlas;
    state->deviceV2.setCamera = DeviceV2SetCamera;
    state->deviceV2.getDiagnostics = DeviceV2GetDiagnostics;
    state->deviceV2.readbackFrame = DeviceV2ReadbackFrame;
    state->deviceV2.requestFrameReadback = DeviceV2RequestFrameReadback;
    state->deviceV2.getCapabilities = DeviceV2GetCapabilities;
    state->deviceV2.submitInstances = DeviceV2SubmitInstances;
    state->deviceV2.setClearColor = DeviceV2SetClearColor;
    state->deviceV2.setVerticalSync = DeviceV2SetVerticalSync;
    state->deviceV2.getVerticalSync = DeviceV2GetVerticalSync;
    state->deviceV2.setNativeWindow = DeviceV2SetNativeWindow;
    *outDevice = &state->device;
    return 1u;
}

static uint32_t DeviceCreate(void *nativeWindow, int32_t width, int32_t height,
                             uint32_t backend, LaiueGraphicsDeviceV1 **outDevice)
{
    return DeviceCreateInternal(NULL, nativeWindow, width, height, backend, outDevice);
}

static uint32_t DeviceCreateWithContext(void *moduleContext, void *nativeWindow,
                                        int32_t width, int32_t height, uint32_t backend,
                                        LaiueGraphicsDeviceV1 **outDevice)
{
    const LaiueGraphicsModuleState *module =
        (const LaiueGraphicsModuleState *)moduleContext;
    if (module == NULL || module->host == NULL || module->host->allocate == NULL ||
        module->host->free == NULL)
        return 0u;
    return DeviceCreateInternal(module->host, nativeWindow, width, height, backend,
                                outDevice);
}

static void DeviceDestroy(LaiueGraphicsDeviceV1 *device)
{
    if (device == NULL)
        return;
    LaiueGraphicsDeviceState *state =
        (LaiueGraphicsDeviceState *)device->context;
    if (state == NULL)
        return;
    const uint32_t issued = state->handleCount + state->freeCount;
    for (uint32_t index = 0u; index < issued; ++index)
    {
        if (state->meshes[index] != NULL)
            RendererDestroyMesh(state->renderer, state->meshes[index]);
        if (state->backendResources[index] != NULL &&
            state->kinds[index] == DEVICE_HANDLE_TEXTURE)
            RendererDestroyTexture(state->renderer,
                                   (RendererTexture *)state->backendResources[index]);
        else if (state->backendResources[index] != NULL &&
                 state->kinds[index] == DEVICE_HANDLE_SAMPLER)
            RendererDestroySampler(state->renderer,
                                   (RendererSampler *)state->backendResources[index]);
        else if (state->backendResources[index] != NULL &&
                 state->kinds[index] == DEVICE_HANDLE_BUFFER &&
                 (state->usageFlags[index] & LAIUE_GRAPHICS_BUFFER_USAGE_INDEX) != 0u)
        {
            DeviceIndexState *indices = (DeviceIndexState *)state->backendResources[index];
            RendererDestroyIndexBuffer(state->renderer, indices->buffer);
            DeviceFree(state, indices);
        }
        state->backendResources[index] = NULL;
        DeviceFree(state, state->storage[index]);
    }
    RendererDestroy(state->renderer);
    DeviceFree(state, state);
}

static uint32_t DeviceGetBackend(const LaiueGraphicsDeviceV1 *device)
{
    if (device == NULL || device->context == NULL)
        return LAIUE_GRAPHICS_BACKEND_AUTO;
    const LaiueGraphicsDeviceState *state =
        (const LaiueGraphicsDeviceState *)device->context;
    return (uint32_t)RendererGetBackend(state->renderer);
}

static void DeviceResize(LaiueGraphicsDeviceV1 *device, int32_t width, int32_t height)
{
    LaiueGraphicsDeviceState *state = DeviceState(device);
    if (state == NULL)
        return;
    state->lastFrameValid = false;
    RendererResize(state->renderer, width, height);
}

static uint32_t DeviceCreateBuffer(LaiueGraphicsDeviceV1 *device,
                                   const LaiueGraphicsBufferDescV1 *description,
                                   LaiueGraphicsHandle *outBuffer)
{
    LaiueGraphicsDeviceState *state = DeviceState(device);
    if (outBuffer == NULL)
        return 0u;
    *outBuffer = 0u;
    if (state == NULL || description == NULL || description->structSize < sizeof(*description) ||
        description->sizeBytes == 0u || description->sizeBytes > SIZE_MAX)
        return 0u;
    const uint32_t geometryFlags =
        description->usageFlags &
        (LAIUE_GRAPHICS_BUFFER_USAGE_VERTEX | LAIUE_GRAPHICS_BUFFER_USAGE_INDEX |
         LAIUE_GRAPHICS_BUFFER_USAGE_VERTEX_PULLING);
    if (geometryFlags != 0u && description->sizeBytes > UINT32_MAX)
        return 0u;
    if ((geometryFlags & LAIUE_GRAPHICS_BUFFER_USAGE_INDEX) != 0u &&
        (geometryFlags != LAIUE_GRAPHICS_BUFFER_USAGE_INDEX ||
         description->sizeBytes % sizeof(uint32_t) != 0u))
        return 0u;
    if ((geometryFlags & LAIUE_GRAPHICS_BUFFER_USAGE_VERTEX_PULLING) != 0u)
    {
        if (description->sizeBytes % sizeof(ChunkQuad) != 0u)
            return 0u;
    }
    else if ((geometryFlags & LAIUE_GRAPHICS_BUFFER_USAGE_VERTEX) != 0u &&
             description->sizeBytes % sizeof(LaiueGraphicsVertexV2) != 0u)
        return 0u;
    if (!DeviceAllocateHandle(state, DEVICE_HANDLE_BUFFER, description->sizeBytes,
                              outBuffer))
        return 0u;
    const uint32_t index = DeviceHandleSlot(*outBuffer) - 1u;
    state->usageFlags[index] = description->usageFlags;
    /* Vertices are uploaded whole and stay only in the GPU. Indices keep a copy:
     * a draw validates its range against them. */
    const bool indices = (description->usageFlags & LAIUE_GRAPHICS_BUFFER_USAGE_INDEX) != 0u;
    const bool copied = indices || geometryFlags == 0u;
    const bool ready = !copied || DeviceAllocateShadow(state, index, true);
    if (indices && ready)
        state->backendResources[index] = DeviceAllocate(state, sizeof(DeviceIndexState), true);
    if (!ready || (indices && state->backendResources[index] == NULL))
    {
        DeviceReleaseSlot(state, index);
        *outBuffer = 0u;
        return 0u;
    }
    return 1u;
}

static uint32_t DeviceCreateTexture(LaiueGraphicsDeviceV1 *device,
                                    const LaiueGraphicsTextureDescV1 *description,
                                    LaiueGraphicsHandle *outTexture)
{
    LaiueGraphicsDeviceState *state = DeviceState(device);
    if (outTexture == NULL)
        return 0u;
    *outTexture = 0u;
    if (state == NULL || description == NULL ||
        description->structSize < sizeof(*description) ||
        !DeviceTextureMipCountIsValid(&description->extent, description->mipLevels) ||
        description->extent.depth != 1u || !DeviceTextureFormatIsSupported(description) ||
        !DeviceTextureExtentIsRepresentable(&description->extent))
        return 0u;
    if (!DeviceAllocateHandle(state, DEVICE_HANDLE_TEXTURE, 0u, outTexture))
        return 0u;
    const uint32_t index = DeviceHandleSlot(*outTexture) - 1u;
    RendererTexture *backendTexture = RendererCreateTexture(
        state->renderer, description->extent.width, description->extent.height,
        description->mipLevels, description->format);
    if (backendTexture == NULL)
    {
        // An unpublished slot has no recorded draws and must not wait for endFrame.
        DeviceReleaseSlot(state, index);
        *outTexture = 0u;
        return 0u;
    }
    state->textures[index] = *description;
    state->textures[index].structSize = sizeof(state->textures[index]);
    state->backendResources[index] = backendTexture;
    return 1u;
}

static uint32_t DeviceCreateSampler(LaiueGraphicsDeviceV1 *device,
                                    const LaiueGraphicsSamplerDescV1 *description,
                                    LaiueGraphicsHandle *outSampler)
{
    LaiueGraphicsDeviceState *state = DeviceState(device);
    if (outSampler == NULL)
        return 0u;
    *outSampler = 0u;
    if (state == NULL || description == NULL ||
        description->structSize < sizeof(*description) || !DeviceSamplerIsValid(description))
        return 0u;
    if (!DeviceAllocateHandle(state, DEVICE_HANDLE_SAMPLER, 0u, outSampler))
        return 0u;
    const uint32_t index = DeviceHandleSlot(*outSampler) - 1u;
    RendererSampler *backendSampler = RendererCreateSampler(
        state->renderer, description->minFilter, description->magFilter,
        description->addressModeU, description->addressModeV, description->addressModeW);
    if (backendSampler == NULL)
    {
        DeviceReleaseSlot(state, index);
        *outSampler = 0u;
        return 0u;
    }
    state->samplers[index] = *description;
    state->samplers[index].structSize = sizeof(state->samplers[index]);
    state->backendResources[index] = backendSampler;
    return 1u;
}

static uint32_t DeviceCreatePipeline(LaiueGraphicsDeviceV1 *device,
                                     const LaiueGraphicsPipelineDescV1 *description,
                                     LaiueGraphicsHandle *outPipeline)
{
    LaiueGraphicsDeviceState *state = DeviceState(device);
    if (outPipeline == NULL)
        return 0u;
    *outPipeline = 0u;
    if (state == NULL || description == NULL ||
        description->structSize < sizeof(*description) || !DevicePipelineIsValid(description))
        return 0u;
    if (!DevicePipelineHandlesAreLive(state, description))
        return 0u;
    if (!DeviceAllocateHandle(state, DEVICE_HANDLE_PIPELINE, 0u, outPipeline))
        return 0u;
    const uint32_t index = DeviceHandleSlot(*outPipeline) - 1u;
    state->pipelines[index] = *description;
    state->pipelines[index].structSize = sizeof(state->pipelines[index]);
    if (description->vertexShader != 0u)
        ++state->shaderRefCounts[DeviceHandleSlot(description->vertexShader) - 1u];
    if (description->fragmentShader != 0u)
        ++state->shaderRefCounts[DeviceHandleSlot(description->fragmentShader) - 1u];
    return 1u;
}

static uint32_t DeviceCreateShader(LaiueGraphicsDeviceV1 *device,
                                   const LaiueGraphicsShaderDescV1 *description,
                                   LaiueGraphicsHandle *outShader)
{
    LaiueGraphicsDeviceState *state = DeviceState(device);
    if (outShader == NULL)
        return 0u;
    *outShader = 0u;
    if (state == NULL || description == NULL ||
        description->structSize < sizeof(*description) ||
        description->stage == 0u || description->stage > LAIUE_GRAPHICS_SHADER_STAGE_COMPUTE ||
        description->code == NULL ||
        description->codeSizeBytes == 0u || description->codeSizeBytes > (uint64_t)SIZE_MAX)
        return 0u;
    if (!DeviceAllocateHandle(state, DEVICE_HANDLE_SHADER, description->codeSizeBytes,
                              outShader))
        return 0u;
    const uint32_t index = DeviceHandleSlot(*outShader) - 1u;
    if (!DeviceAllocateShadow(state, index, false))
    {
        DeviceReleaseSlot(state, index);
        *outShader = 0u;
        return 0u;
    }
    memcpy(state->storage[index], description->code, (size_t)description->codeSizeBytes);
    state->shaderStages[index] = description->stage;
    return 1u;
}

static uint32_t DeviceUploadBuffer(LaiueGraphicsDeviceV1 *device,
                                   const LaiueGraphicsBufferUploadV1 *upload)
{
    LaiueGraphicsDeviceState *state = DeviceState(device);
    if (state == NULL || upload == NULL || upload->structSize < sizeof(*upload) ||
        !DeviceHandleIsLive(state, upload->buffer, DEVICE_HANDLE_BUFFER) ||
        upload->data == NULL || upload->sizeBytes == 0u ||
        upload->sizeBytes > (uint64_t)SIZE_MAX ||
        upload->offsetBytes > UINT64_MAX - upload->sizeBytes)
        return 0u;
    const uint32_t index = DeviceHandleSlot(upload->buffer) - 1u;
    if (upload->offsetBytes > state->sizes[index] ||
        upload->sizeBytes > state->sizes[index] - upload->offsetBytes)
        return 0u;
    const uint32_t geometryFlags =
        state->usageFlags[index] &
        (LAIUE_GRAPHICS_BUFFER_USAGE_VERTEX | LAIUE_GRAPHICS_BUFFER_USAGE_INDEX |
         LAIUE_GRAPHICS_BUFFER_USAGE_VERTEX_PULLING);
    if (geometryFlags == 0u)
    {
        memcpy((uint8_t *)state->storage[index] + (size_t)upload->offsetBytes, upload->data,
               (size_t)upload->sizeBytes);
        return 1u;
    }
    /* Uploads are prepared before command recording. Replacement is published
     * only after
     * backend allocation/staging succeeds, including partial edits. */
    if (state->frameActive)
        return 0u;
    void *temporary = NULL;
    const void *data = upload->data;
    if (upload->offsetBytes != 0u || upload->sizeBytes != state->sizes[index])
    {
        if (state->storage[index] == NULL)
            return 0u;
        temporary = DeviceAllocate(state, (size_t)state->sizes[index], false);
        if (temporary == NULL)
            return 0u;
        memcpy(temporary, state->storage[index], (size_t)state->sizes[index]);
        memcpy((uint8_t *)temporary + (size_t)upload->offsetBytes, upload->data,
               (size_t)upload->sizeBytes);
        data = temporary;
    }
    RendererMesh *mesh = NULL;
    RendererIndexBuffer *indexBuffer = NULL;
    uint32_t vertexCount = 0u;
    if ((geometryFlags & LAIUE_GRAPHICS_BUFFER_USAGE_INDEX) != 0u)
        indexBuffer = RendererCreateIndexBuffer(state->renderer, (const uint32_t *)data,
                                                (uint32_t)(state->sizes[index] / sizeof(uint32_t)));
    else if ((geometryFlags & LAIUE_GRAPHICS_BUFFER_USAGE_VERTEX_PULLING) != 0u)
        mesh = RendererCreateMesh(state->renderer, (const ChunkQuad *)data,
                                  (uint32_t)(state->sizes[index] / sizeof(ChunkQuad)));
    else
    {
        vertexCount = (uint32_t)(state->sizes[index] / sizeof(LaiueGraphicsVertexV2));
        mesh = RendererCreateGenericMesh(state->renderer, (const RendererGenericVertex *)data,
                                         vertexCount);
    }
    if (mesh == NULL && indexBuffer == NULL)
    {
        DeviceFree(state, temporary);
        return 0u;
    }
    if (indexBuffer != NULL)
    {
        DeviceIndexState *indices = (DeviceIndexState *)state->backendResources[index];
        RendererIndexBuffer *previous = indices->buffer;
        indices->buffer = indexBuffer;
        DeviceIndexBounds((const uint32_t *)data, 0u,
                          (uint32_t)(state->sizes[index] / sizeof(uint32_t)), &indices->minimum,
                          &indices->maximum);
        indices->indexCount = 0u;
        RendererDestroyIndexBuffer(state->renderer, previous);
    }
    else
    {
        RendererMesh *previous = state->meshes[index];
        state->meshes[index] = mesh;
        state->vertexCounts[index] = vertexCount;
        RendererDestroyMesh(state->renderer, previous);
    }
    if (state->storage[index] != NULL)
        memcpy(state->storage[index], data, (size_t)state->sizes[index]);
    DeviceFree(state, temporary);
    return 1u;
}

static uint32_t DeviceUploadTexture(LaiueGraphicsDeviceV1 *device,
                                    const LaiueGraphicsTextureUploadV1 *upload)
{
    LaiueGraphicsDeviceState *state = DeviceState(device);
    if (state == NULL || upload == NULL || upload->structSize < sizeof(*upload) ||
        !DeviceHandleIsLive(state, upload->texture, DEVICE_HANDLE_TEXTURE) ||
        upload->data == NULL || upload->sizeBytes > (uint64_t)SIZE_MAX)
        return 0u;

    const uint32_t index = DeviceHandleSlot(upload->texture) - 1u;
    const LaiueGraphicsTextureDescV1 *description = &state->textures[index];
    if (upload->mipLevel >= description->mipLevels)
        return 0u;
    const uint32_t shiftedWidth = description->extent.width >> upload->mipLevel;
    const uint32_t shiftedHeight = description->extent.height >> upload->mipLevel;
    const uint32_t mipWidth = shiftedWidth == 0u ? 1u : shiftedWidth;
    const uint32_t mipHeight = shiftedHeight == 0u ? 1u : shiftedHeight;
    const uint64_t tightRowPitch = (uint64_t)mipWidth * 4u;
    const uint64_t rowPitch = upload->rowPitchBytes == 0u
                                  ? tightRowPitch
                                  : (uint64_t)upload->rowPitchBytes;
    if (rowPitch != tightRowPitch ||
        (uint64_t)mipHeight > UINT64_MAX / rowPitch ||
        upload->sizeBytes != rowPitch * mipHeight ||
        state->backendResources[index] == NULL)
        return 0u;
    return RendererUploadTextureMip(
               state->renderer, (RendererTexture *)state->backendResources[index],
               upload->mipLevel, upload->data, upload->sizeBytes, (uint32_t)rowPitch)
               ? 1u
               : 0u;
}

/* Draws recorded in the current frame may reference these through their
 * descriptors. */
static bool DeviceKindIsFrameBound(uint8_t kind)
{
    return kind == DEVICE_HANDLE_TEXTURE || kind == DEVICE_HANDLE_SAMPLER;
}

/* Drops one pipeline's hold on a shader. A shader whose destroy waited for
 * its last pipeline goes with it. */
static void DeviceReleaseShaderReference(LaiueGraphicsDeviceState *state,
                                         LaiueGraphicsHandle shader)
{
    if (shader == 0u || !DeviceHandleIsLive(state, shader, DEVICE_HANDLE_SHADER))
        return;
    const uint32_t index = DeviceHandleSlot(shader) - 1u;
    if (state->shaderRefCounts[index] != 0u)
        --state->shaderRefCounts[index];
    if (state->shaderRefCounts[index] == 0u && state->releasePending[index] != 0u)
        DeviceReleaseSlot(state, index);
}

static void DeviceDestroyHandle(LaiueGraphicsDeviceV1 *device,
                                LaiueGraphicsHandle handle)
{
    LaiueGraphicsDeviceState *state = DeviceState(device);
    if (state == NULL || !DeviceHandleIsLive(state, handle, 0u))
        return;
    const uint32_t index = DeviceHandleSlot(handle) - 1u;
    const uint8_t kind = state->kinds[index];
    /* The void destroy ABI cannot report a deferral, so a resource still in
     * use stays live and is released as soon as it is free. Draws of the
     * current frame may reference a texture's or a sampler's descriptors:
     * those wait for the end of the frame. A shader waits for the last
     * pipeline built from it, so no pipeline is left with a dangling handle. */
    const bool frameResource = state->frameActive && DeviceKindIsFrameBound(kind);
    if (frameResource || (kind == DEVICE_HANDLE_SHADER && state->shaderRefCounts[index] != 0u))
    {
        if (frameResource && state->releasePending[index] == 0u)
            ++state->frameReleaseCount;
        state->releasePending[index] = 1u;
        return;
    }
    DeviceReleaseSlot(state, index);
}

/* Releases the textures and samplers destroyed while the frame was recorded. */
static void DeviceReleaseFrameResources(LaiueGraphicsDeviceState *state)
{
    for (uint32_t index = 0u; state->frameReleaseCount != 0u && index < DEVICE_HANDLE_CAPACITY;
         ++index)
        if (state->releasePending[index] != 0u && DeviceKindIsFrameBound(state->kinds[index]))
            DeviceReleaseSlot(state, index);
}

static void DeviceReleaseSlot(LaiueGraphicsDeviceState *state, uint32_t index)
{
    const uint8_t kind = state->kinds[index];
    if (state->releasePending[index] != 0u && DeviceKindIsFrameBound(kind))
        --state->frameReleaseCount;
    state->releasePending[index] = 0u;
    if (kind == DEVICE_HANDLE_PIPELINE)
    {
        const LaiueGraphicsHandle vertexShader = state->pipelines[index].vertexShader;
        const LaiueGraphicsHandle fragmentShader = state->pipelines[index].fragmentShader;
        DeviceReleaseShaderReference(state, vertexShader);
        DeviceReleaseShaderReference(state, fragmentShader);
    }
    if (state->meshes[index] != NULL)
        RendererDestroyMesh(state->renderer, state->meshes[index]);
    state->meshes[index] = NULL;
    if (kind == DEVICE_HANDLE_TEXTURE && state->backendResources[index] != NULL)
        RendererDestroyTexture(state->renderer,
                               (RendererTexture *)state->backendResources[index]);
    else if (kind == DEVICE_HANDLE_SAMPLER && state->backendResources[index] != NULL)
        RendererDestroySampler(state->renderer,
                               (RendererSampler *)state->backendResources[index]);
    else if (kind == DEVICE_HANDLE_BUFFER && state->backendResources[index] != NULL &&
             (state->usageFlags[index] & LAIUE_GRAPHICS_BUFFER_USAGE_INDEX) != 0u)
    {
        DeviceIndexState *indices = (DeviceIndexState *)state->backendResources[index];
        RendererDestroyIndexBuffer(state->renderer, indices->buffer);
        DeviceFree(state, indices);
    }
    state->backendResources[index] = NULL;
    if (state->storage[index] != NULL)
    {
        state->cpuShadowBytes -= state->sizes[index];
        DeviceFree(state, state->storage[index]);
        state->storage[index] = NULL;
    }
    --state->handleCount;
    state->freeSlots[state->freeCount++] = (uint16_t)index;
    state->sizes[index] = 0u;
    state->usageFlags[index] = 0u;
    memset(&state->textures[index], 0, sizeof(state->textures[index]));
    memset(&state->samplers[index], 0, sizeof(state->samplers[index]));
    memset(&state->pipelines[index], 0, sizeof(state->pipelines[index]));
    if (kind != DEVICE_HANDLE_SHADER)
        state->shaderRefCounts[index] = 0u;
    state->shaderStages[index] = 0u;
    state->vertexCounts[index] = 0u;
    state->kinds[index] = 0u;
}

static uint32_t DeviceBeginFrame(LaiueGraphicsDeviceV1 *device, uint32_t width,
                                 uint32_t height)
{
    LaiueGraphicsDeviceState *state = DeviceState(device);
    if (state == NULL || state->frameActive || width == 0u || height == 0u)
        return 0u;
    if (state->completedFrameIndex == UINT64_MAX)
        return 0u;
    state->lastFrameValid = false;
    RendererFrameSetup frame;
    memset(&frame, 0, sizeof(frame));
    frame.passCount = 1u;
    frame.passes[0].rectMaxX = width;
    frame.passes[0].rectMaxY = height;
    if (state->cameraSet)
        memcpy(frame.passes[0].viewProjection, state->viewProjection,
               sizeof(state->viewProjection));
    else
    {
        /* Stable camera-relative orthographic fallback for V1 clients. */
        frame.passes[0].viewProjection[0] = 0.03f;
        frame.passes[0].viewProjection[5] = 0.03f;
        frame.passes[0].viewProjection[10] = 0.03f;
        frame.passes[0].viewProjection[15] = 1.0f;
        frame.passes[0].viewProjection[12] = -1.0f;
        frame.passes[0].viewProjection[13] = -1.0f;
    }
    frame.skyColor[0] = state->clearColor[0];
    frame.skyColor[1] = state->clearColor[1];
    frame.skyColor[2] = state->clearColor[2];
    frame.ambientColor[0] = 0.18f;
    frame.ambientColor[1] = 0.18f;
    frame.ambientColor[2] = 0.18f;
    frame.sunDirection[1] = -1.0f;
    frame.sunColor[0] = 1.0f;
    frame.sunColor[1] = 1.0f;
    frame.sunColor[2] = 1.0f;
    frame.gamma = 1.0f;
    if (!RendererBeginFrame(state->renderer, &frame))
        return 0u;
    state->frameActive = true;
    state->submittedItems = 0u;
    RendererBeginScenePass(state->renderer, 0u);
    return 1u;
}

static bool DeviceValidateDraw(const LaiueGraphicsDeviceState *state,
                               LaiueGraphicsHandle pipeline,
                               LaiueGraphicsHandle vertexBuffer,
                               LaiueGraphicsHandle indexBuffer,
                               LaiueGraphicsHandle texture,
                               LaiueGraphicsHandle sampler)
{
    return state != NULL &&
           (pipeline == 0u ||
            (DeviceHandleIsLive(state, pipeline, DEVICE_HANDLE_PIPELINE) &&
             DevicePipelineHandlesAreLive(
                 state, &state->pipelines[DeviceHandleSlot(pipeline) - 1u]))) &&
           (vertexBuffer == 0u || DeviceHandleIsLive(state, vertexBuffer, DEVICE_HANDLE_BUFFER)) &&
           (indexBuffer == 0u || DeviceHandleIsLive(state, indexBuffer, DEVICE_HANDLE_BUFFER)) &&
           DeviceOptionalBindingsAreLive(state, texture, sampler);
}

static bool DeviceDrawMesh(const LaiueGraphicsDeviceState *state,
                           LaiueGraphicsHandle vertexBuffer,
                           const float origin[3], float scale,
                           uint32_t firstVertex, uint32_t vertexCount,
                           const RendererTexture *texture,
                           const RendererSampler *sampler)
{
    if (state == NULL || vertexBuffer == 0u)
        return true;
    const uint32_t index = DeviceHandleSlot(vertexBuffer) - 1u;
    if (index >= DEVICE_HANDLE_CAPACITY || state->meshes[index] == NULL)
        return true;
    if (DeviceBufferIsGeneric(state, index))
    {
        const uint32_t available = state->vertexCounts[index];
        if (firstVertex > available ||
            (vertexCount != UINT32_MAX &&
             vertexCount > available - firstVertex))
            return false;
        RendererDrawGenericMeshRangeBound(
            state->renderer, state->meshes[index], origin,
            scale == 0.0f ? 1.0f : scale, firstVertex, vertexCount, texture, sampler);
        return true;
    }
    if ((state->usageFlags[index] & LAIUE_GRAPHICS_BUFFER_USAGE_VERTEX_PULLING) == 0u)
        return true;
    if (scale == 0.0f || scale == 1.0f)
    {
        const float zeroOrigin[3] = {0.0f, 0.0f, 0.0f};
        RendererDrawMesh(state->renderer, state->meshes[index],
                         origin != NULL ? origin : zeroOrigin);
    }
    else
    {
        RendererMeshInstance instance;
        memset(&instance, 0, sizeof(instance));
        instance.originRelative[0] = origin != NULL ? origin[0] : 0.0f;
        instance.originRelative[1] = origin != NULL ? origin[1] : 0.0f;
        instance.originRelative[2] = origin != NULL ? origin[2] : 0.0f;
        instance.scale = scale;
        instance.rotation[3] = 1.0f;
        RendererDrawMeshInstances(state->renderer, state->meshes[index], &instance, 1u);
    }
    return true;
}

/* DeviceValidateDraw checked the lifetime of every nonzero handle for this
 * synchronous submission. Generic geometry also requires a vertex buffer. */
static bool DeviceDrawValidatedGeometry(LaiueGraphicsDeviceState *state,
                                        LaiueGraphicsHandle vertexBuffer,
                                        LaiueGraphicsHandle indexBuffer, uint32_t first,
                                        uint32_t count, int32_t vertexOffset, const float origin[3],
                                        const float *scale, const RendererTexture *texture,
                                        const RendererSampler *sampler,
                                        const LaiueGraphicsInstanceV2 *instances,
                                        uint32_t instanceCount)
{
    if (vertexBuffer == 0u)
        return false;
    const uint32_t vertexSlot = DeviceHandleSlot(vertexBuffer) - 1u;
    if (!DeviceBufferIsGeneric(state, vertexSlot) || state->meshes[vertexSlot] == NULL ||
        (scale != NULL && !DeviceFloatIsFinite(scale)))
        return false;
    RendererGeometryDraw draw = {.structSize = sizeof(draw),
                                 .mesh = state->meshes[vertexSlot],
                                 .scale = scale == NULL || *scale == 0.0f ? 1.0f : *scale,
                                 .texture = texture,
                                 .sampler = sampler,
                                 .instances = instances,
                                 .instanceCount = instanceCount};
    if (origin != NULL)
        for (uint32_t axis = 0u; axis < 3u; ++axis)
        {
            if (!DeviceFloatIsFinite(&origin[axis]))
                return false;
            draw.originRelative[axis] = origin[axis];
        }
    if (indexBuffer != 0u)
    {
        const uint32_t indexSlot = DeviceHandleSlot(indexBuffer) - 1u;
        if ((state->usageFlags[indexSlot] & LAIUE_GRAPHICS_BUFFER_USAGE_INDEX) == 0u)
            return false;
        const uint32_t available = (uint32_t)(state->sizes[indexSlot] / sizeof(uint32_t));
        if (first > available)
            return false;
        if (count == 0u || count == UINT32_MAX)
            count = available - first;
        if (count > available - first ||
            !DeviceIndexRangeIsValid(state, indexSlot, first, count, vertexOffset,
                                     state->vertexCounts[vertexSlot]))
            return false;
        draw.indexBuffer = ((const DeviceIndexState *)state->backendResources[indexSlot])->buffer;
        draw.vertexOffset = vertexOffset;
    }
    else
    {
        /* The established V2 non-indexed path starts at vertex zero. */
        first = 0u;
        const uint32_t available = state->vertexCounts[vertexSlot];
        if (count == 0u || count == UINT32_MAX)
            count = available;
        if (count == 0u || count > available || count % 3u != 0u)
            return false;
    }
    draw.firstElement = first;
    draw.elementCount = count;
    return RendererDrawGeometry(state->renderer, &draw);
}

static uint32_t DeviceSubmit(LaiueGraphicsDeviceV1 *device,
                             const LaiueGraphicsDrawItemV1 *items, uint32_t itemCount)
{
    LaiueGraphicsDeviceState *state = DeviceState(device);
    if (state == NULL || !state->frameActive || (itemCount != 0u && items == NULL))
        return 0u;
    for (uint32_t index = 0u; index < itemCount; ++index)
    {
        const LaiueGraphicsDrawItemV1 *item = &items[index];
        if (!DeviceValidateDraw(state, item->pipeline, item->vertexBuffer,
                                item->indexBuffer, 0u, 0u))
            return 0u;
        if (item->vertexBuffer != 0u &&
            DeviceBufferIsGeneric(state, DeviceHandleSlot(item->vertexBuffer) - 1u))
        {
            if (!DeviceDrawValidatedGeometry(
                    state, item->vertexBuffer, item->indexBuffer, item->firstIndex,
                    item->indexBuffer != 0u ? item->indexCount : UINT32_MAX, item->vertexOffset,
                    NULL, NULL, NULL, NULL, NULL, 0u))
                return 0u;
        }
        else if (item->indexBuffer != 0u ||
                 !DeviceDrawMesh(state, item->vertexBuffer, NULL, 1.0f, 0u, UINT32_MAX, NULL, NULL))
            return 0u;
    }
    state->submittedItems += itemCount;
    return 1u;
}

static uint32_t DeviceSubmitUi(LaiueGraphicsDeviceV1 *device,
                               const LaiueGraphicsUiQuadV1 *quads,
                               uint32_t quadCount)
{
    LaiueGraphicsDeviceState *state = DeviceState(device);
    if (state == NULL || !state->frameActive ||
        (quadCount != 0u && quads == NULL) ||
        quadCount > LAIUE_GRAPHICS_UI_MAX_QUADS)
        return 0u;
    if (quadCount != 0u)
        RendererUiQueue(state->renderer, (const RendererUiQuad *)quads, quadCount);
    state->submittedItems += quadCount;
    return 1u;
}

static uint32_t DeviceSetUiFontAtlas(LaiueGraphicsDeviceV1 *device,
                                     const uint8_t *alphaPixels, uint32_t width,
                                     uint32_t height)
{
    LaiueGraphicsDeviceState *state = DeviceState(device);
    if (state == NULL || state->renderer == NULL || alphaPixels == NULL || width == 0u ||
        height == 0u)
        return 0u;
    return RendererUiSetFontAtlas(state->renderer, alphaPixels, width, height) ? 1u : 0u;
}

static uint32_t DeviceEndFrame(LaiueGraphicsDeviceV1 *device)
{
    LaiueGraphicsDeviceState *state = DeviceState(device);
    if (state == NULL || !state->frameActive)
        return 0u;
    if (!RendererEndFrame(state->renderer))
    {
        state->frameActive = false;
        state->lastFrameValid = false;
        DeviceReleaseFrameResources(state);
        return 0u;
    }
    state->frameActive = false;
    state->lastFrameValid = true;
    DeviceReleaseFrameResources(state);
    ++state->completedFrameIndex;
    return 1u;
}

static LaiueGraphicsDeviceState *DeviceV2State(LaiueGraphicsDeviceV2 *device)
{
    if (device == NULL ||
        device->structSize < offsetof(LaiueGraphicsDeviceV2, context) + sizeof(device->context) ||
        device->abiVersion != LAIUE_GRAPHICS_DEVICE_V2_ABI_VERSION)
        return NULL;
    return (LaiueGraphicsDeviceState *)device->context;
}

static const LaiueGraphicsDeviceState *DeviceV2StateConst(
    const LaiueGraphicsDeviceV2 *device)
{
    if (device == NULL ||
        device->structSize < offsetof(LaiueGraphicsDeviceV2, context) + sizeof(device->context) ||
        device->abiVersion != LAIUE_GRAPHICS_DEVICE_V2_ABI_VERSION)
        return NULL;
    return (const LaiueGraphicsDeviceState *)device->context;
}

static uint32_t DeviceV2Create(void *nativeWindow, int32_t width, int32_t height,
                               uint32_t backend, LaiueGraphicsDeviceV2 **outDevice)
{
    if (outDevice == NULL)
        return 0u;
    LaiueGraphicsDeviceV1 *base = NULL;
    if (!DeviceCreate(nativeWindow, width, height, backend, &base))
    {
        *outDevice = NULL;
        return 0u;
    }
    LaiueGraphicsDeviceState *state = DeviceState(base);
    *outDevice = state != NULL ? &state->deviceV2 : NULL;
    return *outDevice != NULL ? 1u : 0u;
}

static uint32_t DeviceV2CreateWithContext(void *moduleContext, void *nativeWindow,
                                          int32_t width, int32_t height, uint32_t backend,
                                          LaiueGraphicsDeviceV2 **outDevice)
{
    if (outDevice == NULL)
        return 0u;
    const LaiueGraphicsModuleState *module =
        (const LaiueGraphicsModuleState *)moduleContext;
    LaiueGraphicsDeviceV1 *base = NULL;
    if (module == NULL || !DeviceCreateWithContext(moduleContext, nativeWindow, width,
                                                   height, backend, &base))
    {
        *outDevice = NULL;
        return 0u;
    }
    LaiueGraphicsDeviceState *state = DeviceState(base);
    *outDevice = state != NULL ? &state->deviceV2 : NULL;
    return *outDevice != NULL ? 1u : 0u;
}

static void DeviceV2Destroy(LaiueGraphicsDeviceV2 *device)
{
    LaiueGraphicsDeviceState *state = DeviceV2State(device);
    if (state != NULL)
        DeviceDestroy(&state->device);
}

static uint32_t DeviceV2GetBackend(const LaiueGraphicsDeviceV2 *device)
{
    const LaiueGraphicsDeviceState *state = DeviceV2StateConst(device);
    return state == NULL ? LAIUE_GRAPHICS_BACKEND_AUTO : DeviceGetBackend(&state->device);
}

static void DeviceV2Resize(LaiueGraphicsDeviceV2 *device, int32_t width, int32_t height)
{
    LaiueGraphicsDeviceState *state = DeviceV2State(device);
    if (state != NULL)
        DeviceResize(&state->device, width, height);
}

static uint32_t DeviceV2CreateBuffer(LaiueGraphicsDeviceV2 *device,
                                     const LaiueGraphicsBufferDescV1 *description,
                                     LaiueGraphicsHandle *outBuffer)
{
    LaiueGraphicsDeviceState *state = DeviceV2State(device);
    return state == NULL ? 0u : DeviceCreateBuffer(&state->device, description, outBuffer);
}

static uint32_t DeviceV2CreateTexture(LaiueGraphicsDeviceV2 *device,
                                      const LaiueGraphicsTextureDescV1 *description,
                                      LaiueGraphicsHandle *outTexture)
{
    LaiueGraphicsDeviceState *state = DeviceV2State(device);
    return state == NULL ? 0u : DeviceCreateTexture(&state->device, description, outTexture);
}

static uint32_t DeviceV2CreateSampler(LaiueGraphicsDeviceV2 *device,
                                      const LaiueGraphicsSamplerDescV1 *description,
                                      LaiueGraphicsHandle *outSampler)
{
    LaiueGraphicsDeviceState *state = DeviceV2State(device);
    return state == NULL ? 0u : DeviceCreateSampler(&state->device, description, outSampler);
}

static uint32_t DeviceV2CreatePipeline(LaiueGraphicsDeviceV2 *device,
                                       const LaiueGraphicsPipelineDescV1 *description,
                                       LaiueGraphicsHandle *outPipeline)
{
    LaiueGraphicsDeviceState *state = DeviceV2State(device);
    return state == NULL ? 0u : DeviceCreatePipeline(&state->device, description, outPipeline);
}

static uint32_t DeviceV2CreateShader(LaiueGraphicsDeviceV2 *device,
                                     const LaiueGraphicsShaderDescV1 *description,
                                     LaiueGraphicsHandle *outShader)
{
    LaiueGraphicsDeviceState *state = DeviceV2State(device);
    return state == NULL ? 0u : DeviceCreateShader(&state->device, description, outShader);
}

static uint32_t DeviceV2UploadBuffer(LaiueGraphicsDeviceV2 *device,
                                     const LaiueGraphicsBufferUploadV1 *upload)
{
    LaiueGraphicsDeviceState *state = DeviceV2State(device);
    return state == NULL ? 0u : DeviceUploadBuffer(&state->device, upload);
}

static uint32_t DeviceV2UploadTexture(LaiueGraphicsDeviceV2 *device,
                                      const LaiueGraphicsTextureUploadV1 *upload)
{
    LaiueGraphicsDeviceState *state = DeviceV2State(device);
    return state == NULL ? 0u : DeviceUploadTexture(&state->device, upload);
}

static void DeviceV2DestroyHandle(LaiueGraphicsDeviceV2 *device,
                                  LaiueGraphicsHandle handle)
{
    LaiueGraphicsDeviceState *state = DeviceV2State(device);
    if (state != NULL)
        DeviceDestroyHandle(&state->device, handle);
}

static uint32_t DeviceV2BeginFrame(LaiueGraphicsDeviceV2 *device, uint32_t width,
                                   uint32_t height)
{
    LaiueGraphicsDeviceState *state = DeviceV2State(device);
    return state == NULL ? 0u : DeviceBeginFrame(&state->device, width, height);
}

static uint32_t DeviceV2SetCamera(LaiueGraphicsDeviceV2 *device,
                                   const LaiueGraphicsCameraV2 *camera)
{
    LaiueGraphicsDeviceState *state = DeviceV2State(device);
    if (state == NULL || camera == NULL || camera->structSize < sizeof(*camera))
        return 0u;
    memcpy(state->viewProjection, camera->viewProjection,
           sizeof(state->viewProjection));
    state->cameraSet = true;
    return 1u;
}

static uint32_t DeviceV2Submit(LaiueGraphicsDeviceV2 *device,
                               const LaiueGraphicsDrawItemV2 *items, uint32_t itemCount)
{
    LaiueGraphicsDeviceState *state = DeviceV2State(device);
    if (state == NULL || !state->frameActive || (itemCount != 0u && items == NULL))
        return 0u;
    for (uint32_t index = 0u; index < itemCount; ++index)
    {
        const LaiueGraphicsDrawItemV2 *item = &items[index];
        LaiueGraphicsHandle texture = 0u;
        LaiueGraphicsHandle sampler = 0u;
        if (item->structSize >= LAIUE_GRAPHICS_DRAW_ITEM_V2_RESOURCE_SIZE)
        {
            texture = item->texture;
            sampler = item->sampler;
        }
        if (item->structSize < LAIUE_GRAPHICS_DRAW_ITEM_V2_LEGACY_SIZE ||
            !DeviceValidateDraw(state, item->pipeline, item->vertexBuffer,
                                item->indexBuffer, texture, sampler))
            return 0u;
        const RendererTexture *textureResource = NULL;
        const RendererSampler *samplerResource = NULL;
        if (texture != 0u)
        {
            textureResource = (const RendererTexture *)
                state->backendResources[DeviceHandleSlot(texture) - 1u];
            if (textureResource == NULL)
                return 0u;
        }
        if (sampler != 0u)
        {
            samplerResource = (const RendererSampler *)
                state->backendResources[DeviceHandleSlot(sampler) - 1u];
            if (samplerResource == NULL)
                return 0u;
        }
        if (item->vertexBuffer != 0u &&
            DeviceBufferIsGeneric(state, DeviceHandleSlot(item->vertexBuffer) - 1u))
        {
            if (!DeviceDrawValidatedGeometry(state, item->vertexBuffer, item->indexBuffer,
                                             item->firstIndex, item->indexCount, item->vertexOffset,
                                             item->originRelative, &item->scale, textureResource,
                                             samplerResource, NULL, 0u))
                return 0u;
        }
        else if (item->indexBuffer != 0u ||
                 !DeviceDrawMesh(state, item->vertexBuffer, item->originRelative,
                                 item->scale == 0.0f ? 1.0f : item->scale, 0u, UINT32_MAX,
                                 textureResource, samplerResource))
            return 0u;
    }
    state->submittedItems += itemCount;
    return 1u;
}

static uint32_t DeviceV2GetCapabilities(const LaiueGraphicsDeviceV2 *device)
{
    if (device == NULL || device->structSize < LAIUE_GRAPHICS_DEVICE_V2_CAPABILITIES_SIZE)
        return 0u;
    const LaiueGraphicsDeviceState *state = DeviceV2StateConst(device);
    return state != NULL && state->renderer != NULL
               ? LAIUE_GRAPHICS_CAP_NATIVE_INDICES | LAIUE_GRAPHICS_CAP_GENERIC_INSTANCES
               : 0u;
}

static uint32_t DeviceV2SetClearColor(LaiueGraphicsDeviceV2 *device, const float rgb[3])
{
    if (device == NULL || device->structSize < LAIUE_GRAPHICS_DEVICE_V2_CLEAR_COLOR_SIZE ||
        rgb == NULL)
        return 0u;
    LaiueGraphicsDeviceState *state = DeviceV2State(device);
    if (state == NULL)
        return 0u;
    for (uint32_t channel = 0u; channel < 3u; ++channel)
        if (!DeviceFloatIsFinite(&rgb[channel]) || !(rgb[channel] >= 0.0f) ||
            !(rgb[channel] <= 1.0f))
            return 0u;
    for (uint32_t channel = 0u; channel < 3u; ++channel)
        state->clearColor[channel] = rgb[channel];
    return 1u;
}

static uint32_t DeviceV2SetVerticalSync(LaiueGraphicsDeviceV2 *device, uint32_t enabled)
{
    if (device == NULL || device->structSize < LAIUE_GRAPHICS_DEVICE_V2_VERTICAL_SYNC_SIZE ||
        enabled > 1u)
        return 0u;
    LaiueGraphicsDeviceState *state = DeviceV2State(device);
    if (state == NULL || state->renderer == NULL)
        return 0u;
    RendererSetVerticalSync(state->renderer, enabled != 0u);
    return RendererIsVerticalSyncEnabled(state->renderer) == (enabled != 0u) ? 1u : 0u;
}

static uint32_t DeviceV2SetNativeWindow(LaiueGraphicsDeviceV2 *device, void *nativeWindow,
                                        int32_t width, int32_t height)
{
    if (device == NULL || device->structSize < LAIUE_GRAPHICS_DEVICE_V2_NATIVE_WINDOW_SIZE)
        return 0u;
    LaiueGraphicsDeviceState *state = DeviceV2State(device);
    if (state == NULL || state->renderer == NULL)
        return 0u;
    state->lastFrameValid = false;
    return RendererReplaceSurface(state->renderer, nativeWindow, width, height) ? 1u : 0u;
}

static uint32_t DeviceV2GetVerticalSync(const LaiueGraphicsDeviceV2 *device)
{
    if (device == NULL || device->structSize < LAIUE_GRAPHICS_DEVICE_V2_VERTICAL_SYNC_SIZE)
        return 0u;
    const LaiueGraphicsDeviceState *state = DeviceV2StateConst(device);
    return state != NULL && state->renderer != NULL &&
                   RendererIsVerticalSyncEnabled(state->renderer)
               ? 1u
               : 0u;
}

static uint32_t DeviceV2SubmitInstances(LaiueGraphicsDeviceV2 *device,
                                        const LaiueGraphicsDrawItemV2 *item,
                                        const LaiueGraphicsInstanceV2 *instances,
                                        uint32_t instanceCount)
{
    if (device == NULL || device->structSize < LAIUE_GRAPHICS_DEVICE_V2_INSTANCES_SIZE ||
        instanceCount > UINT32_C(2097152))
        return 0u;
    LaiueGraphicsDeviceState *state = DeviceV2State(device);
    if (state == NULL || !state->frameActive)
        return 0u;
    if (instanceCount == 0u)
        return 1u;
    if (item == NULL || instances == NULL ||
        instanceCount > (UINTPTR_MAX - (uintptr_t)instances) / sizeof(*instances) ||
        item->structSize < LAIUE_GRAPHICS_DRAW_ITEM_V2_LEGACY_SIZE || item->flags != 0u)
        return 0u;
    const bool hasResources = item->structSize >= LAIUE_GRAPHICS_DRAW_ITEM_V2_RESOURCE_SIZE;
    const LaiueGraphicsHandle texture = hasResources ? item->texture : 0u;
    const LaiueGraphicsHandle sampler = hasResources ? item->sampler : 0u;
    if (!DeviceValidateDraw(state, item->pipeline, item->vertexBuffer, item->indexBuffer, texture,
                            sampler))
        return 0u;
    for (uint32_t index = 0u; index < instanceCount; ++index)
        if (!DeviceInstanceValid(&instances[index]))
            return 0u;
    const RendererTexture *textureResource =
        texture == 0u
            ? NULL
            : (const RendererTexture *)state->backendResources[DeviceHandleSlot(texture) - 1u];
    const RendererSampler *samplerResource =
        sampler == 0u
            ? NULL
            : (const RendererSampler *)state->backendResources[DeviceHandleSlot(sampler) - 1u];
    if ((texture != 0u && textureResource == NULL) || (sampler != 0u && samplerResource == NULL) ||
        !DeviceDrawValidatedGeometry(state, item->vertexBuffer, item->indexBuffer, item->firstIndex,
                                     item->indexCount, item->vertexOffset, item->originRelative,
                                     &item->scale, textureResource, samplerResource, instances,
                                     instanceCount))
        return 0u;
    ++state->submittedItems;
    return 1u;
}

static uint32_t DeviceV2SubmitUi(LaiueGraphicsDeviceV2 *device,
                                 const LaiueGraphicsUiQuadV1 *quads, uint32_t quadCount)
{
    LaiueGraphicsDeviceState *state = DeviceV2State(device);
    return state == NULL ? 0u : DeviceSubmitUi(&state->device, quads, quadCount);
}

static uint32_t DeviceV2SetUiFontAtlas(LaiueGraphicsDeviceV2 *device,
                                       const uint8_t *pixels, uint32_t width,
                                       uint32_t height)
{
    LaiueGraphicsDeviceState *state = DeviceV2State(device);
    return state == NULL ? 0u : DeviceSetUiFontAtlas(&state->device, pixels, width, height);
}

static uint32_t DeviceV2EndFrame(LaiueGraphicsDeviceV2 *device)
{
    LaiueGraphicsDeviceState *state = DeviceV2State(device);
    return state == NULL ? 0u : DeviceEndFrame(&state->device);
}

static LaiueGraphicsDeviceState *DeviceV2DiagnosticsState(LaiueGraphicsDeviceV2 *device)
{
    if (device == NULL ||
        device->structSize < offsetof(LaiueGraphicsDeviceV2, context) + sizeof(device->context) ||
        device->abiVersion != LAIUE_GRAPHICS_DEVICE_V2_ABI_VERSION || device->context == NULL)
        return NULL;
    LaiueGraphicsDeviceState *state = (LaiueGraphicsDeviceState *)device->context;
    return device == &state->deviceV2 && state->renderer != NULL ? state : NULL;
}

static uint32_t DeviceV2GetDiagnostics(LaiueGraphicsDeviceV2 *device,
                                       LaiueGraphicsDiagnosticsV2 *outDiagnostics)
{
    if (outDiagnostics == NULL || outDiagnostics->structSize < sizeof(*outDiagnostics))
        return 0u;
    LaiueGraphicsDiagnosticsV2 result = {.structSize = sizeof(result)};
    LaiueGraphicsDeviceState *state = DeviceV2DiagnosticsState(device);
    if (state == NULL || device->structSize < LAIUE_GRAPHICS_DEVICE_V2_DIAGNOSTICS_SIZE)
    {
        *outDiagnostics = result;
        return 0u;
    }
    if (RendererIsDeviceLost(state->renderer))
        result.flags |= LAIUE_GRAPHICS_DIAGNOSTICS_DEVICE_LOST;
    if (state->readbackSupported)
    {
        result.flags |= LAIUE_GRAPHICS_DIAGNOSTICS_READBACK_SUPPORTED;
        if (state->readbackNeedsRequest)
            result.flags |= LAIUE_GRAPHICS_DIAGNOSTICS_READBACK_REQUEST_REQUIRED;
    }
    if (state->lastFrameValid)
    {
        RendererStats stats = {0};
        RendererGetStats(state->renderer, &stats);
        result.flags |= LAIUE_GRAPHICS_DIAGNOSTICS_FRAME_VALID;
        const RendererHeader *header = (const RendererHeader *)state->renderer;
        if (header->backend == RENDERER_BACKEND_D3D12)
        {
            result.flags |= LAIUE_GRAPHICS_DIAGNOSTICS_PACING_VALID;
            if (header->slotWaited)
                result.flags |= LAIUE_GRAPHICS_DIAGNOSTICS_SLOT_WAITED;
            if (header->presentDeferred)
                result.flags |= LAIUE_GRAPHICS_DIAGNOSTICS_PRESENT_DEFERRED;
        }
        result.frameIndex = state->completedFrameIndex;
        result.drawCalls = stats.drawCalls;
        result.drawnQuads = stats.drawnQuads;
        result.uploadedBytes = stats.uploadedBytes;
        result.geometryPoolUsedBytes = stats.geometryPoolUsedBytes;
        result.geometryPoolCapacityBytes = stats.geometryPoolCapacityBytes;
        result.scenePasses = stats.scenePasses;
        result.swapchainRebuilds = stats.swapchainRebuilds;
        if (stats.drawsIntoSwapchain)
            result.flags |= LAIUE_GRAPHICS_DIAGNOSTICS_DRAWS_INTO_SWAPCHAIN;
        if (stats.frameTurn != 0u)
            result.flags |= LAIUE_GRAPHICS_DIAGNOSTICS_DRAWS_TURNED;
        if (stats.dynamicRendering)
            result.flags |= LAIUE_GRAPHICS_DIAGNOSTICS_DYNAMIC_RENDERING;
    }
    result.uploadStagingBytes = RendererUploadStagingBytes(state->renderer);
    RendererGpuTimingV1 timing = {.structSize = sizeof(timing)};
    RendererGetGpuTimingV1(state->renderer, &timing);
    if ((timing.flags & RENDERER_GPU_TIMING_SUPPORTED) != 0u)
    {
        result.flags |= LAIUE_GRAPHICS_DIAGNOSTICS_GPU_TIMING_SUPPORTED;
        if ((timing.flags & RENDERER_GPU_TIMING_VALID) != 0u)
        {
            result.flags |= LAIUE_GRAPHICS_DIAGNOSTICS_GPU_TIMING_VALID;
            result.gpuFrameIndex = timing.frameIndex;
            result.gpuDurationNanoseconds = timing.durationNanoseconds;
        }
    }
    result.resourceHandleCount = state->handleCount;
    result.cpuShadowBytes = state->cpuShadowBytes;
    *outDiagnostics = result;
    return 1u;
}

static uint32_t DeviceV2ReadbackFrame(LaiueGraphicsDeviceV2 *device,
                                      LaiueGraphicsFrameReadbackV2 *readback)
{
    if (readback == NULL || readback->structSize < sizeof(*readback))
        return 0u;
    readback->frameIndex = 0u;
    readback->writtenBytes = 0u;
    readback->width = 0u;
    readback->height = 0u;
    readback->rowPitchBytes = 0u;
    LaiueGraphicsDeviceState *state = DeviceV2DiagnosticsState(device);
    if (state == NULL || device->structSize < LAIUE_GRAPHICS_DEVICE_V2_READBACK_SIZE ||
        readback->flags != 0u || readback->reserved != 0u || readback->pixels == NULL ||
        readback->capacityBytes == 0u || readback->capacityBytes > (uint64_t)SIZE_MAX ||
        !state->readbackSupported || state->frameActive || !state->lastFrameValid ||
        (readback->expectedFrameIndex != 0u &&
         readback->expectedFrameIndex != state->completedFrameIndex))
        return 0u;
    const uintptr_t pixelBegin = (uintptr_t)readback->pixels;
    const uintptr_t descriptionBegin = (uintptr_t)readback;
    if (readback->capacityBytes > UINTPTR_MAX - pixelBegin ||
        sizeof(*readback) > UINTPTR_MAX - descriptionBegin)
        return 0u;
    const uintptr_t pixelEnd = pixelBegin + (uintptr_t)readback->capacityBytes;
    const uintptr_t descriptionEnd = descriptionBegin + sizeof(*readback);
    if (pixelBegin < descriptionEnd && descriptionBegin < pixelEnd)
        return 0u;
    const uint32_t capacity =
        readback->capacityBytes > UINT32_MAX ? UINT32_MAX : (uint32_t)readback->capacityBytes;
    uint32_t width = 0u;
    uint32_t height = 0u;
    const bool captured =
        RendererCaptureFrame(state->renderer, readback->pixels, capacity, &width, &height);
    if (width > UINT32_MAX / 4u || height == 0u || width == 0u ||
        (uint64_t)width * 4u > UINT64_MAX / height)
        return 0u;
    readback->width = width;
    readback->height = height;
    readback->rowPitchBytes = width * 4u;
    const uint64_t required = (uint64_t)readback->rowPitchBytes * height;
    if (!captured || required > readback->capacityBytes)
        return 0u;
    readback->frameIndex = state->completedFrameIndex;
    readback->writtenBytes = required;
    return 1u;
}

static uint32_t DeviceV2RequestFrameReadback(LaiueGraphicsDeviceV2 *device)
{
    LaiueGraphicsDeviceState *state = DeviceV2DiagnosticsState(device);
    if (state == NULL || device->structSize < LAIUE_GRAPHICS_DEVICE_V2_READBACK_REQUEST_SIZE ||
        !state->readbackSupported || state->frameActive)
        return 0u;
    return RendererRequestFrameCapture(state->renderer) ? 1u : 0u;
}

static const LaiueGraphicsServiceV1 service = {
    .structSize = sizeof(LaiueGraphicsServiceV1),
    .abiVersion = LAIUE_GRAPHICS_SERVICE_ABI_VERSION_1,
    .backendIsAvailable = RendererBackendIsAvailable,
    .createWithBackend = RendererCreateWithBackend,
    .getBackend = RendererGetBackend,
    .create = RendererCreate,
    .destroy = RendererDestroy,
    .prepareWorldFrom = RendererPrepareWorldFrom,
    .prepareWorld = RendererPrepareWorld,
    .releaseWorld = RendererReleaseWorld,
    .isWorldReady = RendererIsWorldReady,
    .beginFrame = RendererBeginFrame,
    .beginScenePass = RendererBeginScenePass,
    .endFrame = RendererEndFrame,
    .getStats = RendererGetStats,
    .setVerticalSync = RendererSetVerticalSync,
    .isVerticalSyncEnabled = RendererIsVerticalSyncEnabled,
    .uiSetFontAtlas = RendererUiSetFontAtlas,
    .uiLoadBackground = RendererUiLoadBackground,
    .uiQueue = RendererUiQueue,
    .createMesh = RendererCreateMesh,
    .destroyMesh = RendererDestroyMesh,
    .drawMesh = RendererDrawMesh,
    .drawMeshInstances = RendererDrawMeshInstances,
    .resize = RendererResize,
    .getTexturePackLoadStatus = RendererGetTexturePackLoadStatus,
    .setWireframe = RendererSetWireframe,
    .isWireframe = RendererIsWireframe,
    .getGpuTimingV1 = RendererGetGpuTimingV1,
    .setPipelineCacheDirectory = RendererSetPipelineCacheDirectory,
    .savePipelineCache = RendererSavePipelineCache,
    .getPipelineCacheStatusV1 = RendererGetPipelineCacheStatusV1,
};

static const LaiueGraphicsDeviceServiceV1 deviceServiceTemplate = {
    .structSize = sizeof(LaiueGraphicsDeviceServiceV1),
    .abiVersion = LAIUE_GRAPHICS_DEVICE_SERVICE_ABI_VERSION_1,
    .createDevice = DeviceCreate,
    .destroyDevice = DeviceDestroy,
    .getBackend = DeviceGetBackend,
    .resize = DeviceResize,
    .createDeviceWithContext = DeviceCreateWithContext,
};

static const LaiueGraphicsDeviceServiceV2 deviceServiceV2Template = {
    .structSize = sizeof(LaiueGraphicsDeviceServiceV2),
    .abiVersion = LAIUE_GRAPHICS_DEVICE_SERVICE_ABI_VERSION_2,
    .createDevice = DeviceV2Create,
    .destroyDevice = DeviceV2Destroy,
    .getBackend = DeviceV2GetBackend,
    .resize = DeviceV2Resize,
    .createDeviceWithContext = DeviceV2CreateWithContext,
};

static uint32_t ModuleCreate(const LaiueModuleHostV1 *host, void **outContext)
{
    if (host == NULL || outContext == NULL || host->publishService == NULL ||
        host->unpublishService == NULL || host->queryService == NULL ||
        host->allocate == NULL || host->free == NULL)
        return 0u;
    *outContext = NULL;
    LaiueGraphicsModuleState *state =
        (LaiueGraphicsModuleState *)host->allocate(host->context, sizeof(*state));
    if (state == NULL)
        return 0u;
    state->host = host;
    state->content = NULL;
    state->deviceService = deviceServiceTemplate;
    state->deviceService.context = state;
    state->deviceServiceV2 = deviceServiceV2Template;
    state->deviceServiceV2.context = state;
    *outContext = state;
    return 1u;
}

static uint32_t ModuleStart(void *context)
{
    LaiueGraphicsModuleState *state = (LaiueGraphicsModuleState *)context;
    if (state == NULL || state->host == NULL)
        return 0u;
    state->content = (const LaiueContentServiceV1 *)LaiueModuleQueryOptionalService(
        state->host, LAIUE_CONTENT_SERVICE_NAME, LAIUE_CONTENT_SERVICE_ABI_VERSION_1,
        LAIUE_CONTENT_SERVICE_V1_LEGACY_SIZE);
    if (!RendererTryAcquireContentService(state, state->content))
    {
        state->content = NULL;
        return 0u;
    }
    LaiueModuleServiceV1 published = {
        .name = LAIUE_GRAPHICS_SERVICE_NAME,
        .version = LAIUE_GRAPHICS_SERVICE_ABI_VERSION_1,
        .table = &service,
        .tableSize = sizeof(service),
    };
    if (state->host->publishService(state->host->context, &published) != LAIUE_MODULE_OK)
    {
        state->content = NULL;
        RendererReleaseContentService(state);
        return 0u;
    }
    LaiueModuleServiceV1 devicePublished = {
        .name = LAIUE_GRAPHICS_DEVICE_SERVICE_NAME,
        .version = LAIUE_GRAPHICS_DEVICE_SERVICE_ABI_VERSION_1,
        .table = &state->deviceService,
        .tableSize = sizeof(state->deviceService),
    };
    if (state->host->publishService(state->host->context, &devicePublished) != LAIUE_MODULE_OK)
    {
        (void)state->host->unpublishService(state->host->context,
                                             LAIUE_GRAPHICS_SERVICE_NAME);
        state->content = NULL;
        RendererReleaseContentService(state);
        return 0u;
    }
    LaiueModuleServiceV1 deviceV2Published = {
        .name = LAIUE_GRAPHICS_DEVICE_SERVICE_NAME_V2,
        .version = LAIUE_GRAPHICS_DEVICE_SERVICE_ABI_VERSION_2,
        .table = &state->deviceServiceV2,
        .tableSize = sizeof(state->deviceServiceV2),
    };
    if (state->host->publishService(state->host->context, &deviceV2Published) !=
        LAIUE_MODULE_OK)
    {
        (void)state->host->unpublishService(state->host->context,
                                             LAIUE_GRAPHICS_DEVICE_SERVICE_NAME);
        (void)state->host->unpublishService(state->host->context,
                                             LAIUE_GRAPHICS_SERVICE_NAME);
        state->content = NULL;
        RendererReleaseContentService(state);
        return 0u;
    }
    return 1u;
}

static void ModuleStop(void *context)
{
    LaiueGraphicsModuleState *state = (LaiueGraphicsModuleState *)context;
    if (state != NULL && state->host != NULL && state->host->unpublishService != NULL)
    {
        (void)state->host->unpublishService(state->host->context,
                                            LAIUE_GRAPHICS_DEVICE_SERVICE_NAME_V2);
        (void)state->host->unpublishService(state->host->context,
                                             LAIUE_GRAPHICS_DEVICE_SERVICE_NAME);
        (void)state->host->unpublishService(state->host->context,
                                             LAIUE_GRAPHICS_SERVICE_NAME);
    }
    if (state != NULL)
    {
        state->content = NULL;
        RendererReleaseContentService(state);
    }
}

static void ModuleDestroy(void *context)
{
    LaiueGraphicsModuleState *state = (LaiueGraphicsModuleState *)context;
    if (state != NULL)
    {
        const LaiueModuleHostV1 *host = state->host;
        /* The content bridge stores the module state as its owner token.
         * Release that token before returning the state to the host allocator;
         * otherwise a failed start (where destroy runs without stop) leaves a
         * dangling owner pointer in the process-wide compatibility bridge. */
        RendererReleaseContentService(state);
        state->host = NULL;
        state->content = NULL;
        if (host != NULL && host->free != NULL)
            host->free(host->context, state);
    }
}

static const char *const provides[] = {
    LAIUE_GRAPHICS_SERVICE_NAME,
    LAIUE_GRAPHICS_DEVICE_SERVICE_NAME,
    LAIUE_GRAPHICS_DEVICE_SERVICE_NAME_V2,
};
static const LaiueModuleRequirementV1 optionalServices[] = {
    {LAIUE_CONTENT_SERVICE_NAME, LAIUE_CONTENT_SERVICE_ABI_VERSION_1},
};

static const LaiueModuleApiV1 api = {
    .structSize = sizeof(LaiueModuleApiV1),
    .abiVersion = LAIUE_MODULE_ABI_VERSION_1,
    .descriptor = {
        .structSize = sizeof(LaiueModuleDescriptorV1),
        .abiVersion = LAIUE_MODULE_ABI_VERSION_1,
        .id = LAIUE_RENDER_PROVIDER_ID,
        .version = "1.0.0",
        .providesServices = provides,
        .providesCount = sizeof(provides) / sizeof(provides[0]),
        .optionalServices = optionalServices,
        .optionalCount = sizeof(optionalServices) / sizeof(optionalServices[0]),
        .optionalMagic = LAIUE_MODULE_DESCRIPTOR_OPTIONAL_MAGIC,
    },
    .create = ModuleCreate,
    .start = ModuleStart,
    .stop = ModuleStop,
    .destroy = ModuleDestroy,
};

const LaiueModuleApiV1 *LaiueGraphicsGetStaticModuleApiV1(void)
{
    return &api;
}

const LaiueGraphicsServiceV1 *LaiueGraphicsGetStaticServiceV1(void)
{
    return &service;
}

#if !defined(LAIUE_STATIC)
LAIUE_MODULE_EXPORT const LaiueModuleApiV1 *LAIUE_MODULE_CALL LaiueModuleGetApiV1(void)
{
    return &api;
}
#endif
