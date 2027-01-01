#include "persist/persist_internal.h"
#include "test_runtime.h"

#define SECTIONS 1024u
#define BYTES 64u

static uint32_t writes, flushes, reads, lastReadSize, shortWriteAt;
static size_t requested;
static bool failFlush, failRead, shortRead, damageLast, failAllocation;
static PersistProgressCounters *cancelAtFlush;
static PersistProgressCounters *cancelOnRead;

void *PersistIoAllocate(size_t size, bool zero)
{
    requested += size;
    if (failAllocation)
    {
        failAllocation = false;
        return NULL;
    }
    return PlatformAllocate(size, zero);
}

static void Check(bool condition, const char *message)
{
    if (!condition)
    {
        LaiueTestRuntimeWrite(message);
        LaiueTestRuntimeWrite("\n");
        LaiueTestRuntimeExit(1);
    }
}

bool PersistTestWrite(PlatformWriteFile *file, const void *bytes, uint32_t count)
{
    if (++writes != shortWriteAt)
        return PlatformFileWrite(file, bytes, count);
    Check(count > 1u && PlatformFileWrite(file, bytes, count / 2u), "partial final write");
    return false;
}

bool PersistTestFlush(PlatformWriteFile *file)
{
    ++flushes;
    if (failFlush || !PlatformFileFlush(file))
        return false;
    if (cancelAtFlush)
        PlatformAtomicStoreU32Release(&cancelAtFlush->cancel, 1u);
    return true;
}

bool PersistTestReadAt(PlatformReadFile *file, uint64_t offset, void *buffer, uint32_t count,
                       uint32_t *outRead)
{
    ++reads;
    lastReadSize = count;
    if (failRead && offset == PERSIST_PROLOGUE_SIZE)
    {
        *outRead = 0u;
        return false;
    }
    if (shortRead && offset == PERSIST_PROLOGUE_SIZE && count)
        --count;
    if (!PlatformFileReadAt(file, offset, buffer, count, outRead))
        return false;
    if (cancelOnRead && offset == PERSIST_PROLOGUE_SIZE)
        PlatformAtomicStoreU32Release(&cancelOnRead->cancel, 1u);
    const uint32_t last = PERSIST_PROLOGUE_SIZE + SECTIONS * BYTES - 1u;
    if (damageLast && offset <= last && last - offset < *outRead)
        ((uint8_t *)buffer)[last - offset] ^= 1u;
    return true;
}

static void PrintCount(const char *label, size_t count)
{
    char digits[21] = {0};
    uint32_t index = 20u;
    do
    {
        digits[--index] = (char)('0' + count % 10u);
        count /= 10u;
    } while (count != 0u);
    LaiueTestRuntimeWrite(label);
    LaiueTestRuntimeWrite(digits + index);
}

static void Missing(const char *path)
{
    PlatformPathInformation info;
    Check(PlatformGetPathInformationUtf8(path, &info) && !info.exists, "unexpected file");
}

static void Verify(const char *path, uint8_t generation)
{
    const LaiuePersistOpenDesc open = {
        .structSize = sizeof(open), .path = path, .verify = LAIUE_PERSIST_VERIFY_FULL};
    LaiuePersistReader *reader = NULL;
    Check(LaiuePersistOpen(&open, &reader, NULL) == LAIUE_PERSIST_OK, "saved file intact");
    uint8_t bytes[BYTES];
    Check(LaiuePersistReaderRead(reader, SECTIONS - 1u, bytes, sizeof(bytes)) == LAIUE_PERSIST_OK &&
              bytes[0] == generation,
          "saved generation unchanged");
    LaiuePersistClose(reader);
}

static const char digits[] = "0123456789abcdef";

static LaiuePersistDocument *Document(uint32_t count, const uint8_t *data, size_t size)
{
    const LaiuePersistDocumentDesc desc = {sizeof(desc), 1u, 1u};
    LaiuePersistDocument *document = NULL;
    Check(LaiuePersistDocumentCreate(&desc, &document) == LAIUE_PERSIST_OK, "create document");
    for (uint32_t i = 0u; i < count; ++i)
    {
        const char name[] = {'s',
                             digits[i >> 12u],
                             digits[(i >> 8u) & 15u],
                             digits[(i >> 4u) & 15u],
                             digits[i & 15u],
                             0};
        const LaiuePersistSectionDesc section = {.structSize = sizeof(section), .name = name};
        Check(LaiuePersistDocumentAddBorrowed(document, &section, data, size) == LAIUE_PERSIST_OK,
              "add section");
    }
    return document;
}

static void TestCompressedRead(const char *path)
{
    /* The directory alone fills a codec block. Only one section has data. */
    static uint8_t input[8192], output[sizeof(input) + 2u];
    for (size_t i = sizeof(input) / 2u; i < sizeof(input); i += sizeof(uint32_t))
        PersistStoreU32(input + i, (uint32_t)i);
    LaiuePersistDocument *document =
        Document(LAIUE_PERSIST_LZ_BLOCK_SIZE / PERSIST_ENTRY_SIZE, NULL, 0u);
    const LaiuePersistSectionDesc section = {.structSize = sizeof(section), .name = "first"};
    const LaiuePersistSaveDesc save = {
        .structSize = sizeof(save), .path = path, .codec = LAIUE_PERSIST_CODEC_LZ};
    Check(LaiuePersistDocumentAddBorrowed(document, &section, input, sizeof(input)) ==
                  LAIUE_PERSIST_OK &&
              LaiuePersistSave(document, &save) == LAIUE_PERSIST_OK,
          "save compressed section");
    LaiuePersistDocumentDestroy(document);

    const LaiuePersistOpenDesc open = {.structSize = sizeof(open), .path = path};
    LaiuePersistReader *reader = NULL;
    LaiuePersistSectionInfo info = {.structSize = sizeof(info)};
    Check(LaiuePersistOpen(&open, &reader, NULL) == LAIUE_PERSIST_OK &&
              LaiuePersistReaderGetSection(reader, 0u, &info) && info.rawSize == sizeof(input) &&
              info.storedSize < sizeof(input),
          "first section is compressed");
    reads = 0u;
    Check(LaiuePersistReaderRead(reader, 0u, output + 1, sizeof(input) - 1u) ==
                  LAIUE_PERSIST_BUFFER_TOO_SMALL &&
              !reads,
          "reject short output before reading");
    failRead = true;
    Check(LaiuePersistReaderRead(reader, 0u, output + 1, sizeof(input)) == LAIUE_PERSIST_IO_ERROR,
          "compressed read error");
    failRead = false;
    shortRead = true;
    Check(LaiuePersistReaderRead(reader, 0u, output + 1, sizeof(input)) == LAIUE_PERSIST_CORRUPT,
          "truncated compressed section");
    shortRead = false;
    failAllocation = true;
    Check(LaiuePersistReaderRead(reader, 0u, output + 1, sizeof(input)) ==
              LAIUE_PERSIST_OUT_OF_MEMORY,
          "compressed read allocation failure");

    memset(output, 0xa5, sizeof(output));
    reads = 0u;
    requested = 0u;
    Check(LaiuePersistReaderRead(reader, 0u, output + 1, sizeof(input)) == LAIUE_PERSIST_OK &&
              output[0] == 0xa5 && output[sizeof(output) - 1u] == 0xa5 &&
              memcmp(output + 1, input, sizeof(input)) == 0,
          "retry compressed read within bounds");
    LaiuePersistClose(reader);
    Check(PlatformFileDeleteUtf8(path), "cleanup compressed file");
    PrintCount("persist_io lz_reads=", reads);
    PrintCount(" lz_alloc_bytes=", requested);
    PrintCount(" lz_stored_bytes=", (size_t)info.storedSize);
    LaiueTestRuntimeWrite("\n");
    Check(reads == 1u && lastReadSize == info.storedSize && requested <= info.storedSize,
          "read and buffer only the compressed section");
}

LAIUE_TEST_ENTRY(PersistIoTestEntryPoint)
{
    char path[] = "persist_io_000000000000";
    static char backup[PERSIST_PATH_CAPACITY], temporary[PERSIST_PATH_CAPACITY];
    uint8_t random[6];
    Check(PlatformRandomBytes(random, sizeof(random)), "random filename");
    for (uint32_t i = 0u; i < sizeof(random); ++i)
    {
        path[11u + 2u * i] = digits[random[i] >> 4u];
        path[12u + 2u * i] = digits[random[i] & 15u];
    }
    Check(PersistBuildPath(path, ".1", backup) && PersistBuildPath(path, ".tmp", temporary),
          "fixture paths");
    Missing(path);
    Missing(backup);
    Missing(temporary);

    uint8_t data[BYTES] = {1u};
    LaiuePersistDocument *document = Document(SECTIONS, data, sizeof(data));
    const LaiuePersistSaveDesc save = {.structSize = sizeof(save), .path = path, .backupCount = 1u};
    Check(LaiuePersistSave(document, &save) == LAIUE_PERSIST_OK, "save first generation");
    data[0] = 2u;
    writes = flushes = 0u;
    requested = 0u;
    Check(LaiuePersistSave(document, &save) == LAIUE_PERSIST_OK && flushes == 1u,
          "save and sync second generation");
    const uint32_t writeCount = writes;
    const size_t saveBytes = requested;
    LaiuePersistOpenDesc open = {
        .structSize = sizeof(open), .path = path, .verify = LAIUE_PERSIST_VERIFY_STRUCTURE};
    LaiuePersistReader *reader = NULL;
    reads = 0u;
    Check(LaiuePersistOpen(&open, &reader, NULL) == LAIUE_PERSIST_OK, "structure");
    LaiuePersistClose(reader);
    const uint32_t structure = reads;
    open.verify = LAIUE_PERSIST_VERIFY_FULL;
    reads = 0u;
    requested = 0u;
    Check(LaiuePersistOpen(&open, &reader, NULL) == LAIUE_PERSIST_OK, "full verification");
    LaiuePersistClose(reader);
    const uint32_t full = reads;
    PrintCount("persist_io writes=", writeCount);
    PrintCount(" structure_reads=", structure);
    PrintCount(" full_reads=", full);
    PrintCount(" save_alloc_bytes=", saveBytes);
    PrintCount(" full_alloc_bytes=", requested);
    LaiueTestRuntimeWrite("\n");

    failRead = true;
    Check(LaiuePersistOpen(&open, &reader, NULL) == LAIUE_PERSIST_IO_ERROR && reader == NULL,
          "payload read error");
    failRead = false;
    damageLast = true;
    Check(LaiuePersistOpen(&open, &reader, NULL) == LAIUE_PERSIST_CORRUPT && reader == NULL,
          "last section CRC");
    damageLast = false;

    PersistProgressCounters reading = {0};
    cancelOnRead = &reading;
    reads = 0u;
    Check(PersistOpenRun(&open, &reader, NULL, &reading) == LAIUE_PERSIST_CANCELLED &&
              reader == NULL && reads == 4u,
          "cancel between sections even after a combined read");
    cancelOnRead = NULL;

    data[0] = 3u;
    for (uint32_t fault = 0u; fault < 3u; ++fault)
    {
        PersistProgressCounters progress = {0};
        writes = flushes = 0u;
        shortWriteAt = fault == 0u ? writeCount : 0u;
        failFlush = fault == 1u;
        cancelAtFlush = fault == 2u ? &progress : NULL;
        const LaiuePersistStatus expected =
            cancelAtFlush ? LAIUE_PERSIST_CANCELLED : LAIUE_PERSIST_IO_ERROR;
        Check(PersistSaveRun(document, &save, &progress) == expected && writes == writeCount &&
                  flushes == (shortWriteAt ? 0u : 1u),
              "failed save stops without retry");
        cancelAtFlush = NULL;
        Missing(temporary);
        Verify(path, 2u);
        Verify(backup, 1u);
    }
    LaiuePersistDocumentDestroy(document);

    /* Copy the current generation over itself. The backup must rotate only
     * on success, even when the fault is in the last byte of a read window. */
    open.verify = LAIUE_PERSIST_VERIFY_STRUCTURE;
    Check(LaiuePersistOpen(&open, &reader, NULL) == LAIUE_PERSIST_OK, "open copy source");
    document = Document(0u, NULL, 0u);
    Check(LaiuePersistDocumentCopyRemaining(document, reader) == LAIUE_PERSIST_OK,
          "copy remaining sections");
    for (uint32_t fault = 0u; fault < 4u; ++fault)
    {
        PersistProgressCounters progress = {0};
        reads = flushes = 0u;
        failRead = fault == 0u;
        shortRead = fault == 1u;
        damageLast = fault == 2u;
        cancelOnRead = fault == 3u ? &progress : NULL;
        const LaiuePersistStatus expected = failRead       ? LAIUE_PERSIST_IO_ERROR
                                            : cancelOnRead ? LAIUE_PERSIST_CANCELLED
                                                           : LAIUE_PERSIST_CORRUPT;
        Check(PersistSaveRun(document, &save, &progress) == expected && !flushes &&
                  (damageLast || reads == 1u),
              "failed copy stops before sync");
        failRead = shortRead = damageLast = false;
        cancelOnRead = NULL;
        Missing(temporary);
        Verify(path, 2u);
        Verify(backup, 1u);
    }

    reads = writes = flushes = 0u;
    requested = 0u;
    Check(LaiuePersistSave(document, &save) == LAIUE_PERSIST_OK && flushes == 1u,
          "retry copied sections");
    PrintCount("persist_io copy_reads=", reads);
    PrintCount(" copy_writes=", writes);
    PrintCount(" copy_alloc_bytes=", requested);
    LaiueTestRuntimeWrite("\n");
    /* The original copy path allocated the largest stored section. */
    const bool boundedCopy = reads && reads <= 4u && requested <= saveBytes + BYTES;
    LaiuePersistDocumentDestroy(document);
    LaiuePersistClose(reader);
    Missing(temporary);
    Verify(path, 2u);
    Verify(backup, 2u);
    Check(PlatformFileDeleteUtf8(path) && PlatformFileDeleteUtf8(backup), "cleanup");
    Check(writeCount <= 19u && structure == 3u && full == 4u, "bounded section I/O");
    Check(boundedCopy, "bounded copy reads and allocations");
    TestCompressedRead(path);
    open.verify = LAIUE_PERSIST_VERIFY_FULL;

    /* A small document uses both backup path slots before rotating files. */
    static uint8_t block[1024] = {1u};
    document = Document(32u, block, sizeof(block));
    Check(LaiuePersistSave(document, &save) == LAIUE_PERSIST_OK, "save 1 KiB sections");
    block[0] = 2u;
    writes = 0u;
    Check(LaiuePersistSave(document, &save) == LAIUE_PERSIST_OK && writes <= 19u,
          "batch 1 KiB sections before rotation");
    LaiuePersistDocumentDestroy(document);
    for (uint8_t generation = 1u; generation <= 2u; ++generation)
    {
        open.path = generation == 1u ? backup : path;
        Check(LaiuePersistOpen(&open, &reader, NULL) == LAIUE_PERSIST_OK &&
                  LaiuePersistReaderRead(reader, 31u, block, sizeof(block)) == LAIUE_PERSIST_OK &&
                  block[0] == generation,
              "rotated path identifies the right file");
        LaiuePersistClose(reader);
        Check(PlatformFileDeleteUtf8(open.path), "cleanup rotated file");
    }

    /* With no payload the first directory block starts at the end of the prologue. */
    document = Document(PERSIST_IO_CHUNK / PERSIST_ENTRY_SIZE + 1u, NULL, 0u);
    Check(LaiuePersistSave(document, &save) == LAIUE_PERSIST_OK, "save empty sections");
    LaiuePersistDocumentDestroy(document);
    PersistProgressCounters directory = {0};
    cancelOnRead = &directory;
    reads = 0u;
    const LaiuePersistStatus result = PersistOpenRun(&open, &reader, NULL, &directory);
    cancelOnRead = NULL;
    if (reader != NULL)
        LaiuePersistClose(reader);
    Check(PlatformFileDeleteUtf8(path), "cleanup empty sections");
    Check(result == LAIUE_PERSIST_CANCELLED && reads == 3u,
          "cancel before the second directory block");
    LAIUE_TEST_SUCCESS();
}
