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

typedef struct LaiueUInt128
{
    uint64_t hi;
    uint64_t lo;
} LaiueUInt128;

#define LAIUE_UINT128_TEXT_CAPACITY 40u

/* Canonical ASCII span: "0" or [1-9][0-9]*. Try functions return 1 for
 * success, 0 on invalid input or overflow. All failures preserve output.
 * Format writes a terminating NUL and returns the digit count, or zero. */
LAIUE_NUMERIC_API uint32_t LaiueUInt128TryParse(const char *text, uint32_t length,
                                                LaiueUInt128 *out);
LAIUE_NUMERIC_API uint32_t LaiueUInt128Format(LaiueUInt128 value, char *out, uint32_t capacity);
LAIUE_NUMERIC_API uint32_t LaiueUInt128TryAdd(LaiueUInt128 a, LaiueUInt128 b, LaiueUInt128 *out);
LAIUE_NUMERIC_API uint32_t LaiueUInt128TrySub(LaiueUInt128 a, LaiueUInt128 b, LaiueUInt128 *out);
LAIUE_NUMERIC_API int32_t LaiueUInt128Compare(LaiueUInt128 a, LaiueUInt128 b);

/* Exact floor(a*b/divisor) with a full-width product. Return 0 for zero
 * divisor, quotient overflow or NULL output. Failure preserves *out. */
LAIUE_NUMERIC_API uint32_t LaiueUInt64TryMulDivFloor(uint64_t a, uint64_t b, uint64_t divisor,
                                                     uint64_t *out);

typedef struct LaiueDecimalServiceV1
{
    uint32_t structSize;
    uint32_t abiVersion;
    uint32_t (*tryParseI64)(const char *text, uint32_t length, uint32_t scale, int64_t *outUnits);
    /* Optional V1 extension. Check structSize before accessing these fields. */
    uint32_t (*tryParseU128)(const char *text, uint32_t length, LaiueUInt128 *out);
    uint32_t (*formatU128)(LaiueUInt128 value, char *out, uint32_t capacity);
    uint32_t (*tryAddU128)(LaiueUInt128 a, LaiueUInt128 b, LaiueUInt128 *out);
    uint32_t (*trySubU128)(LaiueUInt128 a, LaiueUInt128 b, LaiueUInt128 *out);
    int32_t (*compareU128)(LaiueUInt128 a, LaiueUInt128 b);
    uint32_t (*tryMulDivFloorU64)(uint64_t a, uint64_t b, uint64_t divisor, uint64_t *out);
} LaiueDecimalServiceV1;

#define LAIUE_DECIMAL_HAS_MULDIV_U64 1
