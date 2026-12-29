#pragma once

#include "platform/system.h"
#if defined(LAIUE_NATIVE_ATOMICS) && defined(_MSC_VER)
#include <intrin.h>
#endif

/* Internal so an existing external platform adapter needs no new symbol. */
static inline uint32_t PlatformAtomicExchangeU32(volatile uint32_t *value, uint32_t desired)
{
#if defined(LAIUE_NATIVE_ATOMICS) && defined(_MSC_VER)
    return (uint32_t)_InterlockedExchange((volatile long *)value, (long)desired);
#elif defined(LAIUE_NATIVE_ATOMICS) && (defined(__GNUC__) || defined(__clang__))
    return __atomic_exchange_n(value, desired, __ATOMIC_ACQ_REL);
#else
    uint32_t previous = PlatformAtomicLoadU32Acquire(value);
    while (!PlatformAtomicCompareExchangeU32(value, &previous, desired))
    {
    }
    return previous;
#endif
}
