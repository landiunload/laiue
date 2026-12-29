#pragma once

#include "channel/channel.h"
#include "mod/module_api.h"

#define LAIUE_CHANNEL_SERVICE_NAME "laiue.channel"
#define LAIUE_CHANNEL_SERVICE_ABI_VERSION_1 1u

typedef struct LaiueChannelServiceV1
{
    uint32_t structSize;
    uint32_t abiVersion;
    LaiueChannel *(*create)(uint32_t, uint32_t);
    void (*destroy)(LaiueChannel *);
    uint32_t (*write)(LaiueChannel *, const void *, uint32_t);
    uint32_t (*read)(LaiueChannel *, void *, uint32_t);
} LaiueChannelServiceV1;

LAIUE_CHANNEL_API const LaiueModuleApiV1 *LaiueChannelGetStaticModuleApiV1(void);
LAIUE_CHANNEL_API const LaiueChannelServiceV1 *LaiueChannelGetStaticServiceV1(void);
