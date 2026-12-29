#include "mod/module_manifest.h"

#include "config/config.h"
#include "platform/system.h"

#include <stddef.h>
#include <stdbool.h>
#include <string.h>

static void Clear(LaiueModuleManifestDiagnostic *diagnostic)
{
    if (diagnostic != NULL)
    {
        memset(diagnostic, 0, sizeof(*diagnostic));
        diagnostic->status = LAIUE_MODULE_OK;
    }
}

static LaiueModuleStatus Fail(LaiueModuleManifestDiagnostic *diagnostic, LaiueModuleStatus status,
                              const char *message)
{
    if (diagnostic != NULL)
    {
        diagnostic->status = status;
        uint32_t index = 0u;
        if (message != NULL)
            while (message[index] != '\0' && index + 1u < LAIUE_MODULE_MANIFEST_MAX_TEXT)
            {
                diagnostic->message[index] = message[index];
                ++index;
            }
        diagnostic->message[index] = '\0';
    }
    return status;
}

static bool Equal(const char *first, const char *second)
{
    if (first == NULL || second == NULL)
        return false;
    uint32_t index = 0u;
    while (first[index] != '\0' && first[index] == second[index])
        ++index;
    return first[index] == second[index];
}

static bool Token(const char *value)
{
    if (value == NULL || value[0] == '\0')
        return false;
    uint32_t length = 0u;
    bool previousDot = false;
    while (value[length] != '\0')
    {
        unsigned char character = (unsigned char)value[length];
        bool alphaNumeric = (character >= 'a' && character <= 'z') ||
                            (character >= 'A' && character <= 'Z') ||
                            (character >= '0' && character <= '9');
        if ((!alphaNumeric && character != '.' && character != '_' && character != '-') ||
            length + 1u >= LAIUE_MODULE_MAX_NAME || (character == '.' && previousDot))
            return false;
        previousDot = character == '.';
        ++length;
    }
    unsigned char first = (unsigned char)value[0];
    unsigned char last = (unsigned char)value[length - 1u];
    bool firstAlphaNumeric = (first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z') ||
                             (first >= '0' && first <= '9');
    bool lastAlphaNumeric = (last >= 'a' && last <= 'z') || (last >= 'A' && last <= 'Z') ||
                            (last >= '0' && last <= '9');
    return firstAlphaNumeric && lastAlphaNumeric;
}

static bool Leaf(const char *value)
{
    if (!Token(value) || value[0] == '.' || value[0] == '-')
        return false;
    for (uint32_t index = 0u; value[index] != '\0'; ++index)
        if (value[index] == '.' && value[index + 1u] == '.')
            return false;
    return true;
}

/* Only the published view and counts are valid outside a parse. */
static void ClearResult(LaiueModuleManifestStorageV1 *storage)
{
    if (storage)
    {
        storage->manifest = (LaiueModuleManifestV1){0};
        storage->providesCount = 0u;
        storage->requiresCount = 0u;
    }
}

static bool CopyField(char destination[LAIUE_MODULE_MAX_NAME], LaiueConfigSliceV1 value)
{
    if (!value.size || value.size >= LAIUE_MODULE_MAX_NAME)
        return false;
    memcpy(destination, value.data, value.size);
    destination[value.size] = '\0';
    return true;
}

static bool ParseServiceList(LaiueConfigSliceV1 list,
                             char names[LAIUE_MODULE_MANIFEST_MAX_SERVICES][LAIUE_MODULE_MAX_NAME],
                             LaiueModuleRequirementV1 *requirements,
                             uint32_t versions[LAIUE_MODULE_MANIFEST_MAX_SERVICES],
                             const char **outProvides, uint32_t *outCount)
{
    *outCount = 0u;
    while (list.size)
    {
        if (*outCount >= LAIUE_MODULE_MANIFEST_MAX_SERVICES)
            return false;
        LaiueConfigSliceV1 item = list;
        if (!LaiueConfigSplit(list, ',', &item, &list))
            list.size = 0u;
        uint32_t version = 1u;
        LaiueConfigSliceV1 number;
        if (LaiueConfigSplit(item, ':', &item, &number) &&
            (!LaiueConfigParseU32(number, &version) || !version))
            return false;
        /* ManifestValidate checks every service token before publication. */
        if (!CopyField(names[*outCount], item))
            return false;
        if (requirements != NULL)
        {
            requirements[*outCount].name = names[*outCount];
            requirements[*outCount].minimumVersion = version;
        }
        if (versions != NULL)
            versions[*outCount] = version;
        if (outProvides != NULL)
            outProvides[*outCount] = names[*outCount];
        ++*outCount;
    }
    return true;
}

LaiueModuleStatus LaiueModuleManifestParseTextV1(const char *text, uint32_t textSize,
                                                 LaiueModuleManifestStorageV1 *storage,
                                                 LaiueModuleManifestDiagnostic *diagnostic)
{
    Clear(diagnostic);
    ClearResult(storage);
    if (text == NULL || storage == NULL || textSize == 0u ||
        textSize > LAIUE_MODULE_MANIFEST_TEXT_CAPACITY)
        return Fail(diagnostic, LAIUE_MODULE_INVALID_ARGUMENT, "manifest text is invalid");
    storage->structSize = sizeof(*storage);
    storage->abiVersion = LAIUE_MODULE_MANIFEST_ABI_VERSION_1;
    LaiueConfigSliceV1 rest = {text, textSize};
    bool header = false;
    bool seenProvides = false;
    bool seenRequires = false;
    bool seenOptional = false;
    LaiueModuleManifestV1 parsed = {
        .structSize = sizeof(parsed),
        .abiVersion = LAIUE_MODULE_MANIFEST_ABI_VERSION_1,
        .provides = storage->provides,
        .requiresServices = storage->requiresServices,
    };
    while (rest.size)
    {
        LaiueConfigSliceV1 line;
        if (!LaiueConfigNextLine(&rest, &line))
            return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID, "manifest contains NUL");
        if (!line.size || line.data[0] == '#')
            continue;
        if (!header)
        {
            if (!LaiueConfigEquals(line, "LAIUE MODULE 1"))
                return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID,
                            "manifest header is invalid");
            header = true;
            continue;
        }
        LaiueConfigSliceV1 key, value;
        if (!LaiueConfigSplit(line, '=', &key, &value))
            return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID,
                        "manifest assignment is invalid");
        if (LaiueConfigEquals(key, "id"))
        {
            if (parsed.id || !CopyField(storage->id, value))
                return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID,
                            "manifest id is duplicated or invalid");
            parsed.id = storage->id;
        }
        else if (LaiueConfigEquals(key, "author"))
        {
            if (parsed.author || !CopyField(storage->author, value))
                return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID,
                            "manifest author is duplicated or invalid");
            parsed.author = storage->author;
        }
        else if (LaiueConfigEquals(key, "version"))
        {
            if (parsed.version || !CopyField(storage->version, value))
                return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID,
                            "manifest version is duplicated or invalid");
            parsed.version = storage->version;
        }
        else if (LaiueConfigEquals(key, "platform"))
        {
            if (parsed.platform || !CopyField(storage->platform, value))
                return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID,
                            "manifest platform is duplicated or invalid");
            parsed.platform = storage->platform;
        }
        else if (LaiueConfigEquals(key, "binary"))
        {
            if (parsed.binary || !CopyField(storage->binary, value))
                return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID,
                            "manifest binary is duplicated or invalid");
            parsed.binary = storage->binary;
        }
        else if (LaiueConfigEquals(key, "provides"))
        {
            if (seenProvides ||
                !ParseServiceList(value, storage->providedNames, NULL, storage->providedVersions,
                                  storage->provides, &parsed.providesCount))
                return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID,
                            "manifest providers are duplicated or invalid");
            seenProvides = true;
        }
        else if (LaiueConfigEquals(key, "requires"))
        {
            if (seenRequires ||
                !ParseServiceList(value, storage->requiredNames, storage->requiresServices, NULL,
                                  NULL, &parsed.requiresCount))
                return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID,
                            "manifest requirements are duplicated or invalid");
            seenRequires = true;
        }
        else if (LaiueConfigEquals(key, "optional"))
        {
            if (seenOptional)
                return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID,
                            "manifest optional flag is duplicated");
            if (LaiueConfigEquals(value, "true"))
                parsed.flags = LAIUE_MODULE_MANIFEST_OPTIONAL;
            else if (!LaiueConfigEquals(value, "false"))
                return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID,
                            "manifest optional flag is invalid");
            seenOptional = true;
        }
        else
            return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID, "manifest key is unknown");
    }
    if (!header || !parsed.id || !parsed.author || !parsed.version || !parsed.platform ||
        !parsed.binary)
        return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID,
                    "manifest is missing a required field");
    LaiueModuleStatus status = LaiueModuleManifestValidate(&parsed, diagnostic);
    if (status == LAIUE_MODULE_OK)
    {
        storage->providesCount = parsed.providesCount;
        storage->requiresCount = parsed.requiresCount;
        storage->manifest = parsed;
    }
    return status;
}

LaiueModuleStatus LaiueModuleManifestParseFileV1(const wchar_t *path, uint64_t maximumBytes,
                                                 LaiueModuleManifestStorageV1 *storage,
                                                 LaiueModuleManifestDiagnostic *diagnostic)
{
    Clear(diagnostic);
    ClearResult(storage);
    if (path == NULL || path[0] == L'\0' || storage == NULL || maximumBytes == 0u ||
        maximumBytes > LAIUE_MODULE_MANIFEST_TEXT_CAPACITY)
        return Fail(diagnostic, LAIUE_MODULE_INVALID_ARGUMENT,
                    "manifest file arguments are invalid");
    uint8_t *bytes = NULL;
    uint64_t size = 0u;
    if (!PlatformReadEntireFile(path, maximumBytes, &bytes, &size))
        return Fail(diagnostic, LAIUE_MODULE_LOAD_FAILED, "manifest file could not be read");
    LaiueModuleStatus status =
        size > UINT32_MAX ? LAIUE_MODULE_DESCRIPTOR_INVALID
                          : LaiueModuleManifestParseTextV1((const char *)bytes, (uint32_t)size,
                                                           storage, diagnostic);
    PlatformFree(bytes);
    if (status == LAIUE_MODULE_DESCRIPTOR_INVALID && diagnostic != NULL &&
        diagnostic->message[0] == '\0')
        return Fail(diagnostic, status, "manifest file is invalid");
    return status;
}

LaiueModuleStatus LaiueModuleManifestValidate(const LaiueModuleManifestV1 *manifest,
                                              LaiueModuleManifestDiagnostic *diagnostic)
{
    Clear(diagnostic);
    if (manifest == NULL)
        return Fail(diagnostic, LAIUE_MODULE_INVALID_ARGUMENT, "manifest is missing");
    if (manifest->structSize < offsetof(LaiueModuleManifestV1, reserved))
        return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID, "manifest ABI is invalid");
    if (manifest->abiVersion != LAIUE_MODULE_MANIFEST_ABI_VERSION_1)
        return Fail(diagnostic, LAIUE_MODULE_ABI_MISMATCH, "manifest ABI is unsupported");
    if (!Token(manifest->id) || !Token(manifest->version) || !Token(manifest->platform) ||
        !Leaf(manifest->binary))
        return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID,
                    "manifest identity or artifact is invalid");
    if (manifest->author == NULL || manifest->author[0] == '\0')
        return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID, "manifest author is missing");
    if ((manifest->providesCount != 0u && manifest->provides == NULL) ||
        (manifest->requiresCount != 0u && manifest->requiresServices == NULL) ||
        manifest->providesCount > LAIUE_MODULE_MANIFEST_MAX_SERVICES ||
        manifest->requiresCount > LAIUE_MODULE_MANIFEST_MAX_SERVICES)
        return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID,
                    "manifest service arrays are invalid");
    for (uint32_t index = 0u; index < manifest->providesCount; ++index)
    {
        if (!Token(manifest->provides[index]))
            return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID,
                        "manifest service name is invalid");
        for (uint32_t prior = 0u; prior < index; ++prior)
            if (Equal(manifest->provides[prior], manifest->provides[index]))
                return Fail(diagnostic, LAIUE_MODULE_DUPLICATE_SERVICE,
                            "manifest service is duplicated");
    }
    for (uint32_t index = 0u; index < manifest->requiresCount; ++index)
        if (manifest->requiresServices[index].minimumVersion == 0u ||
            !Token(manifest->requiresServices[index].name))
            return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID,
                        "manifest requirement is invalid");
    return LAIUE_MODULE_OK;
}

LaiueModuleStatus LaiueModuleManifestValidateApi(const LaiueModuleManifestV1 *manifest,
                                                 const LaiueModuleApiV1 *api,
                                                 LaiueModuleManifestDiagnostic *diagnostic)
{
    LaiueModuleStatus status = LaiueModuleManifestValidate(manifest, diagnostic);
    if (status != LAIUE_MODULE_OK)
        return status;
    if (api == NULL || api->structSize < offsetof(LaiueModuleApiV1, reserved) ||
        api->abiVersion != LAIUE_MODULE_ABI_VERSION_1)
        return Fail(diagnostic, LAIUE_MODULE_ABI_MISMATCH, "module API ABI is invalid");
    if (api->descriptor.structSize < offsetof(LaiueModuleDescriptorV1, reserved))
        return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID, "module descriptor is truncated");
    if (api->descriptor.abiVersion != LAIUE_MODULE_ABI_VERSION_1)
        return Fail(diagnostic, LAIUE_MODULE_ABI_MISMATCH, "module descriptor ABI is invalid");
    if (!Equal(manifest->id, api->descriptor.id) ||
        !Equal(manifest->version, api->descriptor.version))
        return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID,
                    "manifest and module identity differ");
    if ((api->descriptor.providesCount != 0u && api->descriptor.providesServices == NULL) ||
        (api->descriptor.requiresCount != 0u && api->descriptor.requiresServices == NULL))
        return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID,
                    "module service arrays are invalid");
    if (api->descriptor.providesCount != manifest->providesCount ||
        api->descriptor.requiresCount != manifest->requiresCount)
        return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID,
                    "manifest and module services differ");
    for (uint32_t index = 0u; index < manifest->providesCount; ++index)
        if (!Equal(manifest->provides[index], api->descriptor.providesServices[index]))
            return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID,
                        "manifest provider list differs");
    for (uint32_t index = 0u; index < manifest->requiresCount; ++index)
    {
        const LaiueModuleRequirementV1 *required = &manifest->requiresServices[index];
        const LaiueModuleRequirementV1 *declared = &api->descriptor.requiresServices[index];
        if (!Equal(required->name, declared->name) ||
            required->minimumVersion != declared->minimumVersion)
            return Fail(diagnostic, LAIUE_MODULE_DESCRIPTOR_INVALID,
                        "manifest requirement list differs");
    }
    return LAIUE_MODULE_OK;
}
