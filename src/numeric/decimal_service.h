#pragma once

#include "api.h"
#include <stdint.h>

#define LAIUE_DECIMAL_SERVICE_NAME "laiue.numeric.decimal"
#define LAIUE_DECIMAL_SERVICE_ABI_VERSION_1 1u

/* Parse [-]digits[.digits] in an ASCII span, without a locale or rounding.
 * The result is the signed count of units of 10^-scale (scale 0..18).
 * Reject excess fractional digits, invalid syntax and overflow. On failure
 * return zero and leave the output unchanged. */
LAIUE_NUMERIC_API uint32_t LaiueDecimalTryParseI64(const char *text, uint32_t length,
                                                   uint32_t scale, int64_t *outUnits);

typedef struct LaiueDecimalServiceV1
{
    uint32_t structSize;
    uint32_t abiVersion;
    uint32_t (*tryParseI64)(const char *text, uint32_t length, uint32_t scale, int64_t *outUnits);
} LaiueDecimalServiceV1;
