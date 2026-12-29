#pragma once

#include "deadline/deadline.h"
#include "mod/module_api.h"

#define LAIUE_DEADLINE_SERVICE_NAME "laiue.deadline"
#define LAIUE_DEADLINE_SERVICE_ABI_VERSION_1 1u

typedef struct LaiueDeadlineServiceV1
{
    uint32_t structSize;
    uint32_t abiVersion;
    uint32_t (*init)(LaiueDeadlineQueueV1 *, LaiueDeadlineSlotV1 *, uint32_t);
    uint32_t (*arm)(LaiueDeadlineQueueV1 *, uint32_t, uint64_t);
    uint32_t (*cancel)(LaiueDeadlineQueueV1 *, uint32_t);
    uint32_t (*peek)(const LaiueDeadlineQueueV1 *, LaiueDeadlineEventV1 *);
    uint32_t (*popDue)(LaiueDeadlineQueueV1 *, uint64_t, LaiueDeadlineEventV1 *);
} LaiueDeadlineServiceV1;

LAIUE_DEADLINE_API const LaiueModuleApiV1 *LaiueDeadlineGetStaticModuleApiV1(void);
LAIUE_DEADLINE_API const LaiueDeadlineServiceV1 *LaiueDeadlineGetStaticServiceV1(void);
