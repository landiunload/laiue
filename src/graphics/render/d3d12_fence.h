#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <windows.h>
#include <d3d12.h>

static inline bool WaitForD3D12Fence(ID3D12Fence *fence, HANDLE event, UINT64 target, DWORD timeout,
                                     bool *waited)
{
    UINT64 completed = ID3D12Fence_GetCompletedValue(fence);
    if (waited != NULL)
        *waited = completed < target;
    if (completed >= target)
        return completed != UINT64_MAX;
    if (FAILED(ID3D12Fence_SetEventOnCompletion(fence, target, event)))
        return false;

    // A timed-out readback leaves its registration armed. Its late signal
    // can wake this wait before the allocator or upload slot is safe.
    const ULONGLONG start = timeout == INFINITE ? 0 : GetTickCount64();
    DWORD remaining = timeout;
    while (WaitForSingleObject(event, remaining) == WAIT_OBJECT_0)
    {
        completed = ID3D12Fence_GetCompletedValue(fence);
        if (completed >= target)
            return completed != UINT64_MAX;
        if (timeout != INFINITE)
        {
            const ULONGLONG elapsed = GetTickCount64() - start;
            if (elapsed >= timeout)
                return false;
            remaining = timeout - (DWORD)elapsed;
        }
    }
    return false;
}
