#pragma once

#include <stddef.h>

#include "kv/kv.h"

#define LAIUE_KV_SERVICE_NAME "laiue.kv"
#define LAIUE_KV_SERVICE_ABI_VERSION_1 1u

typedef struct LaiueKvServiceV1
{
    uint32_t structSize;
    uint32_t abiVersion;
    uint32_t (*create)(const LaiueJournalServiceV1 *, const char *, LaiueKv **);
    uint32_t (*open)(const LaiueJournalServiceV1 *, const char *, uint64_t, LaiueKv **);
    void (*close)(LaiueKv *);
    uint64_t (*sequence)(const LaiueKv *);
    uint32_t (*get)(const LaiueKv *, LaiueKvSlice, LaiueKvSlice *, uint64_t *);
    uint32_t (*visit)(LaiueKv *, LaiueKvSlice, LaiueKvVisitor, void *);
    uint32_t (*commit)(LaiueKv *, uint64_t, const LaiueKvMutation *, uint32_t);
    /* Optional snapshot extension. Check structSize before accessing. */
    uint32_t (*capture)(LaiueKv *, uint64_t, LaiueJournalSnapshot **);
} LaiueKvServiceV1;

#define LAIUE_KV_SERVICE_V1_BASE_SIZE ((uint32_t)offsetof(LaiueKvServiceV1, capture))

LAIUE_KV_API const LaiueKvServiceV1 *LaiueKvGetStaticServiceV1(void);
LAIUE_KV_API const LaiueModuleApiV1 *LaiueKvGetStaticModuleApiV1(void);
