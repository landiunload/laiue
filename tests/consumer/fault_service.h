#pragma once
#include <stdint.h>

#define FAULT_SERVICE "test.counter"

typedef struct CounterService
{
    uint32_t structSize, abiVersion;
    uint32_t (*next)(uint8_t command);
} CounterService;
