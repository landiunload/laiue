/* Exercise the public text loaders, including validation and conversion of paths.
 * Both the input construction and the caller-owned storage are outside the timer. */
#include "benchmark_csv.h"
#include "mod/module_manifest.h"
#include "mod/module_profile.h"
#include "platform/system.h"

#include <string.h>

static LaiueModuleProfileStorageV1 profile;
static LaiueModuleManifestStorageV1 manifest;
static char text[8192];

static void Measure(const char *scenario, bool isProfile, const char *header, size_t headerSize,
                    const char *item, size_t itemSize, uint32_t count, uint32_t iterations)
{
    size_t bytes = headerSize;
    memcpy(text, header, bytes);
    for (uint32_t i = 0u; i < count; ++i)
    {
        if (itemSize > sizeof(text) - bytes)
            LaiueTestRuntimeExit(1);
        memcpy(text + bytes, item, itemSize);
        /* Distinct paths and service names, even in a full profile. */
        char *id = text + bytes + (isProfile ? sizeof("\r\n module = ") : sizeof(", ")) - 1u;
        id[0] = (char)('a' + i / 26u);
        id[1] = (char)('a' + i % 26u);
        bytes += itemSize;
    }
    uint64_t checksum = 0u;
    const uint64_t start = PlatformMonotonicNanoseconds();
    for (uint32_t i = 0u; i < iterations; ++i)
    {
        if (isProfile)
        {
            if (LaiueModuleProfileParseTextV1(text, (uint32_t)bytes, &profile, NULL) !=
                    LAIUE_MODULE_OK ||
                profile.profile.binaryCount != count)
                LaiueTestRuntimeExit(2);
            const LaiueModuleBinaryV1 *last = &profile.profile.binaries[count - 1u];
            if (last->path[1] != (wchar_t)('a' + (count - 1u) % 26u) ||
                last->flags != LAIUE_MODULE_BINARY_OPTIONAL)
                LaiueTestRuntimeExit(4);
            checksum += (uint64_t)last->path[0] + last->flags + profile.profile.binaryCount;
        }
        else
        {
            if (LaiueModuleManifestParseTextV1(text, (uint32_t)bytes, &manifest, NULL) !=
                    LAIUE_MODULE_OK ||
                manifest.manifest.requiresCount != count + 1u)
                LaiueTestRuntimeExit(3);
            const uint32_t version = manifest.manifest.requiresServices[count].minimumVersion;
            if (version != (count ? 12345u : 1u))
                LaiueTestRuntimeExit(5);
            checksum += (uint64_t)version + manifest.manifest.requiresCount;
        }
    }
    const uint64_t elapsed = PlatformMonotonicNanoseconds() - start;
    LaiueTestRuntimeWrite(scenario);
    BenchmarkColumn(bytes);
    BenchmarkColumn(isProfile ? sizeof(profile) : sizeof(manifest));
    BenchmarkColumn(iterations);
    BenchmarkColumn(elapsed);
    BenchmarkColumn(checksum);
    LaiueTestRuntimeWrite("\n");
}

LAIUE_TEST_ENTRY(ConfigBenchmarkEntryPoint)
{
    static const char module[] = "LAIUE MODULE 1\nid=demo\nauthor=demo\nversion=1.0\n"
                                 "platform=local\nbinary=demo.dll\nrequires=core:1";
    static const char requirement[] = ", example.graphics.device:12345";
    static const char app[] = "LAIUE PROFILE 1\r\n# selected by the application\r\nflags = partial";
    static const char path[] = "\r\n module = packages/demo.dll optional";
    LaiueTestRuntimeWrite("scenario,input_bytes,storage_bytes,iterations,ns,checksum\n");
    Measure("manifest_one", false, module, sizeof(module) - 1u, requirement,
            sizeof(requirement) - 1u, 0u, 30000u);
    Measure("manifest_many", false, module, sizeof(module) - 1u, requirement,
            sizeof(requirement) - 1u, 127u, 2000u);
    Measure("profile_one", true, app, sizeof(app) - 1u, path, sizeof(path) - 1u, 1u, 20000u);
    Measure("profile_many", true, app, sizeof(app) - 1u, path, sizeof(path) - 1u, 64u, 4000u);
    LAIUE_TEST_SUCCESS();
}
