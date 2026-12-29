#include "mod/module_profile.h"

#include "config/config.h"
#include "platform/system.h"

#include <stdbool.h>
#include <string.h>

static void Clear(LaiueModuleDiagnostic *diagnostic)
{
    if (diagnostic != NULL)
    {
        memset(diagnostic, 0, sizeof(*diagnostic));
        diagnostic->status = LAIUE_MODULE_OK;
    }
}

static LaiueModuleStatus Fail(LaiueModuleDiagnostic *diagnostic, LaiueModuleStatus status,
                              const char *message)
{
    if (diagnostic != NULL)
    {
        diagnostic->status = status;
        uint32_t index = 0u;
        if (message != NULL)
            while (message[index] != '\0' && index + 1u < LAIUE_MODULE_DIAGNOSTIC_CAPACITY)
            {
                diagnostic->message[index] = message[index];
                ++index;
            }
        diagnostic->message[index] = '\0';
    }
    return status;
}

static bool AlphaNumeric(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

static bool CopyName(char destination[LAIUE_MODULE_MAX_NAME], LaiueConfigSliceV1 name)
{
    if (!name.size || name.size >= LAIUE_MODULE_MAX_NAME || !AlphaNumeric(name.data[0]) ||
        !AlphaNumeric(name.data[name.size - 1u]))
        return false;
    for (uint32_t i = 0u; i < name.size; ++i)
    {
        const char c = name.data[i];
        if (!AlphaNumeric(c) && c != '.' && c != '_' && c != '-')
            return false;
        destination[i] = c;
    }
    destination[name.size] = '\0';
    return true;
}

static LaiueModuleStatus AppendModule(LaiueModuleProfileStorageV1 *storage, uint32_t index,
                                      LaiueConfigSliceV1 path, LaiueModuleDiagnostic *diagnostic)
{
    if (index >= LAIUE_MODULE_HOST_MAX_MODULES)
        return Fail(diagnostic, LAIUE_MODULE_CAPACITY, "profile module capacity exceeded");
    const uint32_t suffix = sizeof(" optional") - 1u;
    const bool optional =
        path.size > suffix && memcmp(path.data + path.size - suffix, " optional", suffix) == 0;
    if (optional)
    {
        path.size -= suffix;
        path = LaiueConfigTrim(path);
    }
    if (!path.size || path.size >= LAIUE_MODULE_PROFILE_PATH_CAPACITY ||
        !PlatformUtf8ToWide(path.data, path.size, storage->paths[index],
                            LAIUE_MODULE_PROFILE_PATH_CAPACITY, NULL))
        return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID,
                    "profile module path is not UTF-8");
    storage->binaries[index] = (LaiueModuleBinaryV1){
        .path = storage->paths[index],
        .flags = optional ? LAIUE_MODULE_BINARY_OPTIONAL : 0u,
        .staticApi = NULL,
    };
    return LAIUE_MODULE_OK;
}

static LaiueModuleStatus AppendProvider(LaiueModuleProfileStorageV1 *storage, uint32_t index,
                                        LaiueConfigSliceV1 value, LaiueModuleDiagnostic *diagnostic)
{
    if (index >= LAIUE_MODULE_HOST_MAX_SERVICES)
        return Fail(diagnostic, LAIUE_MODULE_CAPACITY, "profile provider capacity exceeded");
    LaiueConfigSliceV1 service, module;
    if (!LaiueConfigSplit(value, ':', &service, &module) || !service.size || !module.size)
        return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID, "profile provider is invalid");
    if (!CopyName(storage->providerServices[index], service) ||
        !CopyName(storage->providerModules[index], module))
        return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID,
                    "profile provider name is invalid");
    storage->selections[index] = (LaiueModuleProviderSelectionV1){
        .structSize = sizeof(LaiueModuleProviderSelectionV1),
        .serviceName = storage->providerServices[index],
        .moduleId = storage->providerModules[index],
    };
    return LAIUE_MODULE_OK;
}

LaiueModuleStatus LaiueModuleProfileParseTextV1(const char *text, uint32_t textSize,
                                                LaiueModuleProfileStorageV1 *storage,
                                                LaiueModuleDiagnostic *diagnostic)
{
    Clear(diagnostic);
    if (storage)
    {
        storage->profile = (LaiueModuleProfileV1){0};
        storage->binaryCount = 0u;
        storage->selectionCount = 0u;
    }
    if (!text || !textSize || textSize > LAIUE_MODULE_PROFILE_TEXT_CAPACITY || !storage)
        return Fail(diagnostic, LAIUE_MODULE_INVALID_ARGUMENT, "profile text is invalid");
    storage->structSize = sizeof(*storage);
    storage->abiVersion = LAIUE_MODULE_ABI_VERSION_1;
    LaiueModuleProfileV1 parsed = {
        .structSize = sizeof(parsed),
        .binaries = storage->binaries,
        .providerSelections = storage->selections,
    };
    bool header = false;
    bool seenFlags = false;
    LaiueConfigSliceV1 rest = {text, textSize};
    while (rest.size)
    {
        LaiueConfigSliceV1 line;
        if (!LaiueConfigNextLine(&rest, &line))
            return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID, "profile contains NUL");
        if (!line.size || line.data[0] == '#')
            continue;
        if (!header)
        {
            if (!LaiueConfigEquals(line, "LAIUE PROFILE 1"))
                return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID,
                            "profile header is invalid");
            header = true;
            continue;
        }
        LaiueConfigSliceV1 key, value;
        if (!LaiueConfigSplit(line, '=', &key, &value))
            return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID,
                        "profile assignment is invalid");
        LaiueModuleStatus status = LAIUE_MODULE_OK;
        if (LaiueConfigEquals(key, "flags"))
        {
            const bool partial = LaiueConfigEquals(value, "partial");
            if (seenFlags || (!partial && !LaiueConfigEquals(value, "strict")))
                return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID,
                            "profile flags are invalid");
            if (partial)
                parsed.flags = LAIUE_MODULE_PROFILE_ALLOW_PARTIAL;
            seenFlags = true;
        }
        else if (LaiueConfigEquals(key, "module"))
            status = AppendModule(storage, parsed.binaryCount++, value, diagnostic);
        else if (LaiueConfigEquals(key, "provider"))
            status = AppendProvider(storage, parsed.providerSelectionCount++, value, diagnostic);
        else
            return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID, "profile key is unknown");
        if (status != LAIUE_MODULE_OK)
            return status;
    }
    if (!header || !parsed.binaryCount)
        return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID, "profile has no selected modules");
    storage->binaryCount = parsed.binaryCount;
    storage->selectionCount = parsed.providerSelectionCount;
    storage->profile = parsed;
    return LAIUE_MODULE_OK;
}
