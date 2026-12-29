#include "mod/module_manifest.h"
#include "mod/module_profile.h"
#include "test_runtime.h"

#include <stddef.h>
#include <stdbool.h>
#include <string.h>

#define MINIMAL_MANIFEST                                                                           \
    "LAIUE MODULE 1\nid=demo\nauthor=test\nversion=1\nplatform=local\nbinary=demo.dll"

static void Expect(bool condition, const char *message)
{
    if (!condition)
    {
        LaiueTestRuntimeWrite(message);
        LaiueTestRuntimeWrite("\n");
        LaiueTestRuntimeExit(1);
    }
}

LAIUE_TEST_ENTRY(ModuleManifestTestEntryPoint)
{
    static const char *const provides[] = {"example.graphics"};
    static const LaiueModuleRequirementV1
        requires[
    ] = {{"example.window", 2u}};
    static const LaiueModuleManifestV1 manifest = {
        .structSize = sizeof(LaiueModuleManifestV1),
        .abiVersion = LAIUE_MODULE_MANIFEST_ABI_VERSION_1,
        .id = "example.renderer",
        .author = "example.author",
        .version = "1.0.0",
        .platform = "windows-x86_64",
        .binary = "example_renderer.windows-x86_64.dll",
        .provides = provides,
        .providesCount = 1u,
        .requiresServices = requires,
        .requiresCount = 1u,
    };
    LaiueModuleManifestDiagnostic diagnostic;
    Expect(LaiueModuleManifestValidate(&manifest, &diagnostic) == LAIUE_MODULE_OK,
           "valid native manifest is accepted");

    LaiueModuleManifestV1 unsafe = manifest;
    unsafe.binary = "../renderer.dll";
    Expect(LaiueModuleManifestValidate(&unsafe, &diagnostic) == LAIUE_MODULE_DESCRIPTOR_INVALID,
           "manifest traversal is rejected");

    static const LaiueModuleApiV1 api = {
        .structSize = sizeof(LaiueModuleApiV1),
        .abiVersion = LAIUE_MODULE_ABI_VERSION_1,
        .descriptor =
            {
                .structSize = sizeof(LaiueModuleDescriptorV1),
                .abiVersion = LAIUE_MODULE_ABI_VERSION_1,
                .id = "example.renderer",
                .version = "1.0.0",
                .requiresServices = requires,
                .requiresCount = 1u,
                .providesServices = provides,
                .providesCount = 1u,
            },
    };
    Expect(LaiueModuleManifestValidateApi(&manifest, &api, &diagnostic) == LAIUE_MODULE_OK,
           "manifest matches module descriptor");
    unsafe = manifest;
    unsafe.id = "example.other";
    Expect(LaiueModuleManifestValidateApi(&unsafe, &api, &diagnostic) ==
               LAIUE_MODULE_DESCRIPTOR_INVALID,
           "manifest identity mismatch is rejected");

    static const char text[] = "# comments are ignored\n"
                               "LAIUE MODULE 1\n"
                               "id = example.renderer\n"
                               "author = example.author\n"
                               "version = 1.0.0\n"
                               "platform = windows-x86_64\n"
                               "binary = example_renderer.dll\n"
                               "provides = example.graphics:1\n"
                               "requires = example.window:2\n"
                               "optional = false\n";
    static LaiueModuleManifestStorageV1 storage;
    memset(&storage, 0xA5, sizeof(storage));
    Expect(LaiueModuleManifestParseTextV1(text, (uint32_t)(sizeof(text) - 1u), &storage,
                                          &diagnostic) == LAIUE_MODULE_OK,
           "text module manifest parses without loading an artifact");
    Expect(storage.manifest.providesCount == 1u && storage.manifest.requiresCount == 1u &&
               storage.manifest.requiresServices[0].minimumVersion == 2u,
           "text manifest preserves service versions");
    static const char overflow[] = MINIMAL_MANIFEST "\nrequires = api:5000000000";
    Expect(LaiueModuleManifestParseTextV1(overflow, sizeof(overflow) - 1u, &storage, &diagnostic) ==
               LAIUE_MODULE_DESCRIPTOR_INVALID,
           "service version overflow must not turn into a smaller valid version");
    Expect(!storage.manifest.id && !storage.manifest.requiresCount,
           "failed parse does not expose the previous manifest");
    static const char spaced[] =
        MINIMAL_MANIFEST "\r\nprovides=alpha : 4294967295 \t , beta:2\r\nrequires = x , y : 3";
    Expect(LaiueModuleManifestParseTextV1(spaced, sizeof(spaced) - 1u, &storage, &diagnostic) ==
                   LAIUE_MODULE_OK &&
               storage.manifest.providesCount == 2u && storage.providedVersions[0] == UINT32_MAX &&
               storage.providedVersions[1] == 2u && storage.manifest.requiresCount == 2u &&
               storage.requiresServices[0].minimumVersion == 1u &&
               storage.requiresServices[1].minimumVersion == 3u && !storage.manifest.reserved[3],
           "trimming a service name or version does not move the comma");
    static const char emptyItem[] = MINIMAL_MANIFEST "\nrequires=x, ,y";
    Expect(LaiueModuleManifestParseTextV1(emptyItem, sizeof(emptyItem) - 1u, &storage,
                                          &diagnostic) == LAIUE_MODULE_DESCRIPTOR_INVALID,
           "empty service between commas is invalid");
    static const char truncated[] = MINIMAL_MANIFEST "\0ignored";
    Expect(LaiueModuleManifestParseTextV1(truncated, sizeof(truncated) - 1u, &storage,
                                          &diagnostic) == LAIUE_MODULE_DESCRIPTOR_INVALID,
           "binary name cannot hide a suffix after a NUL");
    Expect(LaiueModuleManifestParseTextV1(MINIMAL_MANIFEST, sizeof(MINIMAL_MANIFEST) - 1u, &storage,
                                          &diagnostic) == LAIUE_MODULE_OK &&
               !storage.manifest.providesCount && !storage.manifest.requiresCount &&
               !storage.manifest.flags,
           "missing lists never reuse previous entries");
    static const char badName[] = MINIMAL_MANIFEST "\nrequires=example.invalid..name:3";
    Expect(LaiueModuleManifestParseTextV1(badName, sizeof(badName) - 1u, &storage, &diagnostic) ==
                   LAIUE_MODULE_DESCRIPTOR_INVALID &&
               !storage.manifest.id && !storage.requiresCount,
           "final validation rejects invalid tokens before publishing any entries");
    static const char malformed[] = "LAIUE MODULE 1\n"
                                    "id = example.renderer\n"
                                    "author = example.author\n"
                                    "version = 1.0.0\n"
                                    "platform = windows-x86_64\n"
                                    "binary = ../renderer.dll\n";
    Expect(LaiueModuleManifestParseTextV1(malformed, (uint32_t)(sizeof(malformed) - 1u), &storage,
                                          &diagnostic) == LAIUE_MODULE_DESCRIPTOR_INVALID,
           "text manifest rejects traversal before artifact loading");

    static const char profileText[] = "LAIUE PROFILE 1\n"
                                      "flags = partial\n"
                                      "module = laiue_character.dll\n"
                                      "module = \xd1\x8f-voxel.dll optional\n"
                                      "provider = laiue.graphics.device:laiue.graphics\n";
    static LaiueModuleProfileStorageV1 profileStorage;
    memset(&profileStorage, 0xA5, sizeof(profileStorage));
    LaiueModuleDiagnostic profileDiagnostic;
    Expect(LaiueModuleProfileParseTextV1(profileText, (uint32_t)(sizeof(profileText) - 1u),
                                         &profileStorage, &profileDiagnostic) == LAIUE_MODULE_OK,
           "application profile parses without opening modules");
    Expect(profileStorage.profile.flags == LAIUE_MODULE_PROFILE_ALLOW_PARTIAL &&
               profileStorage.profile.binaryCount == 2u &&
               profileStorage.profile.binaries[1].path[0] == 0x044f &&
               profileStorage.profile.binaries[1].path[11] == L'\0' &&
               (profileStorage.profile.binaries[1].flags & LAIUE_MODULE_BINARY_OPTIONAL) != 0u &&
               profileStorage.profile.providerSelectionCount == 1u,
           "profile parser preserves optional modules and provider choices");
    static const char shorter[] = "LAIUE PROFILE 1\r\nmodule = a=b.dll";
    Expect(LaiueModuleProfileParseTextV1(shorter, sizeof(shorter) - 1u, &profileStorage,
                                         &profileDiagnostic) == LAIUE_MODULE_OK &&
               !profileStorage.profile.flags && !profileStorage.profile.reserved[3] &&
               !profileStorage.profile.providerSelectionCount &&
               profileStorage.profile.binaryCount == 1u && profileStorage.paths[0][1] == L'=' &&
               !profileStorage.paths[0][7],
           "shorter profile resets flags and counts and terminates the new path");
    static const char hidden[] = "LAIUE PROFILE 1\nmodule = a.dll\0suffix";
    Expect(LaiueModuleProfileParseTextV1(hidden, sizeof(hidden) - 1u, &profileStorage,
                                         &profileDiagnostic) == LAIUE_MODULE_DESCRIPTOR_INVALID &&
               !profileStorage.profile.binaryCount,
           "NUL in a module path fails without publishing the previous profile");
    static const char invalidPath[] = "LAIUE PROFILE 1\nmodule = ok\nmodule = \xd0 optional";
    Expect(LaiueModuleProfileParseTextV1(invalidPath, sizeof(invalidPath) - 1u, &profileStorage,
                                         &profileDiagnostic) == LAIUE_MODULE_DESCRIPTOR_INVALID &&
               !profileStorage.binaryCount && !profileStorage.profile.binaries,
           "invalid UTF-8 before optional fails the entire profile");
    LAIUE_TEST_SUCCESS();
}
