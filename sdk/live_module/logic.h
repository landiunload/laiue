#pragma once

#include "mod/live_module.h"

/* The application owns this state across builds. Keep it free of pointers
 * into the dynamic library. */
typedef struct DemoState
{
    uint64_t ticks;
    int64_t position;
} DemoState;

typedef struct DemoLogic
{
    LaiueLiveServiceV1 live;
    void(LAIUE_MODULE_CALL *tick)(DemoState *state);
} DemoLogic;
