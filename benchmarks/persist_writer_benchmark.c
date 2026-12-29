/* Measure document assembly, without a file or codec. LAIUE_PERSIST_ARENA=1
 * copies the same data into one reusable workspace for AddBorrowed. */
#include "arena/arena.h"
#include "benchmark_csv.h"
#include "persist/persist.h"
#include "platform/system.h"

#include <string.h>

#define BLOCK_BYTES (256u * 1024u)
#define MAX_SECTIONS 1024u

typedef struct Scenario
{
    const char *name;
    uint32_t sections;
    uint32_t bytes; /* zero selects the mixed size pattern */
    uint32_t step;  /* zero writes the whole section at once */
    uint32_t batch;
} Scenario;

typedef struct Verification
{
    uint64_t bytes;
    uint64_t writes;
    uint64_t checksum;
} Verification;

static uint8_t input[4u * BLOCK_BYTES + MAX_SECTIONS];
static char names[MAX_SECTIONS][5];
static uint32_t sizes[MAX_SECTIONS];

static void Fail(const char *operation, LaiuePersistStatus status)
{
    LaiueTestRuntimeWrite(operation);
    LaiueTestRuntimeWrite(" failed: ");
    LaiueTestRuntimeWrite(LaiuePersistStatusName(status));
    LaiueTestRuntimeWrite("\n");
    LaiueTestRuntimeExit(1);
}

static void WriteDocument(const Scenario *scenario, Verification *verify, LaiueArenaV1 *arena)
{
    const LaiuePersistDocumentDesc desc = {sizeof(desc), 1u, 1u};
    LaiuePersistDocument *document = NULL;
    LaiuePersistStatus status = LaiuePersistDocumentCreate(&desc, &document);
    if (status != LAIUE_PERSIST_OK)
        Fail("create", status);
    for (uint32_t i = 0u; i < scenario->sections; ++i)
    {
        const LaiuePersistSectionDesc section = {sizeof(section), names[i], 1u, 0u, i};
        LaiuePersistSectionWriter *writer = NULL;
        const size_t mark = arena ? arena->used : 0u;
        if (!arena)
        {
            status = LaiuePersistDocumentBeginSection(document, &section, &writer);
            if (status != LAIUE_PERSIST_OK)
                Fail("begin", status);
        }
        const uint32_t size = sizes[i];
        const uint32_t step = scenario->step ? scenario->step : size;
        for (uint32_t offset = 0u; offset < size;)
        {
            const uint32_t part = size - offset < step ? size - offset : step;
            if (arena)
            {
                void *buffer = LaiueArenaTake(arena, part, 1u, 1u);
                if (!buffer)
                    Fail("arena", LAIUE_PERSIST_OUT_OF_MEMORY);
                memcpy(buffer, input + i + offset, part);
            }
            else if (!LaiuePersistSectionWrite(writer, input + i + offset, part))
                Fail("write", LaiuePersistSectionEnd(writer));
            offset += part;
            if (verify != NULL)
            {
                const uint64_t observed =
                    arena ? arena->used - mark : LaiuePersistSectionSize(writer);
                if (observed != offset)
                    Fail("section size", LAIUE_PERSIST_CORRUPT);
                verify->checksum = verify->checksum * 31u + observed;
                ++verify->writes;
                verify->bytes += part;
            }
        }
        if (arena && verify && memcmp(arena->data + mark, input + i, size) != 0)
            Fail("payload", LAIUE_PERSIST_CORRUPT);
        status = arena
                     ? LaiuePersistDocumentAddBorrowed(document, &section, arena->data + mark, size)
                     : LaiuePersistSectionEnd(writer);
        if (status != LAIUE_PERSIST_OK)
            Fail("end", status);
    }
    LaiuePersistDocumentDestroy(document);
    if (arena && !LaiueArenaRewind(arena, 0u))
        Fail("rewind", LAIUE_PERSIST_INVALID_ARGUMENT);
}

static void Measure(const Scenario *scenario)
{
    static const uint32_t mixed[] = {1u, 64u, 128u, 512u, 4095u, 4096u, 4097u, 65536u};
    size_t bytes = 0u;
    for (uint32_t i = 0u; i < scenario->sections; ++i)
    {
        sizes[i] = scenario->bytes ? scenario->bytes : mixed[i % (sizeof(mixed) / sizeof(*mixed))];
        bytes += sizes[i];
    }
    LaiueArenaV1 workspace;
    char option[2] = {0};
    const bool reuse =
        PlatformGetEnvironmentUtf8("LAIUE_PERSIST_ARENA", option, sizeof(option)) == 1u &&
        option[0] == '1';
    if (reuse && !LaiueArenaInit(&workspace, PlatformAllocate(bytes, false), bytes))
        Fail("allocate workspace", LAIUE_PERSIST_OUT_OF_MEMORY);
    LaiueArenaV1 *arena = reuse ? &workspace : NULL;
    Verification verify = {0};
    WriteDocument(scenario, &verify, arena);

    /* A fixed number of documents would heavily overrun on allocators that
     * reserve a full 256 KiB block for every short section. */
    uint64_t documents = 0u;
    uint64_t elapsed;
    const uint64_t start = PlatformMonotonicNanoseconds();
    do
    {
        for (uint32_t i = 0u; i < scenario->batch; ++i)
            WriteDocument(scenario, NULL, arena);
        documents += scenario->batch;
        elapsed = PlatformMonotonicNanoseconds() - start;
    } while (elapsed < UINT64_C(35000000));

    LaiueTestRuntimeWrite(scenario->name);
    BenchmarkColumn(scenario->sections);
    BenchmarkColumn(verify.bytes);
    BenchmarkColumn(verify.writes);
    BenchmarkColumn(documents);
    BenchmarkColumn(elapsed);
    BenchmarkColumn((elapsed + documents / 2u) / documents);
    BenchmarkColumn(verify.checksum);
    BenchmarkColumn(arena ? arena->highWater : 0u);
    LaiueTestRuntimeWrite("\n");
    if (arena)
        PlatformFree(arena->data);
}

static bool SameName(const char *a, const char *b)
{
    while (*a && *a == *b)
    {
        ++a;
        ++b;
    }
    return *a == *b;
}

LAIUE_TEST_ENTRY(PersistWriterBenchmarkEntryPoint)
{
    static const Scenario scenarios[] = {
        {"single_64", 1u, 64u, 0u, 128u},
        {"small_256", 256u, 64u, 0u, 1u},
        {"small_1024", MAX_SECTIONS, 64u, 0u, 1u},
        {"small_8byte_writes", 256u, 64u, 8u, 1u},
        {"medium_4k", 64u, 4096u, 0u, 1u},
        {"medium_32byte_writes", 64u, 4096u, 32u, 1u},
        {"medium_64k", 16u, 65536u, 0u, 1u},
        {"mixed", 128u, 0u, 0u, 1u},
        {"block", 1u, BLOCK_BYTES, 0u, 8u},
        {"block_plus_one", 1u, BLOCK_BYTES + 1u, 0u, 8u},
        {"four_blocks", 1u, 4u * BLOCK_BYTES, 0u, 4u},
        {"cross_blocks_127byte_writes", 1u, 4u * BLOCK_BYTES, 127u, 1u},
    };
    for (uint32_t i = 0u; i < sizeof(input); ++i)
        input[i] = (uint8_t)(i * 37u + (i >> 11u));
    for (uint32_t i = 0u; i < MAX_SECTIONS; ++i)
    {
        uint32_t value = i;
        for (uint32_t j = 4u; j != 0u; --j)
        {
            names[i][j - 1u] = (char)('0' + value % 10u);
            value /= 10u;
        }
    }
    LaiueTestRuntimeWrite("scenario,sections,bytes_per_doc,writes_per_doc,documents,elapsed_ns,"
                          "ns_per_doc,size_checksum,workspace_bytes\n");
    /* A fresh process per scenario separates allocator warm-up from
     * the history of the preceding workloads. */
    char scenario[64] = {0};
    const uint32_t length =
        PlatformGetEnvironmentUtf8("LAIUE_PERSIST_BENCHMARK", scenario, sizeof(scenario));
    for (uint32_t i = 0u; i < sizeof(scenarios) / sizeof(*scenarios); ++i)
        if (length == 0u || (length < sizeof(scenario) && SameName(scenario, scenarios[i].name)))
        {
            Measure(&scenarios[i]);
            if (length)
                LaiueTestRuntimeExit(0);
        }
    if (length)
        LaiueTestRuntimeExit(2);
    LAIUE_TEST_SUCCESS();
}
