#pragma once

// One day fits both millisecond timeouts and the Win32 100 ns timer.
static inline double WindowDeferSeconds(double seconds)
{
    if (!(seconds >= 0.0))
        return -1.0;
    return seconds > 86400.0 ? 86400.0 : seconds;
}

// Preserve the poll and infinite-wait sentinels. Only positive deadlines
// need rounding to a future millisecond.
static inline int WindowDeferMilliseconds(double seconds)
{
    const double limited = WindowDeferSeconds(seconds);
    return limited > 0.0 ? (int)(limited * 1000.0) + 1 : (int)limited;
}
