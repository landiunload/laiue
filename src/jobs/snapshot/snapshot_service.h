#pragma once

#include "snapshot/snapshot.h"
#include "mod/module_api.h"

#define LAIUE_SNAPSHOT_SERVICE_NAME "laiue.snapshot"
#define LAIUE_SNAPSHOT_SERVICE_ABI_VERSION_1 1u

typedef struct LaiueSnapshotServiceV1
{
    uint32_t structSize;
    uint32_t abiVersion;
    LaiueSnapshot *(*create)(uint32_t);
    void (*destroy)(LaiueSnapshot *);
    void *(*beginWrite)(LaiueSnapshot *);
    uint32_t (*publish)(LaiueSnapshot *);
    uint32_t (*cancel)(LaiueSnapshot *);
    const void *(*read)(LaiueSnapshot *, uint32_t *);
} LaiueSnapshotServiceV1;

LAIUE_SNAPSHOT_API const LaiueModuleApiV1 *LaiueSnapshotGetStaticModuleApiV1(void);
LAIUE_SNAPSHOT_API const LaiueSnapshotServiceV1 *LaiueSnapshotGetStaticServiceV1(void);
