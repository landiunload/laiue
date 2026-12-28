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
    uint32_t presented;
    bool paced;
} PresentClock;

// Start the idle timeout when the caller can actually submit another frame.
// On paced outputs exclude the queue stall from the next render interval too.
static inline int64_t PresentClockReady(PresentClock *clock, int64_t submitted, int64_t ready)
{
    if (ready <= submitted)
        return submitted;
    if (clock->paced)
        clock->previous = ready;
    return ready;
}

static inline bool PresentClockEarly(PresentClock *clock, int64_t now, int64_t sync,
                                     uint32_t refresh, uint32_t presented)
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
        const uint32_t advanced = presented - clock->presented;
        clock->paced = count == 1 && advanced > 0 && advanced <= 2;
        clock->presented = presented;
        clock->period =
            clock->sync > 0 && count > 0 && count <= 4 ? (sync - clock->sync) / count : 0;
        clock->sync = sync;
        clock->refresh = refresh;
    }
    const int64_t elapsed = now - clock->previous;
    clock->previous = now;
    const int64_t period = clock->period;
    const int64_t age = now - sync;
    if (period <= 0 || elapsed <= 0 || elapsed >= period / 10 || age / period >= 3)
        return false;

    // When DXGI advances at the display cadence, presenting too early can
    // stall the command ring until refresh. Keep three fast frames in reserve,
    // bounded by 1/8 and 1/4 of a refresh. Keep the full margin on stale data
    // and when the compositor skips through multiple presents per refresh.
    int64_t margin = period / 4;
    if (clock->paced && age < period && elapsed * 3 < margin)
        margin = elapsed * 3 < period / 8 ? period / 8 : elapsed * 3;
    return age % period < period - margin;
}
