/* Only persist_document.c uses the counting allocator. No file or worker. */
#include "arena/arena.h"
#include "persist/persist_internal.h"
#include "test_runtime.h"

#include <stddef.h>

static uint32_t calls, failAt;
static size_t liveBytes;
static void *rejectGrowthOf;

static void Expect(bool condition, const char *reason)
{
    if (condition)
        return;
    LaiueTestRuntimeWrite("Persist allocation failure: ");
    LaiueTestRuntimeWrite(reason);
    LaiueTestRuntimeWrite("\n");
    LaiueTestRuntimeExit(1);
}

static void WriteNumber(size_t value)
{
    char text[24];
    size_t i = sizeof(text) - 1u;
    text[i] = '\0';
    do
    {
        text[--i] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value != 0u);
    LaiueTestRuntimeWrite(text + i);
}

/* Preserve alignment and count only the bytes requested by the document. */
typedef union Allocation
{
    uint64_t alignment[2];
    size_t size;
} Allocation;

void *PersistTestReallocate(void *memory, size_t size, bool zero)
{
    if (++calls == failAt || (memory != NULL && memory == rejectGrowthOf))
        return NULL;
    Expect(size != 0u && size <= SIZE_MAX - sizeof(Allocation), "invalid allocation size");
    Allocation *old = memory == NULL ? NULL : (Allocation *)memory - 1;
    const size_t previous = old == NULL ? 0u : old->size;
    Allocation *next = old == NULL ? PlatformAllocate(sizeof(*next) + size, zero)
                                   : PlatformReallocate(old, sizeof(*next) + size, zero);
    Expect(next != NULL, "unexpected platform allocation failure");
    liveBytes = liveBytes - previous + size;
    next->size = size;
    return next + 1;
}

void *PersistTestAllocate(size_t size, bool zero)
{
    return PersistTestReallocate(NULL, size, zero);
}

void PersistTestFree(void *memory)
{
    if (memory == NULL)
        return;
    Allocation *header = (Allocation *)memory - 1;
    Expect(header->size <= liveBytes, "allocation accounting underflow");
    liveBytes -= header->size;
    PlatformFree(header);
}

/* Use parsed directory entries without linking file I/O. */
const PersistEntry *PersistReaderEntry(const LaiuePersistReader *reader, uint32_t index)
{
    return reader && index < reader->count ? &reader->entries[index] : NULL;
}

static bool AddSection(LaiuePersistDocument *document, uint32_t id, bool large, LaiueArenaV1 *arena)
{
    static const char digits[] = "0123456789abcdef";
    const char name[] = {'s', digits[id >> 8u], digits[(id >> 4u) & 15u], digits[id & 15u], 0};
    const LaiuePersistSectionDesc desc = {.structSize = sizeof(desc), .name = name};
    if (arena)
    {
        uint8_t *record = LaiueArenaTake(arena, 64u, 1u, 1u);
        Expect(record != NULL, "record fits its workspace");
        for (uint32_t i = 0u; i < 64u; ++i)
            record[i] = (uint8_t)(id + i);
        return LaiuePersistDocumentAddBorrowed(document, &desc, record, 64u) == LAIUE_PERSIST_OK;
    }
    LaiuePersistSectionWriter *writer = NULL;
    const size_t before = liveBytes;
    const LaiuePersistStatus status = LaiuePersistDocumentBeginSection(document, &desc, &writer);
    if (status != LAIUE_PERSIST_OK)
    {
        Expect(status == LAIUE_PERSIST_OUT_OF_MEMORY && writer == NULL && liveBytes == before,
               "failed begin preserves the document");
        return false;
    }

    /* Each call stays within one block. Fill the first incrementally, then
     * add nine full blocks to exercise both creation and growth of the table. */
    static const uint8_t data[LAIUE_PERSIST_LZ_BLOCK_SIZE] = {0};
    static const uint32_t first[] = {64u, 1024u - 64u, 16384u - 1024u, sizeof(data) - 16384u};
    const size_t retained = liveBytes;
    const uint32_t parts = sizeof(first) / sizeof(first[0]);
    uint64_t written = 0u;
    for (uint32_t i = 0u; i < (large ? parts + 9u : 1u); ++i)
    {
        const uint32_t length = i < parts ? first[i] : LAIUE_PERSIST_LZ_BLOCK_SIZE;
        if (!LaiuePersistSectionWrite(writer, data, length))
        {
            const uint32_t attempts = calls;
            Expect(LaiuePersistSectionSize(writer) == written, "failed write keeps the prefix");
            Expect(!LaiuePersistWriteU8(writer, 1u) && calls == attempts &&
                       LaiuePersistSectionSize(writer) == written,
                   "writer failure is sticky");
            Expect(LaiuePersistSectionEnd(writer) == LAIUE_PERSIST_OUT_OF_MEMORY &&
                       liveBytes == retained,
                   "end discards only the failed section");
            return false;
        }
        written += length;
        Expect(LaiuePersistSectionSize(writer) == written, "section size after append");
    }
    Expect(LaiuePersistSectionEnd(writer) == LAIUE_PERSIST_OK, "finish section");
    return true;
}

static void CheckFailure(void)
{
    Expect(failAt != 0u && calls >= failAt, "failure without injection");
    failAt = 0u;
}

static void TestCopyRemaining(void)
{
    static PersistEntry entries[] = {{.name = "a"}, {.name = "b"}, {.name = "c"}};
    LaiuePersistReader reader = {.entries = entries, .count = 3u};
    const LaiuePersistDocumentDesc desc = {.structSize = sizeof(desc)};
    LaiuePersistDocument *doc = NULL;
    Expect(LaiuePersistDocumentCreate(&desc, &doc) == LAIUE_PERSIST_OK &&
               LaiuePersistDocumentCopySection(doc, &reader, 2u) == LAIUE_PERSIST_OK &&
               LaiuePersistDocumentCopySection(doc, &reader, 0u) == LAIUE_PERSIST_OK,
           "seed unordered sections");
    /* No sorting, even if the single match is at the end. */
    LaiuePersistReader single = {.entries = entries, .count = 1u};
    failAt = calls + 1u;
    Expect(LaiuePersistDocumentCopyRemaining(doc, &single) == LAIUE_PERSIST_OK && doc->count == 2u,
           "one name in an unordered document needs no temporary index");
    failAt = 0u;
    const size_t retained = liveBytes;
    failAt = calls + 1u;
    Expect(LaiuePersistDocumentCopyRemaining(doc, &reader) == LAIUE_PERSIST_OUT_OF_MEMORY &&
               liveBytes == retained && doc->count == 2u && doc->sections[0].source.index == 2u &&
               doc->sections[1].source.index == 0u,
           "failed index allocation preserves original sections");
    CheckFailure();
    Expect(LaiuePersistDocumentCopyRemaining(doc, &reader) == LAIUE_PERSIST_OK &&
               doc->count == 3u && doc->sections[0].source.index == 2u &&
               doc->sections[1].source.index == 0u && doc->sections[2].source.index == 1u,
           "retry appends only the missing section");
    LaiuePersistDocumentDestroy(doc);

    Expect(LaiuePersistDocumentCreate(&desc, &doc) == LAIUE_PERSIST_OK &&
               LaiuePersistDocumentCopyRemaining(doc, &reader) == LAIUE_PERSIST_OK,
           "seed sorted sections");
    const uint32_t before = calls;
    failAt = before + 1u;
    Expect(LaiuePersistDocumentCopyRemaining(doc, &reader) == LAIUE_PERSIST_OK && calls == before &&
               doc->count == 3u,
           "sorted full overlap needs no index allocation");
    failAt = 0u;
    LaiuePersistDocumentDestroy(doc);
    Expect(liveBytes == 0u, "copy releases every allocation");
}

static void TestCopyGrowthFailure(const char *names)
{
    static PersistEntry entries[] = {
        {.name = "b"}, {.name = "p", .flags = 0x80u}, {.name = "q"}, {.name = "r"}};
    LaiuePersistReader reader = {.entries = entries, .count = 4u};
    const LaiuePersistDocumentDesc desc = {.structSize = sizeof(desc)};
    LaiuePersistDocument *doc = NULL;
    Expect(LaiuePersistDocumentCreate(&desc, &doc) == LAIUE_PERSIST_OK, "create for copy growth");
    for (uint32_t i = 0u; i < 15u; ++i)
    {
        const char name[] = {names[i], 0};
        const LaiuePersistSectionDesc section = {.structSize = sizeof(section), .name = name};
        Expect(LaiuePersistDocumentAddBorrowed(doc, &section, &names[i], 1u) == LAIUE_PERSIST_OK,
               "seed borrowed sections");
    }

    /* One missing section fits before growth. Allow any temporary index allocation. */
    const size_t retained = liveBytes;
    rejectGrowthOf = doc->sections;
    const LaiuePersistStatus status = LaiuePersistDocumentCopyRemaining(doc, &reader);
    rejectGrowthOf = NULL;
    Expect(status == LAIUE_PERSIST_OUT_OF_MEMORY && liveBytes == retained && doc->count == 15u,
           "failed growth must not retain a partial copy");
    for (uint32_t i = 0u; i < doc->count; ++i)
    {
        const PersistSection *section = &doc->sections[i];
        Expect(section->kind == PERSIST_SECTION_BORROWED && section->name[0] == names[i] &&
                   section->name[1] == 0 && section->borrowed.bytes == (const uint8_t *)&names[i] &&
                   section->borrowed.size == 1u,
               "original sections survive failed growth without reader references");
    }
    LaiuePersistReader retry = {.entries = entries, .count = 4u};
    Expect(LaiuePersistDocumentCopyRemaining(doc, &retry) == LAIUE_PERSIST_OK && doc->count == 18u,
           "retry copies only missing sections");
    for (uint32_t i = 1u; i < retry.count; ++i)
    {
        const PersistSection *section = &doc->sections[15u + i - 1u];
        Expect(section->kind == PERSIST_SECTION_COPIED && section->source.reader == &retry &&
                   section->source.index == i && section->flags == entries[i].flags &&
                   PersistNameCompare(section->name, entries[i].name) == 0,
               "retry uses only the replacement reader and retains unknown flags");
    }
    LaiuePersistDocumentDestroy(doc);
    Expect(liveBytes == 0u, "copy growth releases every allocation");
}

static void TestBulkCopy(void)
{
    static PersistEntry entries[1024];
    static const char digits[] = "0123456789abcdef";
    LaiuePersistReader reader = {.entries = entries, .count = 1024u};
    for (uint32_t i = 0u; i < reader.count; ++i)
    {
        entries[i].name[0] = digits[i >> 8u];
        entries[i].name[1] = digits[(i >> 4u) & 15u];
        entries[i].name[2] = digits[i & 15u];
    }
    const LaiuePersistDocumentDesc desc = {.structSize = sizeof(desc)};
    LaiuePersistDocument *doc = NULL;
    Expect(LaiuePersistDocumentCreate(&desc, &doc) == LAIUE_PERSIST_OK, "create for bulk copy");
    const uint32_t before = calls;
    const size_t initial = liveBytes;
    Expect(LaiuePersistDocumentCopyRemaining(doc, &reader) == LAIUE_PERSIST_OK &&
               doc->count == reader.count,
           "copy full directory");
    LaiueTestRuntimeWrite("persist bulk copy allocations=");
    WriteNumber(calls - before);
    LaiueTestRuntimeWrite(", section bytes=");
    WriteNumber(liveBytes - initial);
    LaiueTestRuntimeWrite("\n");
    Expect(calls == before + 1u && liveBytes - initial == sizeof(PersistSection) * reader.count,
           "reserve the full directory once without excess capacity");
    LaiuePersistDocumentDestroy(doc);
    Expect(liveBytes == 0u, "bulk copy releases its storage");
}

static uint32_t BuildDocument(uint32_t reject, LaiueArenaV1 *arena)
{
    calls = 0u;
    failAt = reject;
    const LaiuePersistDocumentDesc desc = {.structSize = sizeof(desc)};
    LaiuePersistDocument *document = NULL;
    const LaiuePersistStatus status = LaiuePersistDocumentCreate(&desc, &document);
    if (status != LAIUE_PERSIST_OK)
    {
        CheckFailure();
        Expect(status == LAIUE_PERSIST_OUT_OF_MEMORY && document == NULL && liveBytes == 0u,
               "failed creation leaks nothing");
        Expect(LaiuePersistDocumentCreate(&desc, &document) == LAIUE_PERSIST_OK, "retry create");
    }
    /* The seventeenth section grows the document's own section array. */
    const uint32_t count = arena ? 1024u : 17u;
    for (uint32_t i = 0u; i < count; ++i)
    {
        const bool large = !arena && i + 1u == count;
        if (!AddSection(document, i, large, arena))
        {
            CheckFailure();
            Expect(AddSection(document, i, large, arena), "retry the same section");
        }
    }
    Expect(failAt == 0u, "every injected failure must surface");
    const size_t retained = liveBytes;
    LaiuePersistDocumentDestroy(document);
    Expect(liveBytes == 0u, "document releases every allocation");
    if (arena)
    {
        LaiueTestRuntimeWrite("persist 1024 x 64 B, document + workspace bytes=");
        WriteNumber(retained + arena->capacity + sizeof(*arena));
        LaiueTestRuntimeWrite(", allocation calls=");
        WriteNumber(calls);
        LaiueTestRuntimeWrite("\n");
        Expect(arena->highWater == arena->capacity && retained < 256u * 1024u,
               "borrowed payloads require only document metadata");
    }
    return calls;
}

LAIUE_TEST_ENTRY(PersistFailureTestEntryPoint)
{
    const uint32_t allocations = BuildDocument(0u, NULL);
    Expect(allocations != 0u, "document allocations are tracked");
    for (uint32_t i = 1u; i <= allocations; ++i)
        (void)BuildDocument(i, NULL);
    LaiueTestRuntimeWrite("persist allocation failures recovered=");
    WriteNumber(allocations);
    LaiueTestRuntimeWrite("\n");
    static uint8_t bytes[1024u * 64u];
    LaiueArenaV1 arena;
    Expect(LaiueArenaInit(&arena, bytes, sizeof(bytes)), "initialize workspace");
    (void)BuildDocument(0u, &arena);
    TestBulkCopy();
    TestCopyRemaining();
    TestCopyGrowthFailure("abcdefghijklmno");
    /* With q and r still before z, growth fails during the merge. */
    TestCopyGrowthFailure("znmlkjihgfedcba");
    LAIUE_TEST_SUCCESS();
}
