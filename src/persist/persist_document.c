#include "persist/persist_internal.h"

#include <string.h>

static bool NameCharacterAllowed(char character)
{
    return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
           (character >= '0' && character <= '9') || character == '.' || character == '_' ||
           character == '-' || character == '/';
}

bool PersistNameValid(const char *name, uint32_t *outLength)
{
    if (name == NULL)
        return false;
    uint32_t length = 0u;
    uint32_t componentStart = 0u;
    for (;;)
    {
        const char character = name[length];
        if (character == '\0' || character == '/')
        {
            const uint32_t componentLength = length - componentStart;
            if (componentLength == 0u)
                return false;
            const char *component = name + componentStart;
            if ((componentLength == 1u && component[0] == '.') ||
                (componentLength == 2u && component[0] == '.' && component[1] == '.'))
                return false;
            if (character == '\0')
                break;
            componentStart = length + 1u;
        }
        else if (!NameCharacterAllowed(character))
            return false;
        if (++length >= LAIUE_PERSIST_SECTION_NAME_CAPACITY)
            return false;
    }
    if (outLength != NULL)
        *outLength = length;
    return true;
}

int PersistNameCompare(const char *first, const char *second)
{
    /* Имена дополнены нулями до полной ёмкости, поэтому побайтовое
     * сравнение массивов совпадает со сравнением строк. */
    return memcmp(first, second, LAIUE_PERSIST_SECTION_NAME_CAPACITY);
}

void PersistStoreU32(uint8_t *bytes, uint32_t value)
{
    for (uint32_t index = 0u; index < 4u; ++index)
        bytes[index] = (uint8_t)(value >> (index * 8u));
}

void PersistStoreU64(uint8_t *bytes, uint64_t value)
{
    for (uint32_t index = 0u; index < 8u; ++index)
        bytes[index] = (uint8_t)(value >> (index * 8u));
}

uint32_t PersistLoadU32(const uint8_t *bytes)
{
    uint32_t value = 0u;
    for (uint32_t index = 0u; index < 4u; ++index)
        value |= (uint32_t)bytes[index] << (index * 8u);
    return value;
}

uint64_t PersistLoadU64(const uint8_t *bytes)
{
    uint64_t value = 0u;
    for (uint32_t index = 0u; index < 8u; ++index)
        value |= (uint64_t)bytes[index] << (index * 8u);
    return value;
}

bool PersistBuildPath(const char *path, const char *suffix, char *output)
{
    if (path == NULL || suffix == NULL || output == NULL)
        return false;
    uint32_t length = 0u;
    while (path[length] != '\0')
    {
        if (length + PERSIST_PATH_SUFFIX_CAPACITY >= PERSIST_PATH_CAPACITY)
            return false;
        output[length] = path[length];
        ++length;
    }
    if (length == 0u)
        return false;
    for (uint32_t index = 0u; suffix[index] != '\0'; ++index)
        output[length++] = suffix[index];
    output[length] = '\0';
    return true;
}

void PersistBackupSuffix(uint32_t index, char suffix[PERSIST_PATH_SUFFIX_CAPACITY])
{
    uint32_t length = 0u;
    suffix[length++] = '.';
    if (index >= 10u)
        suffix[length++] = (char)('0' + index / 10u);
    suffix[length++] = (char)('0' + index % 10u);
    suffix[length] = '\0';
}

bool PersistSectionsOrdered(const LaiuePersistDocument *document)
{
    for (uint32_t i = 1u; i < document->count; ++i)
        if (PersistNameCompare(document->sections[i - 1u].name, document->sections[i].name) > 0)
            return false;
    return true;
}

void PersistSortSections(const LaiuePersistDocument *document, uint32_t *indices)
{
    const uint32_t count = document->count;
    const PersistSection *sections = document->sections;
    /* Восходящее слияние: стабильно, O(n log n), без рекурсии. */
    uint32_t *source = indices;
    uint32_t *target = indices + count;
    for (uint32_t width = 1u; width<count; width = width> UINT32_MAX / 2u ? count : width * 2u)
    {
        for (uint32_t left = 0u; left < count; left += width * 2u)
        {
            const uint32_t middle = count - left > width ? left + width : count;
            const uint32_t right = count - middle > width ? middle + width : count;
            uint32_t first = left;
            uint32_t second = middle;
            uint32_t output = left;
            while (first < middle && second < right)
            {
                if (PersistNameCompare(sections[source[second]].name,
                                       sections[source[first]].name) < 0)
                    target[output++] = source[second++];
                else
                    target[output++] = source[first++];
            }
            while (first < middle)
                target[output++] = source[first++];
            while (second < right)
                target[output++] = source[second++];
            if (count - left <= width * 2u)
                break;
        }
        uint32_t *swap = source;
        source = target;
        target = swap;
    }
    if (source != indices)
        memcpy(indices, source, (size_t)count * sizeof(*indices));
}

void PersistChunksRelease(PersistChunks *chunks)
{
    if (chunks == NULL)
        return;
    for (uint32_t index = 0u; index < chunks->count; ++index)
        PlatformFree(PersistChunkAt(chunks, index));
    if (chunks->capacity)
        PlatformFree((void *)chunks->table);
    memset(chunks, 0, sizeof(*chunks));
}

static uint8_t *AppendBlock(PersistChunks *chunks)
{
    if (chunks->count == (chunks->capacity ? chunks->capacity : 2u))
    {
        if (chunks->capacity > UINT32_MAX / 2u)
            return NULL;
        const uint32_t capacity = chunks->capacity ? chunks->capacity * 2u : 8u;
#if SIZE_MAX <= UINT32_MAX
        if (capacity > SIZE_MAX / sizeof(*chunks->table))
            return NULL;
#endif
        uint8_t **grown =
            (uint8_t **)PlatformReallocate(chunks->capacity ? (void *)chunks->table : NULL,
                                           (size_t)capacity * sizeof(*grown), false);
        if (!grown)
            return NULL;
        if (!chunks->capacity)
            memcpy((void *)grown, (const void *)chunks->local, sizeof(chunks->local));
        chunks->table = grown;
        chunks->capacity = capacity;
    }
    uint8_t *chunk = PlatformAllocate(LAIUE_PERSIST_LZ_BLOCK_SIZE, false);
    if (chunk)
    {
        uint8_t **slots = chunks->capacity ? chunks->table : chunks->local;
        slots[chunks->count++] = chunk;
    }
    return chunk;
}

bool PersistChunksAppend(PersistChunks *chunks, const void *bytes, uint64_t size)
{
    const uint8_t *source = bytes;
    while (size != 0u)
    {
        const uint32_t used = (uint32_t)(chunks->size % LAIUE_PERSIST_LZ_BLOCK_SIZE);
        uint8_t *chunk = used ? PersistChunkAt(chunks, chunks->count - 1u) : AppendBlock(chunks);
        if (!chunk)
            return false;
        uint32_t part = LAIUE_PERSIST_LZ_BLOCK_SIZE - used;
        if (part > size)
            part = (uint32_t)size;
        memcpy(chunk + used, source, part);
        source += part;
        size -= part;
        chunks->size += part;
    }
    return true;
}

void PersistWriterInit(LaiuePersistSectionWriter *writer, PersistChunks *target)
{
    memset(writer, 0, sizeof(*writer));
    writer->target = target;
    writer->status = LAIUE_PERSIST_OK;
    writer->open = true;
}

bool LaiuePersistSectionWrite(LaiuePersistSectionWriter *writer, const void *bytes, uint64_t size)
{
    if (writer == NULL || !writer->open)
        return false;
    if (writer->status != LAIUE_PERSIST_OK)
        return false;
    if (size == 0u)
        return true;
    if (bytes == NULL)
    {
        writer->status = LAIUE_PERSIST_INVALID_ARGUMENT;
        return false;
    }
    if (size > UINT64_MAX - writer->target->size)
    {
        writer->status = LAIUE_PERSIST_TOO_LARGE;
        return false;
    }
    if (!PersistChunksAppend(writer->target, bytes, size))
    {
        writer->status = LAIUE_PERSIST_OUT_OF_MEMORY;
        return false;
    }
    return true;
}

uint64_t LaiuePersistSectionSize(const LaiuePersistSectionWriter *writer)
{
    return writer == NULL || writer->target == NULL ? 0u : writer->target->size;
}

LaiuePersistStatus LaiuePersistSectionEnd(LaiuePersistSectionWriter *writer)
{
    if (writer == NULL || !writer->open || writer->document == NULL)
        return LAIUE_PERSIST_INVALID_ARGUMENT;
    LaiuePersistDocument *document = writer->document;
    const LaiuePersistStatus status = writer->status;
    writer->open = false;
    if (status != LAIUE_PERSIST_OK)
    {
        /* Неудачная секция убирается целиком: документ остаётся прежним. */
        PersistSection *section = &document->sections[document->count - 1u];
        PersistChunksRelease(&section->chunks);
        --document->count;
    }
    return status;
}

static bool SectionDescValid(const LaiuePersistSectionDesc *desc)
{
    return desc != NULL && desc->structSize >= sizeof(LaiuePersistSectionDesc) &&
           PersistNameValid(desc->name, NULL) && (desc->flags & ~PERSIST_KNOWN_SECTION_FLAGS) == 0u;
}

static bool ReserveSections(LaiuePersistDocument *document, uint32_t required)
{
    if (required <= document->capacity)
        return true;
    if (required > LAIUE_PERSIST_MAXIMUM_SECTIONS)
        return false;
    uint32_t capacity = document->capacity ? document->capacity : 16u;
    while (capacity < required)
        capacity *= 2u;
    PersistSection *grown =
        PlatformReallocate(document->sections, (size_t)capacity * sizeof(*grown), false);
    if (grown == NULL)
        return false;
    document->sections = grown;
    document->capacity = capacity;
    return true;
}

static PersistSection *AppendSection(LaiuePersistDocument *document,
                                     const LaiuePersistSectionDesc *desc, PersistSectionKind kind)
{
    if (!ReserveSections(document, document->count + 1u))
        return NULL;
    PersistSection *section = &document->sections[document->count++];
    memset(section, 0, sizeof(*section));
    uint32_t length = 0u;
    (void)PersistNameValid(desc->name, &length);
    memcpy(section->name, desc->name, length);
    section->schemaVersion = desc->schemaVersion;
    section->flags = desc->flags;
    section->tag = desc->tag;
    section->kind = kind;
    return section;
}

LaiuePersistStatus LaiuePersistDocumentCreate(const LaiuePersistDocumentDesc *desc,
                                              LaiuePersistDocument **outDocument)
{
    if (outDocument != NULL)
        *outDocument = NULL;
    if (desc == NULL || outDocument == NULL || desc->structSize < sizeof(*desc))
        return LAIUE_PERSIST_INVALID_ARGUMENT;
    LaiuePersistDocument *document = PlatformAllocate(sizeof(*document), true);
    if (document == NULL)
        return LAIUE_PERSIST_OUT_OF_MEMORY;
    document->applicationId = desc->applicationId;
    document->applicationVersion = desc->applicationVersion;
    *outDocument = document;
    return LAIUE_PERSIST_OK;
}

void LaiuePersistDocumentDestroy(LaiuePersistDocument *document)
{
    if (document == NULL || document->saving)
        return;
    for (uint32_t index = 0u; index < document->count; ++index)
        if (document->sections[index].kind == PERSIST_SECTION_OWNED)
            PersistChunksRelease(&document->sections[index].chunks);
    PlatformFree(document->sections);
    PlatformFree(document);
}

LaiuePersistStatus LaiuePersistDocumentBeginSection(LaiuePersistDocument *document,
                                                    const LaiuePersistSectionDesc *desc,
                                                    LaiuePersistSectionWriter **outWriter)
{
    if (outWriter != NULL)
        *outWriter = NULL;
    if (!PersistCanEdit(document) || outWriter == NULL || !SectionDescValid(desc))
        return LAIUE_PERSIST_INVALID_ARGUMENT;
    PersistSection *section = AppendSection(document, desc, PERSIST_SECTION_OWNED);
    if (section == NULL)
        return LAIUE_PERSIST_OUT_OF_MEMORY;
    PersistWriterInit(&document->writer, &section->chunks);
    document->writer.document = document;
    *outWriter = &document->writer;
    return LAIUE_PERSIST_OK;
}

LaiuePersistStatus LaiuePersistDocumentAddBorrowed(LaiuePersistDocument *document,
                                                   const LaiuePersistSectionDesc *desc,
                                                   const void *bytes, uint64_t size)
{
    if (!PersistCanEdit(document) || !SectionDescValid(desc) || (bytes == NULL && size != 0u))
        return LAIUE_PERSIST_INVALID_ARGUMENT;
    PersistSection *section = AppendSection(document, desc, PERSIST_SECTION_BORROWED);
    if (section == NULL)
        return LAIUE_PERSIST_OUT_OF_MEMORY;
    section->borrowed.bytes = bytes;
    section->borrowed.size = size;
    return LAIUE_PERSIST_OK;
}

LaiuePersistStatus LaiuePersistDocumentAddProduced(LaiuePersistDocument *document,
                                                   const LaiuePersistSectionDesc *desc,
                                                   LaiuePersistProducerFn producer, void *context)
{
    if (!PersistCanEdit(document) || !SectionDescValid(desc) || producer == NULL)
        return LAIUE_PERSIST_INVALID_ARGUMENT;
    PersistSection *section = AppendSection(document, desc, PERSIST_SECTION_PRODUCED);
    if (section == NULL)
        return LAIUE_PERSIST_OUT_OF_MEMORY;
    section->producer.run = producer;
    section->producer.context = context;
    return LAIUE_PERSIST_OK;
}

/* Reader names are already validated and padded. Preserve unknown flags. */
static void SetCopiedSection(PersistSection *section, LaiuePersistReader *reader, uint32_t index)
{
    const PersistEntry *entry = &reader->entries[index];
    memcpy(section->name, entry->name, sizeof(section->name));
    section->schemaVersion = entry->schemaVersion;
    section->flags = entry->flags;
    section->tag = entry->tag;
    section->kind = PERSIST_SECTION_COPIED;
    section->source.reader = reader;
    section->source.index = index;
}

LaiuePersistStatus LaiuePersistDocumentCopySection(LaiuePersistDocument *document,
                                                   LaiuePersistReader *reader,
                                                   uint32_t sectionIndex)
{
    if (!PersistCanEdit(document) || !PersistReaderEntry(reader, sectionIndex))
        return LAIUE_PERSIST_INVALID_ARGUMENT;
    if (!ReserveSections(document, document->count + 1u))
        return LAIUE_PERSIST_OUT_OF_MEMORY;
    SetCopiedSection(&document->sections[document->count++], reader, sectionIndex);
    return LAIUE_PERSIST_OK;
}

LaiuePersistStatus LaiuePersistDocumentCopyRemaining(LaiuePersistDocument *document,
                                                     LaiuePersistReader *reader)
{
    if (!PersistCanEdit(document) || reader == NULL)
        return LAIUE_PERSIST_INVALID_ARGUMENT;
    const uint32_t existing = document->count;
    /* A single lookup never needs a sorted index. */
    if (reader->count == 1u)
    {
        for (uint32_t i = 0u; i < existing; ++i)
            if (PersistNameCompare(document->sections[i].name, reader->entries[0].name) == 0)
                return LAIUE_PERSIST_OK;
        return LaiuePersistDocumentCopySection(document, reader, 0u);
    }
    uint32_t *sorted = NULL;
    /* A matching prefix already covers these source names, even if the
     * rest of the document is unordered. */
    uint32_t index = 0u;
    while (index < existing && index < reader->count &&
           PersistNameCompare(document->sections[index].name, reader->entries[index].name) == 0)
        ++index;
    if (index == reader->count)
        return LAIUE_PERSIST_OK;
    if (index < existing && !PersistSectionsOrdered(document))
    {
        sorted = PlatformAllocate((size_t)existing * 2u * sizeof(*sorted), false);
        if (sorted == NULL)
            return LAIUE_PERSIST_OUT_OF_MEMORY;
        for (uint32_t i = 0u; i < existing; ++i)
            sorted[i] = i;
        PersistSortSections(document, sorted);
    }
    /* Publish the new count only after every reference is ready. Spare
     * slots own no resources and are never visited on failure. */
    uint32_t count = existing;
    uint32_t cursor = sorted ? 0u : index;
    while (cursor < existing && index < reader->count)
    {
        const uint32_t current = sorted ? sorted[cursor] : cursor;
        const int order =
            PersistNameCompare(document->sections[current].name, reader->entries[index].name);
        if (order <= 0)
        {
            ++cursor;
            if (order == 0)
                ++index;
            continue;
        }
        /* The reader alone has reader->count distinct names. */
        if (count == document->capacity &&
            !ReserveSections(document, count < reader->count ? reader->count : count + 1u))
        {
            PlatformFree(sorted);
            return LAIUE_PERSIST_OUT_OF_MEMORY;
        }
        SetCopiedSection(&document->sections[count++], reader, index++);
    }
    PlatformFree(sorted);

    /* All remaining names are new, including the empty-document case. */
    if (!ReserveSections(document, count + (reader->count - index)))
        return LAIUE_PERSIST_OUT_OF_MEMORY;
    for (; index < reader->count; ++index)
        SetCopiedSection(&document->sections[count++], reader, index);
    document->count = count;
    return LAIUE_PERSIST_OK;
}

void LaiuePersistBlobRelease(LaiuePersistBlob *blob)
{
    if (blob == NULL)
        return;
    PlatformFree(blob->data);
    memset(blob, 0, sizeof(*blob));
}

const char *LaiuePersistStatusName(LaiuePersistStatus status)
{
    static const char *const names[] = {
        "ok",
        "invalid argument",
        "out of memory",
        "i/o error",
        "not found",
        "corrupt",
        "unsupported version",
        "wrong application",
        "duplicate section",
        "buffer too small",
        "cancelled",
        "producer failed",
        "migration failed",
        "too large",
        "consumer failed",
    };
    return status < sizeof(names) / sizeof(names[0]) ? names[status] : "unknown";
}
