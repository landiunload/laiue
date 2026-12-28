#pragma once

#include "render/renderer.h"

// First member of each backend's private Renderer. Only the backend kind is
// immutable. Read frame state on the same thread that owns the device.
// C permits conversion between a struct pointer and its first member pointer.
typedef struct RendererHeader
{
    RendererBackendKind backend;
    bool slotWaited;
    bool presentDeferred;
    // Состояние кеша конвейеров; ведёт его бэкенд, читает общий код.
    RendererPipelineCacheStatusV1 pipelineCache;
} RendererHeader;
