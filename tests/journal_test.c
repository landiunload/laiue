#include "journal/journal_service.h"
#include "platform/system.h"
#include "test_runtime.h"

#include <string.h>

#define CHECK(condition)                                                                           \
    do                                                                                             \
    {                                                                                              \
        if (!(condition))                                                                          \
        {                                                                                          \
            LaiueTestRuntimeWrite("Journal check failed at line " LAIUE_TEST_STRINGIFY(            \
                __LINE__) " " #condition "\n");                                                    \
            LaiueTestRuntimeExit(1);                                                               \
        }                                                                                          \
    } while (0)

static char path[] = "journal_test_00000000000000000000000000000000";
static const uint8_t first[] = {0u, 0x80u, 0xffu};
static const uint8_t last[] = {1u, 3u, 5u, 7u, 9u, 11u, 13u};
static uint8_t large[256u * 1024u + 17u];

enum
{
    FIRST = 16,
    SECOND = FIRST + 16 + sizeof(first) + 32,
    THIRD = SECOND + 16 + 32,
    END = THIRD + 16 + sizeof(last) + 32
};

static bool Verify(void *context, uint64_t sequence, const void *bytes, uint32_t size)
{
    uint32_t *seen = context;
    ++*seen;
    CHECK(sequence == *seen);
    switch (sequence)
    {
    case 1u:
        return size == sizeof(first) && bytes && memcmp(first, bytes, size) == 0;
    case 2u:
        return size == 0u;
    case 3u:
        return size == sizeof(last) && bytes && memcmp(last, bytes, size) == 0;
    case 4u:
        return size == sizeof(large) && bytes && memcmp(large, bytes, size) == 0;
    default:
        return false;
    }
}

static bool Stop(void *context, uint64_t sequence, const void *bytes, uint32_t size)
{
    return Verify(context, sequence, bytes, size) && sequence < 2u;
}

static bool Reenter(void *context, uint64_t sequence, const void *bytes, uint32_t size)
{
    LaiueJournal *journal = context;
    uint32_t seen = 0u;
    CHECK(sequence == 1u);
    CHECK(LaiueJournalAppend(journal, 3u, bytes, size) == LAIUE_JOURNAL_BUSY);
    CHECK(LaiueJournalReplay(journal, Verify, &seen) == LAIUE_JOURNAL_BUSY && !seen);
    return false;
}

static void RejectOpen(uint32_t limit, uint64_t minimum, uint32_t status)
{
    LaiueJournal *other = NULL;
    CHECK(LaiueJournalOpen(path, limit, minimum, &other) == status && other == NULL);
}

static void RoundTrip(void)
{
    LaiueJournal *journal = NULL;
    CHECK(LaiueJournalCreate(NULL, 1u, &journal) == LAIUE_JOURNAL_INVALID);
    CHECK(LaiueJournalCreate("", 1u, &journal) == LAIUE_JOURNAL_INVALID);
    CHECK(LaiueJournalCreate(path, 1u, NULL) == LAIUE_JOURNAL_INVALID);
    CHECK(LaiueJournalCreate(path, 0u, &journal) == LAIUE_JOURNAL_INVALID);
    CHECK(LaiueJournalCreate(path, LAIUE_JOURNAL_MAX_RECORD_BYTES + 1u, &journal) ==
          LAIUE_JOURNAL_INVALID);
    CHECK(LaiueJournalOpen(path, 1u, 0u, NULL) == LAIUE_JOURNAL_INVALID);
    RejectOpen(0u, 0u, LAIUE_JOURNAL_INVALID);
    RejectOpen(UINT32_MAX, 0u, LAIUE_JOURNAL_INVALID);
    RejectOpen(1u, 0u, LAIUE_JOURNAL_MISSING);
    CHECK(LaiueJournalAppend(NULL, 0u, NULL, 0u) == LAIUE_JOURNAL_INVALID);
    CHECK(LaiueJournalReplay(NULL, Verify, NULL) == LAIUE_JOURNAL_INVALID);
    LaiueJournalClose(NULL);

    const LaiueJournalServiceV1 *api = LaiueJournalGetStaticServiceV1();
    CHECK(api && api->structSize >= sizeof(*api) &&
          api->abiVersion == LAIUE_JOURNAL_SERVICE_ABI_VERSION_1);
    CHECK(api->create(path, sizeof(last), &journal) == LAIUE_JOURNAL_OK && journal);
    CHECK(api->sequence(journal) == 0u);
    uint32_t seen = 0u;
    CHECK(api->replay(journal, Verify, &seen) == LAIUE_JOURNAL_OK && !seen);
    CHECK(api->replay(journal, NULL, NULL) == LAIUE_JOURNAL_INVALID);
    CHECK(api->append(journal, 0u, NULL, 1u) == LAIUE_JOURNAL_INVALID);
    CHECK(api->append(journal, 0u, large, sizeof(large)) == LAIUE_JOURNAL_LIMIT);
    CHECK(api->append(journal, 0u, first, sizeof(first)) == LAIUE_JOURNAL_OK);
    CHECK(api->append(journal, 0u, NULL, 0u) == LAIUE_JOURNAL_CONFLICT);
    CHECK(api->append(journal, 2u, NULL, 0u) == LAIUE_JOURNAL_CONFLICT);
    CHECK(api->sequence(journal) == 1u);
    CHECK(api->append(journal, 1u, NULL, 0u) == LAIUE_JOURNAL_OK);
    api->close(journal);

    CHECK(LaiueJournalCreate(path, 1u, &journal) == LAIUE_JOURNAL_EXISTS);
    RejectOpen(7u, 3u, LAIUE_JOURNAL_CONFLICT);
    CHECK(api->open(path, sizeof(last), 2u, &journal) == LAIUE_JOURNAL_OK);
    CHECK(api->append(journal, 2u, last, sizeof(last)) == LAIUE_JOURNAL_OK);
    CHECK(api->replay(journal, Reenter, journal) == LAIUE_JOURNAL_STOPPED);
    CHECK(api->replay(journal, Stop, &seen) == LAIUE_JOURNAL_STOPPED && seen == 2u);
    CHECK(api->sequence(journal) == 3u);
    seen = 0u;
    CHECK(api->replay(journal, Verify, &seen) == LAIUE_JOURNAL_OK && seen == 3u);
    api->close(journal);
    RejectOpen(6u, 0u, LAIUE_JOURNAL_LIMIT);
}

/* Only overwrite the scratch file after its exclusive Create succeeded. */
static void Replace(const uint8_t *bytes, uint32_t size)
{
    PlatformWriteFile file = {0};
    CHECK(PlatformFileCreateWrite(path, &file));
    CHECK(size == 0u || PlatformFileWrite(&file, bytes, size));
    PlatformFileCloseWrite(&file);
}

static void ReadExact(uint8_t *bytes, uint32_t size)
{
    PlatformReadFile file = {0};
    uint32_t read = 0u;
    uint64_t length = 0u;
    CHECK(PlatformFileOpenRead(path, &file, &length) && length == size);
    CHECK(PlatformFileReadAt(&file, 0u, bytes, size, &read) && read == size);
    PlatformFileClose(&file);
}

static void CheckDamage(void)
{
    uint8_t bytes[END + 1u] = {0};
    ReadExact(bytes, END);
    const uint8_t marker[16] = {'L', 'A', 'I', 'U', 'E', 'J', 'N', 'L', 1};
    CHECK(memcmp(bytes, marker, sizeof(marker)) == 0);

    /* Each prefix at a record boundary is structurally valid. Only an
     * independent minimum sequence can detect loss of whole records. */
    for (uint32_t cut = 0u; cut < END; ++cut)
    {
        Replace(bytes, cut);
        if (cut == FIRST || cut == SECOND || cut == THIRD)
        {
            const uint32_t expected = cut == FIRST ? 0u : (cut == SECOND ? 1u : 2u);
            LaiueJournal *journal = NULL;
            CHECK(LaiueJournalOpen(path, 7u, expected, &journal) == LAIUE_JOURNAL_OK);
            CHECK(LaiueJournalSequence(journal) == expected);
            LaiueJournalClose(journal);
            RejectOpen(7u, 3u, LAIUE_JOURNAL_CONFLICT);
        }
        else
            RejectOpen(7u, 0u, LAIUE_JOURNAL_CORRUPT);
    }
    RejectOpen(4u, 0u, LAIUE_JOURNAL_CORRUPT); /* Truncated before exceeding reader budget. */

    const uint32_t offsets[] = {0u, 8u, 15u, FIRST + 16u, SECOND + 16u, THIRD + 16u, END - 1u};
    for (size_t i = 0u; i < sizeof(offsets) / sizeof(*offsets); ++i)
    {
        bytes[offsets[i]] ^= 1u;
        Replace(bytes, END);
        RejectOpen(7u, 0u, LAIUE_JOURNAL_CORRUPT);
        bytes[offsets[i]] ^= 1u;
    }

    /* A valid checksum alone must not permit gaps, repeats or reserved flags. */
    const uint8_t sequences[] = {0u, 2u, 4u, 3u};
    for (size_t i = 0u; i < sizeof(sequences); ++i)
    {
        bytes[THIRD] = sequences[i];
        bytes[THIRD + 12u] = sequences[i] == 3u ? 1u : 0u;
        CHECK(PlatformSha256(bytes + THIRD, 16u + sizeof(last), bytes + END - 32u));
        Replace(bytes, END);
        RejectOpen(7u, 0u, LAIUE_JOURNAL_CORRUPT);
    }
    bytes[THIRD + 12u] = 0u;
    CHECK(PlatformSha256(bytes + THIRD, 16u + sizeof(last), bytes + END - 32u));
    memset(bytes + THIRD + 8u, 0xff, 4u);
    Replace(bytes, END);
    RejectOpen(7u, 0u, LAIUE_JOURNAL_CORRUPT);
    memset(bytes + THIRD + 8u, 0, 4u);
    bytes[THIRD + 8u] = sizeof(last);

    /* A failed open must preserve a bad tail for explicit recovery. */
    bytes[END] = 0xd5u;
    Replace(bytes, END + 1u);
    RejectOpen(7u, 3u, LAIUE_JOURNAL_CORRUPT);
    uint8_t unchanged[END + 1u];
    ReadExact(unchanged, END + 1u);
    CHECK(memcmp(bytes, unchanged, sizeof(unchanged)) == 0);
    Replace(bytes, END);
}

/* With 48 bytes of framing, the first 2 KiB after the marker include
 * exactly one byte of the next header. */
static const uint32_t sizes[] = {1999u, 3u, 0u, 2000u, 2001u, 8192u, 7u};

typedef struct ScanCheck
{
    uint32_t seen;
    uint32_t stopAt;
} ScanCheck;

static bool VisitWindow(void *context, uint64_t sequence, const void *bytes, uint32_t size)
{
    ScanCheck *check = context;
    const uint32_t i = check->seen++;
    CHECK(i < sizeof(sizes) / sizeof(*sizes) && sequence == i + 1u && size == sizes[i]);
    CHECK(!size || (bytes && memcmp(bytes, large + i, size) == 0));
    return sequence != check->stopAt;
}

static void CheckScanWindows(void)
{
    const LaiueJournalServiceV1 *api = LaiueJournalGetStaticServiceV1();
    const uint32_t count = sizeof(sizes) / sizeof(*sizes);
    LaiueJournal *journal = NULL;
    CHECK(api->create(path, sizeof(large), &journal) == LAIUE_JOURNAL_OK);
    for (uint32_t i = 0u; i < count; ++i)
        CHECK(api->append(journal, i, large + i, sizes[i]) == LAIUE_JOURNAL_OK);
    api->close(journal);
    CHECK(api->open(path, sizeof(large), count, &journal) == LAIUE_JOURNAL_OK);
    ScanCheck check = {0u, 2u};
    CHECK(api->replay(journal, VisitWindow, &check) == LAIUE_JOURNAL_STOPPED && check.seen == 2u);
    CHECK(api->sequence(journal) == count);
    check.seen = check.stopAt = 0u;
    CHECK(api->replay(journal, VisitWindow, &check) == LAIUE_JOURNAL_OK && check.seen == count);
    api->close(journal);
    CHECK(PlatformFileDeleteUtf8(path));
}

LAIUE_TEST_ENTRY(JournalTestEntryPoint)
{
    static const char digits[] = "0123456789abcdef";
    uint8_t random[16];
    CHECK(PlatformRandomBytes(random, sizeof(random)));
    const size_t start = sizeof(path) - 1u - sizeof(random) * 2u;
    for (size_t i = 0u; i < sizeof(random); ++i)
    {
        path[start + 2u * i] = digits[random[i] >> 4u];
        path[start + 2u * i + 1u] = digits[random[i] & 15u];
    }
    RoundTrip();
    CheckDamage();
    LaiueJournal *journal = NULL;
    CHECK(LaiueJournalOpen(path, sizeof(large), 3u, &journal) == LAIUE_JOURNAL_OK);
    for (uint32_t i = 0u; i < sizeof(large); ++i)
        large[i] = (uint8_t)(i * 3u + i / 1024u);
    CHECK(LaiueJournalAppend(journal, 3u, large, sizeof(large)) == LAIUE_JOURNAL_OK);
    LaiueJournalClose(journal);
    RejectOpen(sizeof(large) - 1u, 4u, LAIUE_JOURNAL_LIMIT);
    CHECK(LaiueJournalOpen(path, LAIUE_JOURNAL_MAX_RECORD_BYTES, 4u, &journal) == LAIUE_JOURNAL_OK);
    uint32_t seen = 0u;
    CHECK(LaiueJournalReplay(journal, Verify, &seen) == LAIUE_JOURNAL_OK && seen == 4u);
    LaiueJournalClose(journal);
    CHECK(PlatformFileDeleteUtf8(path));
    CheckScanWindows();
    LAIUE_TEST_SUCCESS();
}
