#pragma once

#include "numeric/decimal_service.h"

/* Independent base-2^32 reference for generated, valid decimal spans. */
static inline LaiueUInt128 ReferenceUInt128(const char *text, uint32_t length)
{
    uint32_t words[4] = {0};
    for (uint32_t i = 0u; i < length; ++i)
    {
        uint64_t carry = (uint32_t)(text[i] - '0');
        for (uint32_t k = 0u; k < 4u; ++k)
        {
            carry += (uint64_t)words[k] * 10u;
            words[k] = (uint32_t)carry;
            carry >>= 32u;
        }
    }
    return (LaiueUInt128){((uint64_t)words[3] << 32u) | words[2],
                          ((uint64_t)words[1] << 32u) | words[0]};
}
