#pragma once

/* Asset/content catalog provider. Pack formats remain an implementation
 * detail; applications receive only an opaque catalog and bounded path API. */

#include "api.h"
#include "content/content_catalog.h"
#include "content/content_loader.h"
#include "mod/module_api.h"

#include <stddef.h>
#include <stdint.h>

#define LAIUE_CONTENT_SERVICE_ABI_VERSION_1 1u
#define LAIUE_CONTENT_SERVICE_NAME "laiue.assets"

typedef LaiueContentCatalog *(*LaiueContentCreateCatalogFn)(const wchar_t *rootDirectory);
typedef void (*LaiueContentDestroyCatalogFn)(LaiueContentCatalog *catalog);
typedef uint32_t (*LaiueContentGetRootFn)(
    LaiueContentCatalog *catalog, wchar_t *destination, uint32_t capacity);
typedef uint32_t (*LaiueContentSetActivePackFn)(
    LaiueContentCatalog *catalog, uint32_t type, const wchar_t *name);
typedef uint32_t (*LaiueContentGetActivePackFn)(
    LaiueContentCatalog *catalog, uint32_t type, wchar_t *destination, uint32_t capacity);
typedef uint32_t (*LaiueContentBuildPathFn)(
    LaiueContentCatalog *catalog, uint32_t type, const wchar_t *name,
    const wchar_t *childName, wchar_t *destination, uint32_t capacity);
typedef uint32_t (*LaiueContentBuildResourcePathFn)(
    LaiueContentCatalog *catalog, uint32_t type, const wchar_t *name,
    const wchar_t *resourcePath, const wchar_t *extension,
    wchar_t *destination, uint32_t capacity);
typedef uint32_t (*LaiueContentEnumerateFn)(
    LaiueContentCatalog *catalog, uint32_t type, LaiueContentList *outList);
typedef void (*LaiueContentListReleaseFn)(LaiueContentList *list);
typedef uint32_t (*LaiueContentOrderFormatsFn)(
    LaiueContentCatalog *catalog, uint32_t type, const wchar_t *const *defaults,
    uint32_t defaultCount, const wchar_t **outOrder, uint32_t capacity);
typedef uint32_t (*LaiueContentNameIsSafeFn)(const wchar_t *name);
typedef uint32_t (*LaiueContentPathIsSafeFn)(const wchar_t *path);
typedef LaiueContentCatalog *(*LaiueContentDefaultCatalogFn)(void);

typedef struct LaiueContentServiceV1
{
    uint32_t structSize;
    uint32_t abiVersion;
    LaiueContentCreateCatalogFn createCatalog;
    LaiueContentDestroyCatalogFn destroyCatalog;
    LaiueContentGetRootFn getRoot;
    LaiueContentSetActivePackFn setActivePack;
    LaiueContentGetActivePackFn getActivePack;
    LaiueContentBuildPathFn buildPath;
    LaiueContentBuildResourcePathFn buildResourcePath;
    LaiueContentEnumerateFn enumerate;
    LaiueContentListReleaseFn releaseList;
    LaiueContentOrderFormatsFn orderFormats;
    LaiueContentNameIsSafeFn nameIsSafe;
    LaiueContentPathIsSafeFn pathIsSafe;
    LaiueContentDefaultCatalogFn defaultCatalog;
    uintptr_t reserved[8];
    /* Optional tail, see LAIUE_CONTENT_SERVICE_V1_LOADER_SIZE. */
    LaiueContentLoader *(*createLoader)(LaiueContentCatalog *, uint32_t, uint64_t);
    void (*destroyLoader)(LaiueContentLoader *);
    uint32_t (*requestLoad)(LaiueContentLoader *, uint32_t, const wchar_t *, const wchar_t *,
                            uint32_t, uint64_t *);
    uint32_t (*pollLoad)(LaiueContentLoader *, uint64_t, const uint8_t **, uint64_t *);
    uint32_t (*releaseLoad)(LaiueContentLoader *, uint64_t);
} LaiueContentServiceV1;

#define LAIUE_CONTENT_SERVICE_V1_LEGACY_SIZE                                                       \
    ((uint32_t)offsetof(LaiueContentServiceV1, createLoader))
#define LAIUE_CONTENT_SERVICE_V1_LOADER_SIZE                                                       \
    ((uint32_t)(offsetof(LaiueContentServiceV1, releaseLoad) +                                     \
                sizeof(((LaiueContentServiceV1 *)0)->releaseLoad)))
#define LAIUE_CONTENT_SERVICE_HAS_LOADER_V1(service)                                               \
    ((service) != NULL && (service)->structSize >= LAIUE_CONTENT_SERVICE_V1_LOADER_SIZE &&         \
     (service)->createLoader != NULL && (service)->destroyLoader != NULL &&                        \
     (service)->requestLoad != NULL && (service)->pollLoad != NULL &&                              \
     (service)->releaseLoad != NULL)

LAIUE_CONTENT_API const LaiueModuleApiV1 *LaiueContentGetStaticModuleApiV1(void);
LAIUE_CONTENT_API const LaiueContentServiceV1 *LaiueContentGetStaticServiceV1(void);
