#pragma once

#include "json/json.h"
#include "mod/module_api.h"

#define LAIUE_JSON_SERVICE_NAME "laiue.json"
#define LAIUE_JSON_SERVICE_ABI_VERSION_1 1u

typedef struct LaiueJsonServiceV1
{
    uint32_t structSize;
    uint32_t abiVersion;
    uint32_t (*init)(LaiueJsonWriterV1 *, char *, size_t);
    uint32_t (*beginObject)(LaiueJsonWriterV1 *);
    uint32_t (*beginArray)(LaiueJsonWriterV1 *);
    uint32_t (*end)(LaiueJsonWriterV1 *);
    uint32_t (*key)(LaiueJsonWriterV1 *, const char *, size_t);
    uint32_t (*string)(LaiueJsonWriterV1 *, const char *, size_t);
    uint32_t (*boolean)(LaiueJsonWriterV1 *, bool);
    uint32_t (*nullValue)(LaiueJsonWriterV1 *);
    uint32_t (*i64)(LaiueJsonWriterV1 *, int64_t);
    uint32_t (*u64)(LaiueJsonWriterV1 *, uint64_t);
    uint32_t (*number)(LaiueJsonWriterV1 *, const char *, size_t);
    uint32_t (*finish)(LaiueJsonWriterV1 *, size_t *);
    /* Optional V1 extension. */
    uint32_t (*read)(const char *, size_t, char *, size_t, LaiueJsonVisitFn, void *, size_t *);
} LaiueJsonServiceV1;

#define LAIUE_JSON_SERVICE_V1_WRITER_SIZE ((uint32_t)offsetof(LaiueJsonServiceV1, read))
#define LAIUE_JSON_SERVICE_V1_READER_SIZE                                                          \
    (LAIUE_JSON_SERVICE_V1_WRITER_SIZE + (uint32_t)sizeof(((LaiueJsonServiceV1 *)0)->read))

static inline bool LaiueJsonServiceV1HasReader(const LaiueJsonServiceV1 *api, uint32_t tableSize)
{
    return api && tableSize >= LAIUE_JSON_SERVICE_V1_READER_SIZE &&
           api->structSize >= LAIUE_JSON_SERVICE_V1_READER_SIZE &&
           api->abiVersion == LAIUE_JSON_SERVICE_ABI_VERSION_1 && api->read;
}

LAIUE_JSON_API const LaiueModuleApiV1 *LaiueJsonGetStaticModuleApiV1(void);
LAIUE_JSON_API const LaiueJsonServiceV1 *LaiueJsonGetStaticServiceV1(void);
