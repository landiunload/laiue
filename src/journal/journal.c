#include "journal/journal.h"
#include "platform/journal_io.h"

#include <string.h>

/* Versioned file marker, then contiguous little-endian records:
 * sequence u64, length u32, reserved u32, payload, SHA-256(header + payload). */
static const uint8_t marker[16] = {'L', 'A', 'I', 'U', 'E', 'J', 'N', 'L', 1};
enum
{
    HEADER = 16,
    DIGEST = 32,
    OVERHEAD = HEADER + DIGEST
};

struct LaiueJournal
{
    PlatformJournalFile file;
    uint64_t length;
    uint64_t sequence;
    uint32_t limit;
    uint32_t fault;
    bool replaying;
};

static uint64_t ReadField(const uint8_t *src)
{
    unsigned count = 8u;
    uint64_t value = 0u;
    while (count)
        value = (value << 8u) | src[--count];
    return value;
}

static void WriteField(uint8_t *dst, uint64_t value)
{
    for (unsigned i = 0; i < 8; ++i)
    {
        dst[i] = (uint8_t)value;
        value >>= 8u;
    }
}

static uint32_t CheckLength(LaiueJournal *journal)
{
    uint64_t length;
    if (!PlatformJournalSize(&journal->file, &length))
        return LAIUE_JOURNAL_IO_ERROR;
    return length == journal->length ? LAIUE_JOURNAL_OK : LAIUE_JOURNAL_CORRUPT;
}

/* Validate all lengths against the remaining file before allocating. Never
 * treat a short final record as EOF, and never truncate during recovery. */
static uint32_t Scan(LaiueJournal *journal, LaiueJournalVisitor visitor, void *context)
{
    uint8_t header[HEADER];
    if (journal->length < sizeof(marker))
        return LAIUE_JOURNAL_CORRUPT;
    if (!PlatformJournalRead(&journal->file, 0u, header, sizeof(header)))
        return LAIUE_JOURNAL_IO_ERROR;
    if (memcmp(header, marker, sizeof(marker)) != 0)
        return LAIUE_JOURNAL_CORRUPT;

    uint64_t sequence = 0u;
    uint64_t offset = sizeof(marker);
    uint8_t *record = NULL;
    uint32_t capacity = 0u;
    uint32_t status = LAIUE_JOURNAL_OK;
    while (offset < journal->length)
    {
        const uint64_t left = journal->length - offset;
        if (left < OVERHEAD)
        {
            status = LAIUE_JOURNAL_CORRUPT;
            break;
        }
        if (!PlatformJournalRead(&journal->file, offset, header, HEADER))
        {
            status = LAIUE_JOURNAL_IO_ERROR;
            break;
        }
        /* Read the reserved field together with length. Any non-zero
         * reserved bit exceeds the format limit. */
        const uint64_t length = ReadField(header + 8);
        if (ReadField(header) != sequence + 1u || length > left - OVERHEAD ||
            length > (uint64_t)LAIUE_JOURNAL_MAX_RECORD_BYTES)
        {
            status = LAIUE_JOURNAL_CORRUPT;
            break;
        }
        if (length > journal->limit)
        {
            status = LAIUE_JOURNAL_LIMIT;
            break;
        }
        const uint32_t size = (uint32_t)length;
        if (capacity < size + OVERHEAD)
        {
            PlatformFree(record);
            capacity = size + OVERHEAD;
            record = PlatformAllocate(capacity, false);
            if (!record)
            {
                status = LAIUE_JOURNAL_OUT_OF_MEMORY;
                break;
            }
        }
        memcpy(record, header, HEADER);
        uint8_t digest[DIGEST];
        if (!PlatformJournalRead(&journal->file, offset + HEADER, record + HEADER, size + DIGEST) ||
            !PlatformSha256(record, HEADER + size, digest))
        {
            status = LAIUE_JOURNAL_IO_ERROR;
            break;
        }
        if (memcmp(record + HEADER + size, digest, DIGEST) != 0)
        {
            status = LAIUE_JOURNAL_CORRUPT;
            break;
        }
        ++sequence;
        if (visitor && !visitor(context, sequence, record + HEADER, size))
        {
            status = LAIUE_JOURNAL_STOPPED;
            break;
        }
        offset += size + OVERHEAD;
    }
    PlatformFree(record);
    if (status == LAIUE_JOURNAL_OK)
    {
        if (visitor && sequence != journal->sequence)
            return LAIUE_JOURNAL_CORRUPT;
        status = CheckLength(journal);
        if (status == LAIUE_JOURNAL_OK)
            journal->sequence = sequence;
    }
    return status;
}

static uint32_t Commit(LaiueJournal *journal, const void *bytes, uint32_t size)
{
    if (!PlatformJournalAppend(&journal->file, bytes, size) || !PlatformJournalSync(&journal->file))
    {
        journal->fault = LAIUE_JOURNAL_UNCERTAIN;
        return journal->fault;
    }
    journal->length += size;
    return LAIUE_JOURNAL_OK;
}

void LaiueJournalClose(LaiueJournal *journal)
{
    if (!journal || journal->replaying)
        return;
    PlatformJournalClose(&journal->file);
    PlatformFree(journal);
}

static uint32_t Open(const char *path, uint32_t limit, uint64_t minimum, bool create,
                     LaiueJournal **out)
{
    if (!out)
        return LAIUE_JOURNAL_INVALID;
    *out = NULL;
    if (!path || !*path || !limit || limit > LAIUE_JOURNAL_MAX_RECORD_BYTES)
        return LAIUE_JOURNAL_INVALID;
    LaiueJournal *journal = PlatformAllocate(sizeof(*journal), true);
    if (!journal)
        return LAIUE_JOURNAL_OUT_OF_MEMORY;
    journal->limit = limit;
    const uint32_t opened = PlatformJournalOpen(&journal->file, path, create, &journal->length);
    if (opened != PLATFORM_JOURNAL_OK)
    {
        PlatformFree(journal);
        switch (opened)
        {
        case PLATFORM_JOURNAL_MISSING:
            return LAIUE_JOURNAL_MISSING;
        case PLATFORM_JOURNAL_EXISTS:
            return LAIUE_JOURNAL_EXISTS;
        case PLATFORM_JOURNAL_BUSY:
            return LAIUE_JOURNAL_BUSY;
        default:
            return LAIUE_JOURNAL_IO_ERROR;
        }
    }

    uint32_t status = create ? Commit(journal, marker, sizeof(marker)) : Scan(journal, NULL, NULL);
    if (status == LAIUE_JOURNAL_OK && journal->sequence < minimum)
        status = LAIUE_JOURNAL_CONFLICT;
    /* A previous sync may have failed after writing a complete record.
     * Establish its durability before exposing the recovered sequence. */
    if (!create && status == LAIUE_JOURNAL_OK && !PlatformJournalSync(&journal->file))
        status = LAIUE_JOURNAL_UNCERTAIN;
    if (status != LAIUE_JOURNAL_OK)
        LaiueJournalClose(journal);
    else
        *out = journal;
    return status;
}

uint32_t LaiueJournalCreate(const char *path, uint32_t limit, LaiueJournal **out)
{
    return Open(path, limit, 0u, true, out);
}

uint32_t LaiueJournalOpen(const char *path, uint32_t limit, uint64_t minimum, LaiueJournal **out)
{
    return Open(path, limit, minimum, false, out);
}

uint64_t LaiueJournalSequence(const LaiueJournal *journal)
{
    return journal ? journal->sequence : 0u;
}

uint32_t LaiueJournalAppend(LaiueJournal *journal, uint64_t expected, const void *bytes,
                            uint32_t size)
{
    if (!journal || (size && !bytes))
        return LAIUE_JOURNAL_INVALID;
    if (journal->fault)
        return journal->fault;
    if (journal->replaying)
        return LAIUE_JOURNAL_BUSY;
    if (expected != journal->sequence)
        return LAIUE_JOURNAL_CONFLICT;
    if (size > journal->limit || journal->length > (uint64_t)INT64_MAX - size - OVERHEAD)
        return LAIUE_JOURNAL_LIMIT;
    journal->fault = CheckLength(journal);
    if (journal->fault)
        return journal->fault;

    const uint32_t total = size + OVERHEAD;
    uint8_t *record = PlatformAllocate(total, false);
    if (!record)
        return LAIUE_JOURNAL_OUT_OF_MEMORY;
    WriteField(record, expected + 1u);
    WriteField(record + 8, size);
    if (size)
        memcpy(record + HEADER, bytes, size);
    uint32_t status = LAIUE_JOURNAL_IO_ERROR;
    if (PlatformSha256(record, HEADER + size, record + HEADER + size))
        status = Commit(journal, record, total);
    PlatformFree(record);
    if (status == LAIUE_JOURNAL_OK)
        ++journal->sequence;
    return status;
}

uint32_t LaiueJournalReplay(LaiueJournal *journal, LaiueJournalVisitor visitor, void *context)
{
    if (!journal || !visitor)
        return LAIUE_JOURNAL_INVALID;
    if (journal->fault)
        return journal->fault;
    if (journal->replaying)
        return LAIUE_JOURNAL_BUSY;
    journal->replaying = true;
    uint32_t status = CheckLength(journal);
    if (status == LAIUE_JOURNAL_OK)
        status = Scan(journal, visitor, context);
    journal->replaying = false;
    if (status == LAIUE_JOURNAL_CORRUPT || status == LAIUE_JOURNAL_IO_ERROR)
        journal->fault = status;
    return status;
}
