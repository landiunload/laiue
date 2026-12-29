#pragma once

#include "test_runtime.h"

static inline void BenchmarkColumn(uint64_t value)
{
    char text[22];
    uint32_t start = sizeof(text) - 1u;
    text[start] = '\0';
    do
    {
        text[--start] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value);
    text[--start] = ',';
    LaiueTestRuntimeWrite(text + start);
}
