#include "content/content_service.h"
#include "mod/module_host.h"
#include "platform/system.h"
#include "test_runtime.h"

#include <stdbool.h>

#if defined(_WIN32)
#define CONTENT_PROVIDER_NAME L"laiue_content.dll"
#elif defined(__APPLE__)
#define CONTENT_PROVIDER_NAME L"liblaiue_content.dylib"
#else
#define CONTENT_PROVIDER_NAME L"liblaiue_content.so"
#endif

static void Expect(bool condition, const char *message)
{
    if (!condition)
    {
        LaiueTestRuntimeWrite(message);
        LaiueTestRuntimeWrite("\n");
        LaiueTestRuntimeExit(1);
    }
}
static bool Join(wchar_t output[LAIUE_PLATFORM_PATH_CAPACITY],
                 const wchar_t *root, const wchar_t *name)
{
    uint32_t index = 0u;
    while (root[index] != L'\0' && index + 1u < LAIUE_PLATFORM_PATH_CAPACITY)
    {
        output[index] = root[index];
        ++index;
    }
    if (root[index] != L'\0')
        return false;
    if (index != 0u && output[index - 1u] != L'/' && output[index - 1u] != L'\\')
        output[index++] = L'/';
    uint32_t nameIndex = 0u;
    while (name[nameIndex] != L'\0' && index + 1u < LAIUE_PLATFORM_PATH_CAPACITY)
        output[index++] = name[nameIndex++];
    if (name[nameIndex] != L'\0')
        return false;
    output[index] = L'\0';
    return true;
}

static void TestLoader(const LaiueContentServiceV1 *content)
{
    Expect(LAIUE_CONTENT_SERVICE_HAS_LOADER_V1(content),
           "content service exposes background loading");
    LaiueContentServiceV1 table = *content;
    const LaiueContentServiceV1 *provider = &table;
    table.structSize = LAIUE_CONTENT_SERVICE_V1_LEGACY_SIZE;
    Expect(!LAIUE_CONTENT_SERVICE_HAS_LOADER_V1(provider), "legacy table has no loader");
    table.structSize = LAIUE_CONTENT_SERVICE_V1_LOADER_SIZE;
    table.releaseLoad = NULL;
    Expect(!LAIUE_CONTENT_SERVICE_HAS_LOADER_V1(provider), "reject incomplete loader table");
    const wchar_t *base = L"content_module_loader_test";
    const wchar_t *packs = L"content_module_loader_test/textures";
    const wchar_t *pack = L"content_module_loader_test/textures/UI.ltp";
    const wchar_t *file = L"content_module_loader_test/textures/UI.ltp/icon.lt";
    static const uint8_t icon[] = {7u, 0u, 255u};
    Expect(!PlatformPathExists(base) && PlatformCreateDirectory(base) &&
               PlatformCreateDirectory(packs) && PlatformCreateDirectory(pack) &&
               PlatformWriteEntireFile(file, icon, sizeof(icon)),
           "create private texture pack");
    LaiueContentCatalog *catalog = content->createCatalog(base);
    Expect(catalog != NULL, "create loader catalog");
    LaiueContentLoader *loader = content->createLoader(catalog, 1u, sizeof(icon));
    Expect(loader != NULL, "create reader through provider");
    content->destroyCatalog(catalog);
    uint64_t ticket;
    Expect(content->requestLoad(loader, LAIUE_CONTENT_TEXTURE_PACK, L"UI.ltp", L"icon.lt", 1u,
                                &ticket) == LAIUE_CONTENT_LOAD_OK,
           "queue packed resource");
    const uint8_t *bytes;
    uint64_t size;
    uint32_t status;
    do
    {
        status = content->pollLoad(loader, ticket, &bytes, &size);
        if (status == LAIUE_CONTENT_LOAD_PENDING)
            PlatformSleepMilliseconds(1u);
    } while (status == LAIUE_CONTENT_LOAD_PENDING);
    Expect(status == LAIUE_CONTENT_LOAD_OK && size == sizeof(icon) && bytes && bytes[0] == 7u &&
               bytes[1] == 0u && bytes[2] == 255u,
           "real background read survives catalog destruction");
    Expect(content->releaseLoad(loader, ticket) == LAIUE_CONTENT_LOAD_OK,
           "release resource before unloading provider");
    content->destroyLoader(loader);
    Expect(PlatformDeleteFile(file) && PlatformRemoveDirectory(pack) &&
               PlatformRemoveDirectory(packs) && PlatformRemoveDirectory(base),
           "remove texture pack after reader teardown");
}

LAIUE_TEST_ENTRY(ContentModuleTestEntryPoint)
{
    static wchar_t directory[LAIUE_PLATFORM_PATH_CAPACITY];
    static wchar_t providerPath[LAIUE_PLATFORM_PATH_CAPACITY];
    static wchar_t root[LAIUE_CONTENT_PATH_CAPACITY];
    static LaiueModuleHostConfigV1 config;
    static LaiueModuleDiagnostic diagnostic;

    Expect(PlatformExecutableDirectory(directory, LAIUE_PLATFORM_PATH_CAPACITY),
           "content test executable directory is available");
    Expect(Join(providerPath, directory, CONTENT_PROVIDER_NAME),
           "content provider path fits");

    LaiueModuleHostConfigInitialize(&config);
    LaiueModuleHost *host = LaiueModuleHostCreate(&config, &diagnostic);
    Expect(host != NULL, "content module host creates");

    LaiueModuleBinaryV1 binary = {providerPath, 0u, NULL};
    Expect(LaiueModuleHostLoad(host, &binary, 1u, &diagnostic) == LAIUE_MODULE_OK,
           diagnostic.message);

    uint32_t version = 0u;
    uint32_t size = 0u;
    const LaiueContentServiceV1 *content =
        (const LaiueContentServiceV1 *)LaiueModuleHostQueryService(
            host, LAIUE_CONTENT_SERVICE_NAME, LAIUE_CONTENT_SERVICE_ABI_VERSION_1,
            LAIUE_CONTENT_SERVICE_V1_LEGACY_SIZE, &version, &size);
    Expect(content != NULL && version == LAIUE_CONTENT_SERVICE_ABI_VERSION_1 &&
               size >= LAIUE_CONTENT_SERVICE_V1_LOADER_SIZE && content->createCatalog != NULL &&
               content->getRoot != NULL && content->destroyCatalog != NULL,
           "content service table is published");

    LaiueContentCatalog *catalog = content->createCatalog(NULL);
    Expect(catalog != NULL, "content service creates an explicit catalog");
    Expect(content->getRoot(catalog, root, LAIUE_CONTENT_PATH_CAPACITY) != 0u,
           "content service exposes the catalog root");
    content->destroyCatalog(catalog);
    TestLoader(content);

    LaiueModuleHostUnloadAll(host);
    Expect(LaiueModuleHostQueryService(host, LAIUE_CONTENT_SERVICE_NAME, 1u, 1u,
                                       NULL, NULL) == NULL,
           "content service disappears after unload");
    LaiueModuleHostDestroy(host);
    LAIUE_TEST_SUCCESS();
}
