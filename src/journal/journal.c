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

struct LaiueJournalSnapshot
{
    LaiueJournal prefix;
};

typedef struct CopyTarget
{
    PlatformJournalFile file;
    LaiueJournalContinue keepGoing;
    void *context;
} CopyTarget;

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

typedef struct ScanWindow
{
    uint32_t first;
    uint32_t available;
    uint8_t bytes[2048];
} ScanWindow;

/* Keep a partial header or record. Read only the missing suffix and
 * never cross a captured prefix or retry a failed journal read. */
static bool Refill(LaiueJournal *journal, uint64_t offset, ScanWindow *window)
{
    const uint64_t left = journal->length - offset;
    const uint32_t size = left < sizeof(window->bytes) ? (uint32_t)left : sizeof(window->bytes);
    const uint32_t keep = window->available;
    if (keep)
        memmove(window->bytes, window->bytes + window->first, keep);
    if (!PlatformJournalRead(&journal->file, offset + keep, window->bytes + keep, size - keep))
        return false;
    window->first = 0u;
    window->available = size;
    return true;
}

/* Validate all lengths against the remaining file before allocating. Never
 * treat a short final record as EOF, and never truncate during recovery. */
static uint32_t Scan(LaiueJournal *journal, LaiueJournalVisitor visitor, void *context,
                     CopyTarget *copy)
{
    ScanWindow window;
    window.first = 0u;
    window.available = 0u;
    if (journal->length < sizeof(marker))
        return LAIUE_JOURNAL_CORRUPT;
    if (!PlatformJournalRead(&journal->file, 0u, window.bytes, sizeof(marker)))
        return LAIUE_JOURNAL_IO_ERROR;
    if (memcmp(window.bytes, marker, sizeof(marker)) != 0)
        return LAIUE_JOURNAL_CORRUPT;

    uint64_t sequence = 0u;
    uint64_t offset = sizeof(marker);
    uint8_t *large = NULL;
    uint32_t capacity = 0u;
    uint32_t status = LAIUE_JOURNAL_OK;
    while (offset < journal->length)
    {
        if (copy && copy->keepGoing && !copy->keepGoing(copy->context))
        {
            status = LAIUE_JOURNAL_STOPPED;
            break;
        }
        const uint64_t left = journal->length - offset;
        if (left < OVERHEAD)
        {
            status = LAIUE_JOURNAL_CORRUPT;
            break;
        }
        if (window.available < HEADER && !Refill(journal, offset, &window))
        {
            status = LAIUE_JOURNAL_IO_ERROR;
            break;
        }
        /* Read the reserved field together with length. Any non-zero
         * reserved bit exceeds the format limit. */
        const uint8_t *header = window.bytes + window.first;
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
        const uint32_t total = size + OVERHEAD;
        const uint8_t *record;
        if (total <= sizeof(window.bytes))
        {
            if (window.available < total && !Refill(journal, offset, &window))
            {
                status = LAIUE_JOURNAL_IO_ERROR;
                break;
            }
            record = window.bytes + window.first;
            window.first += total;
            window.available -= total;
        }
        else
        {
            /* A run of large records needs only one read per record after
             * the first. Carry the next header without consuming it early. */
            const uint32_t ahead = left - total >= OVERHEAD ? HEADER : 0u;
            const uint32_t fetch = total + ahead;
            if (capacity < fetch)
            {
                PlatformFree(large);
                capacity = fetch;
                large = PlatformAllocate(capacity, false);
                if (!large)
                {
                    status = LAIUE_JOURNAL_OUT_OF_MEMORY;
                    break;
                }
            }
            const uint32_t prefix = window.available;
            memcpy(large, header, prefix);
            if (!PlatformJournalRead(&journal->file, offset + prefix, large + prefix,
                                     fetch - prefix))
            {
                status = LAIUE_JOURNAL_IO_ERROR;
                break;
            }
            window.first = 0u;
            window.available = ahead;
            if (ahead)
                memcpy(window.bytes, large + total, HEADER);
            record = large;
        }
        uint8_t digest[DIGEST];
        if (!PlatformSha256(record, HEADER + size, digest))
        {
            status = LAIUE_JOURNAL_IO_ERROR;
            break;
        }
        if (memcmp(record + HEADER + size, digest, DIGEST) != 0)
        {
            status = LAIUE_JOURNAL_CORRUPT;
            break;
        }
        /* Copy exactly the verified bytes. Never reread after validation. */
        if (copy && !PlatformJournalAppend(&copy->file, record, total))
        {
            status = LAIUE_JOURNAL_IO_ERROR;
            break;
        }
        ++sequence;
        if (visitor && !visitor(context, sequence, record + HEADER, size))
        {
            status = LAIUE_JOURNAL_STOPPED;
            break;
        }
        offset += total;
    }
    PlatformFree(large);
    if (status == LAIUE_JOURNAL_OK)
    {
        if ((visitor || copy) && sequence != journal->sequence)
            return LAIUE_JOURNAL_CORRUPT;
        /* A captured prefix may now have a longer, unrelated suffix. */
        if (copy)
            return LAIUE_JOURNAL_OK;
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

    uint32_t status =
        create ? Commit(journal, marker, sizeof(marker)) : Scan(journal, NULL, NULL, NULL);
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
        status = Scan(journal, visitor, context, NULL);
    journal->replaying = false;
    if (status == LAIUE_JOURNAL_CORRUPT || status == LAIUE_JOURNAL_IO_ERROR)
        journal->fault = status;
    return status;
}

uint32_t LaiueJournalCapture(LaiueJournal *journal, uint64_t expectedSequence,
                             LaiueJournalSnapshot **out)
{
    if (!out)
        return LAIUE_JOURNAL_INVALID;
    *out = NULL;
    if (!journal)
        return LAIUE_JOURNAL_INVALID;
    if (journal->fault)
        return journal->fault;
    if (journal->replaying)
        return LAIUE_JOURNAL_BUSY;
    if (journal->sequence != expectedSequence)
        return LAIUE_JOURNAL_CONFLICT;
    journal->fault = CheckLength(journal);
    if (journal->fault)
        return journal->fault;

    LaiueJournalSnapshot *snapshot = PlatformAllocate(sizeof(*snapshot), true);
    if (!snapshot)
        return LAIUE_JOURNAL_OUT_OF_MEMORY;
    if (!PlatformJournalRetain(&journal->file, &snapshot->prefix.file))
    {
        PlatformFree(snapshot);
        return LAIUE_JOURNAL_IO_ERROR;
    }
    snapshot->prefix.length = journal->length;
    snapshot->prefix.sequence = journal->sequence;
    snapshot->prefix.limit = journal->limit;
    *out = snapshot;
    return LAIUE_JOURNAL_OK;
}

void LaiueJournalReleaseSnapshot(LaiueJournalSnapshot *snapshot)
{
    if (!snapshot || snapshot->prefix.replaying)
        return;
    PlatformJournalClose(&snapshot->prefix.file);
    PlatformFree(snapshot);
}

enum
{
    TEMP_CAPACITY = LAIUE_PLATFORM_PATH_CAPACITY * 4u
};

static uint32_t CopyPrefix(LaiueJournal *prefix, char *temporary, const char *path,
                           LaiueJournalContinue keepGoing, void *context)
{
    /* A crash must never expose an earlier valid record boundary as the backup. */
    uint8_t random[16];
    size_t n = 0u;
    while (n < TEMP_CAPACITY && path[n])
        ++n;
    if (n + 2u + sizeof(random) * 2u > TEMP_CAPACITY)
        return LAIUE_JOURNAL_LIMIT;
    if (!PlatformRandomBytes(random, sizeof(random)))
        return LAIUE_JOURNAL_IO_ERROR;
    memcpy(temporary, path, n);
    temporary[n++] = '.';
    for (size_t i = 0u; i < sizeof(random); ++i)
    {
        temporary[n++] = "0123456789abcdef"[random[i] >> 4u];
        temporary[n++] = "0123456789abcdef"[random[i] & 15u];
    }
    temporary[n] = '\0';

    CopyTarget target = {.keepGoing = keepGoing, .context = context};
    uint64_t size;
    if (PlatformJournalOpen(&target.file, temporary, true, &size) != PLATFORM_JOURNAL_OK)
        return LAIUE_JOURNAL_IO_ERROR;
    uint32_t status = LAIUE_JOURNAL_IO_ERROR;
    if (PlatformJournalAppend(&target.file, marker, sizeof(marker)))
        status = Scan(prefix, NULL, NULL, &target);
    if (status == LAIUE_JOURNAL_OK &&
        (!PlatformJournalSize(&target.file, &size) || size != prefix->length ||
         !PlatformJournalSync(&target.file)))
        status = LAIUE_JOURNAL_IO_ERROR;
    PlatformJournalClose(&target.file);
    if (status == LAIUE_JOURNAL_OK && keepGoing && !keepGoing(context))
        status = LAIUE_JOURNAL_STOPPED;
    if (status == LAIUE_JOURNAL_OK)
    {
        const uint32_t published = PlatformJournalPublish(temporary, path);
        if (published == PLATFORM_JOURNAL_OK)
            return LAIUE_JOURNAL_OK;
        if (published == PLATFORM_JOURNAL_UNCERTAIN)
            return LAIUE_JOURNAL_UNCERTAIN;
        status =
            published == PLATFORM_JOURNAL_EXISTS ? LAIUE_JOURNAL_EXISTS : LAIUE_JOURNAL_IO_ERROR;
    }
    return PlatformFileDeleteUtf8(temporary) ? status : LAIUE_JOURNAL_IO_ERROR;
}

uint32_t LaiueJournalCopySnapshot(LaiueJournalSnapshot *snapshot, const char *path,
                                  LaiueJournalContinue keepGoing, void *context)
{
    if (!snapshot || !path || !*path)
        return LAIUE_JOURNAL_INVALID;
    if (snapshot->prefix.replaying)
        return LAIUE_JOURNAL_BUSY;
    char *temporary = PlatformAllocate(TEMP_CAPACITY, false);
    if (!temporary)
        return LAIUE_JOURNAL_OUT_OF_MEMORY;
    snapshot->prefix.replaying = true;
    const uint32_t status = CopyPrefix(&snapshot->prefix, temporary, path, keepGoing, context);
    PlatformFree(temporary);
    snapshot->prefix.replaying = false;
    return status;
}
