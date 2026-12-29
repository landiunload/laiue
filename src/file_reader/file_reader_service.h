#pragma once

#include "api.h"
#include "mod/module_api.h"

#define LAIUE_FILE_READER_SERVICE_NAME "laiue.file_reader"
#define LAIUE_FILE_READER_SERVICE_ABI_VERSION_1 1u

/* One owner per handle. Keep the provider loaded until close. The file
 * must remain unchanged, including while bytes are cached. UTF-8 paths
 * name regular files. The final component cannot be a link.
 * open returns NULL and zeros sizeBytes on failure. A zero capacity
 * requests direct reads. readAt returns nonzero for a complete read only,
 * including an empty read through EOF. Discard output on failure.
 * The readAt and close signatures also fit AudioStreamDescription. */
typedef struct LaiueFileReaderServiceV1
{
    uint32_t structSize;
    uint32_t abiVersion;
    void *(*open)(const char *path, uint32_t capacity, uint64_t *sizeBytes);
    uint32_t (*readAt)(void *handle, uint64_t offset, void *bytes, uint32_t count);
    void (*close)(void *handle);
} LaiueFileReaderServiceV1;

LAIUE_FILE_READER_API const LaiueModuleApiV1 *LaiueFileReaderGetStaticModuleApiV1(void);
LAIUE_FILE_READER_API const LaiueFileReaderServiceV1 *LaiueFileReaderGetStaticServiceV1(void);
