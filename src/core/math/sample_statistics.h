#pragma once

#include <stdint.h>

/* Internal to the latency and frame monitor modules. Both cap the number
 * of samples at 65536. The caller collects sum (modulo 2^64) and maximum
 * while copying samples, keeping carry checks off the common path. */
#define SAMPLE_STATISTICS_LIMIT 65536u

static inline uint64_t SampleMean(const uint64_t *values, uint32_t count, uint64_t sum,
                                  uint64_t maximum)
{
    if (maximum <= UINT64_MAX / SAMPLE_STATISTICS_LIMIT)
        return sum / count;
    uint64_t whole = 0u;
    uint64_t remainder = 0u;
    for (uint32_t i = 0u; i < count; ++i)
    {
        whole += values[i] / count;
        remainder += values[i] % count;
    }
    return whole + remainder / count;
}

/* Partition a private copy around rank. After unusually unbalanced splits,
 * bisect the value range to bound work even on hostile sample orders. */
static inline uint64_t SampleSelect(uint64_t *values, uint32_t count, uint32_t rank)
{
    uint32_t low = 0u;
    uint32_t high = count - 1u;
    uint32_t budget = 8u * count;
    while (low < high)
    {
        const uint32_t length = high - low + 1u;
        uint64_t pivot = values[low + (high - low) / 2u];
        if (length <= budget)
            budget -= length;
        else
        {
            budget = 0u;
            uint64_t minimum = pivot;
            uint64_t maximum = pivot;
            for (uint32_t i = low; i <= high; ++i)
            {
                if (values[i] < minimum)
                    minimum = values[i];
                if (values[i] > maximum)
                    maximum = values[i];
            }
            if (minimum == maximum)
                return minimum;
            pivot = minimum + (maximum - minimum) / 2u;
        }

        uint32_t left = low;
        uint32_t right = high;
        while (left <= right)
        {
            while (values[left] < pivot)
                ++left;
            while (values[right] > pivot)
                --right;
            if (left <= right)
            {
                const uint64_t swap = values[left];
                values[left] = values[right];
                values[right] = swap;
                ++left;
                if (right == 0u)
                    break;
                --right;
            }
        }
        if (rank <= right)
            high = right;
        else if (rank >= left)
            low = left;
        else
            break;
    }
    return values[rank];
}

/* Requests must be nondecreasing. Previously selected ranks and the
 * prefix below them are final. Only partition the remaining suffix. */
static inline uint64_t SamplePercentile(uint64_t *values, uint32_t count, uint32_t perMille,
                                        uint32_t *first, uint64_t maximum)
{
    const uint32_t rank = (count * perMille - 1u) / 1000u;
    if (rank == count - 1u)
        return maximum;
    if (rank < *first)
        return values[rank];
    const uint32_t start = *first;
    *first = rank + 1u;
    return SampleSelect(values + start, count - start, rank - start);
}
