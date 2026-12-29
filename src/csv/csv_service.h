#pragma once

#include "csv/csv.h"
#include "mod/module_api.h"

#define LAIUE_CSV_SERVICE_NAME "laiue.csv"
#define LAIUE_CSV_SERVICE_ABI_VERSION_1 1u

typedef struct LaiueCsvServiceV1
{
    uint32_t structSize;
    uint32_t abiVersion;
    uint32_t (*init)(LaiueCsvParserV1 *, char, char *, uint32_t, LaiueCsvFieldV1 *, uint32_t,
                     LaiueCsvRowFn, void *);
    uint32_t (*feed)(LaiueCsvParserV1 *, const void *, size_t);
    uint32_t (*finish)(LaiueCsvParserV1 *);
} LaiueCsvServiceV1;

LAIUE_CSV_API const LaiueModuleApiV1 *LaiueCsvGetStaticModuleApiV1(void);
LAIUE_CSV_API const LaiueCsvServiceV1 *LaiueCsvGetStaticServiceV1(void);
