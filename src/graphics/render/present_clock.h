#pragma once

#include <stdbool.h>
#include <stdint.h>

static inline bool PresentClockMailbox(char option, bool visible, bool vsync)
{
    return option != '0' && visible && !vsync;
}

static inline bool PresentClockIdle(int64_t pending, int64_t now, int64_t delay)
{
    return pending > 0 && now - pending >= delay;
}

// All timestamps use the same performance counter. An empty clock never defers.
typedef struct PresentClock
{
    int64_t sync;
    int64_t period;
    int64_t previous;
    uint32_t refresh;
} PresentClock;

static inline bool PresentClockEarly(PresentClock *clock, int64_t now, int64_t sync,
                                     uint32_t refresh)
{
    if (sync <= 0 || sync > now || sync < clock->sync || now < clock->previous)
    {
        *clock = (PresentClock){0};
        return false;
    }

    // DXGI may repeat a sample or omit refreshes. The counter wraps at 32 bits.
    if (sync != clock->sync || refresh != clock->refresh)
    {
        const uint32_t count = refresh - clock->refresh;
        clock->period =
            clock->sync > 0 && count > 0 && count <= 4 ? (sync - clock->sync) / count : 0;
        clock->sync = sync;
        clock->refresh = refresh;
    }
    const int64_t elapsed = now - clock->previous;
    clock->previous = now;
    const int64_t period = clock->period;
    // Only coalesce when many frames fit in a refresh. Leave the final quarter
    // open for GPU completion and the compositor's sampling deadline.
    const int64_t age = now - sync;
    return period > 0 && elapsed > 0 && elapsed < period / 10 && age / period < 3 &&
           age % period < period - period / 4;
}
