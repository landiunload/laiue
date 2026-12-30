#include "file_reader/file_reader_service.h"
#include "mod/static_service.h"
#include "platform/file_source.h"

static void *Open(const char *path, uint32_t capacity, uint64_t *sizeBytes)
{
    if (!sizeBytes)
        return NULL;
    bool outOfMemory;
    PlatformFileSource *file = PlatformFileSourceOpen(path, capacity, &outOfMemory);
    *sizeBytes = file ? file->window.sizeBytes : 0u;
    return file;
}

/* General file clients can request arbitrary block sizes. Leave the
 * audio decoder's own access pattern and contiguous views unchanged. */
static uint32_t ReadAt(void *context, uint64_t offset, void *bytes, uint32_t count)
{
    PlatformFileSource *source = context;
    return source && LaiueReadWindowReadAtEx(&source->window, offset, bytes, count, true);
}

static const LaiueFileReaderServiceV1 service = {
    .structSize = sizeof(LaiueFileReaderServiceV1),
    .abiVersion = LAIUE_FILE_READER_SERVICE_ABI_VERSION_1,
    .open = Open,
    .readAt = ReadAt,
    .close = PlatformFileSourceClose,
};

static uint32_t ModuleCreate(const LaiueModuleHostV1 *host, void **outContext)
{
    return PublishStaticService(host, outContext, LAIUE_FILE_READER_SERVICE_NAME,
                                LAIUE_FILE_READER_SERVICE_ABI_VERSION_1, &service, sizeof(service));
}

static const char *const provides[] = {LAIUE_FILE_READER_SERVICE_NAME};
static const LaiueModuleApiV1 api = {
    .structSize = sizeof(LaiueModuleApiV1),
    .abiVersion = LAIUE_MODULE_ABI_VERSION_1,
    .descriptor =
        {
            .structSize = sizeof(LaiueModuleDescriptorV1),
            .abiVersion = LAIUE_MODULE_ABI_VERSION_1,
            .id = LAIUE_FILE_READER_SERVICE_NAME,
            .version = "1.0.0",
            .providesServices = provides,
            .providesCount = 1u,
        },
    .create = ModuleCreate,
    .destroy = DestroyStaticService,
};

const LaiueFileReaderServiceV1 *LaiueFileReaderGetStaticServiceV1(void)
{
    return &service;
}

const LaiueModuleApiV1 *LaiueFileReaderGetStaticModuleApiV1(void)
{
    return &api;
}

#if !defined(LAIUE_STATIC)
LAIUE_MODULE_EXPORT const LaiueModuleApiV1 *LAIUE_MODULE_CALL LaiueModuleGetApiV1(void)
{
    return &api;
}
#endif
