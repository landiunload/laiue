#include "numeric/decimal_service.h"

#include <stdbool.h>
#include <stddef.h>

uint32_t LaiueDecimalTryParseI64(const char *text, uint32_t length, uint32_t scale,
                                 int64_t *outUnits)
{
    if (text == NULL || outUnits == NULL || length == 0u || scale > 18u)
        return 0u;
    const bool negative = text[0] == '-';
    const uint32_t first = negative ? 1u : 0u;
    if (first == length)
        return 0u;
    const uint64_t limit = (uint64_t)INT64_MAX + (negative ? 1u : 0u);
    uint64_t magnitude = 0u;
    bool fraction = false;
    uint32_t remaining = scale;
    for (uint32_t i = first; i < length; ++i)
    {
        const char c = text[i];
        if (c == '.' && !fraction && i != first && i + 1u < length)
        {
            fraction = true;
            continue;
        }
        if (c < '0' || c > '9' || (fraction && remaining == 0u))
            return 0u;
        if (fraction)
            --remaining;
        const uint32_t digit = (uint32_t)(c - '0');
        // Both signed limits have the same prefix before the final digit.
        const uint64_t cutoff = (uint64_t)INT64_MAX / 10u;
        if (magnitude >= cutoff && (magnitude > cutoff || digit > limit % 10u))
            return 0u;
        magnitude = magnitude * 10u + digit;
    }
    while (remaining != 0u)
    {
        if (magnitude > limit / 10u)
            return 0u;
        magnitude *= 10u;
        --remaining;
    }
    if (magnitude > (uint64_t)INT64_MAX)
        *outUnits = INT64_MIN;
    else
        *outUnits = negative ? -(int64_t)magnitude : (int64_t)magnitude;
    return 1u;
}
