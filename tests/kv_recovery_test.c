#include "kv/kv.h"
#include "platform/system.h"
#include "test_runtime.h"

#include <string.h>

#define CHECK(condition)                                                                           \
    do                                                                                             \
    {                                                                                              \
        if (!(condition))                                                                          \
        {                                                                                          \
            LaiueTestRuntimeWrite("KV recovery check failed at line " LAIUE_TEST_STRINGIFY(        \
                __LINE__) " " #condition "\n");                                                    \
            LaiueTestRuntimeExit(1);                                                               \
        }                                                                                          \
    } while (0)

static char path[] = "kv_recovery_00000000000000000000000000000000";
static char backup[] = "kv_recovery_copy_00000000000000000000000000000000";
static const LaiueJournalServiceV1 *journal;
static unsigned attempts;
static bool persist;
static const LaiueKvMutation first = {LAIUE_KV_INSERT, {"a", 1u}, {"old", 3u}, 0u};
static const LaiueKvMutation changes[] = {
    {LAIUE_KV_UPDATE, {"a", 1u}, {"new", 3u}, 1u},
    {LAIUE_KV_INSERT, {"b", 1u}, {"two", 3u}, 0u},
};

static uint32_t Uncertain(LaiueJournal *log, uint64_t previous, const void *bytes, uint32_t size)
{
    ++attempts;
    CHECK(previous == 2u && journal->sequence(log) == previous);
    if (persist)
        CHECK(journal->append(log, previous, bytes, size) == LAIUE_JOURNAL_OK);
    return LAIUE_JOURNAL_UNCERTAIN;
}

static bool Visit(void *context, LaiueKvSlice key, LaiueKvSlice value, uint64_t version)
{
    (void)key;
    (void)value;
    (void)version;
    ++*(unsigned *)context;
    return true;
}

static void Reject(uint64_t minimum, uint32_t status)
{
    LaiueKv *store = NULL;
    CHECK(LaiueKvOpen(journal, path, minimum, &store) == status && !store);
}

static void CheckState(const LaiueKv *store, uint64_t sequence)
{
    LaiueKvSlice value;
    uint64_t version;
    CHECK(LaiueKvSequence(store) == sequence);
    CHECK(LaiueKvGet(store, first.key, &value, &version) == LAIUE_JOURNAL_OK);
    CHECK(version == sequence && value.size == 3u && value.data &&
          memcmp(value.data, sequence == 1u ? "old" : "new", 3u) == 0);
    const uint32_t status = LaiueKvGet(store, changes[1].key, &value, &version);
    if (sequence == 1u)
        CHECK(status == LAIUE_JOURNAL_MISSING);
    else
        CHECK(status == LAIUE_JOURNAL_OK && version == 2u && value.size == 3u && value.data &&
              memcmp(value.data, "two", 3u) == 0);
}

static void LoseAcknowledgement(bool written)
{
    LaiueJournalServiceV1 fault = *journal;
    fault.append = Uncertain;
    persist = written;
    attempts = 0u;
    LaiueKv *store = NULL;
    CHECK(LaiueKvOpen(&fault, path, 1u, &store) == LAIUE_JOURNAL_OK && store);
    CheckState(store, 1u);
    LaiueJournalSnapshot *before = NULL, *after = NULL;
    CHECK(LaiueKvCapture(store, 1u, &before) == LAIUE_JOURNAL_OK && before);
    CHECK(LaiueKvCommit(store, 1u, changes, 2u) == LAIUE_JOURNAL_UNCERTAIN);

    /* No reads, visitor callbacks or blind retries on the old handle. */
    LaiueKvSlice value;
    uint64_t version;
    unsigned seen = 0u;
    CHECK(LaiueKvGet(store, first.key, &value, &version) == LAIUE_JOURNAL_UNCERTAIN);
    CHECK(LaiueKvVisit(store, (LaiueKvSlice){0}, Visit, &seen) == LAIUE_JOURNAL_UNCERTAIN);
    CHECK(LaiueKvCapture(store, 1u, &after) == LAIUE_JOURNAL_UNCERTAIN && !after);
    CHECK(LaiueKvCommit(store, 1u, changes, 2u) == LAIUE_JOURNAL_UNCERTAIN);
    CHECK(!seen && attempts == 1u && LaiueKvSequence(store) == 1u);
    LaiueKvClose(store);

    /* A capture taken before the lost acknowledgement is still usable,
     * even if the uncertain transaction reached the source journal. */
    CHECK(journal->copySnapshot(before, backup, NULL, NULL) == LAIUE_JOURNAL_OK);
    journal->releaseSnapshot(before);
    CHECK(LaiueKvOpen(journal, backup, 1u, &store) == LAIUE_JOURNAL_OK && store);
    CheckState(store, 1u);
    LaiueKvClose(store);
    CHECK(PlatformFileDeleteUtf8(backup));

    const uint64_t recovered = written ? 2u : 1u;
    Reject(recovered + 1u, LAIUE_JOURNAL_CONFLICT);
    CHECK(LaiueKvOpen(journal, path, recovered, &store) == LAIUE_JOURNAL_OK && store);
    CheckState(store, recovered);
    LaiueKvClose(store);
}

static uint32_t Read(uint8_t *bytes, uint32_t capacity)
{
    PlatformReadFile file = {0};
    uint64_t length;
    uint32_t count;
    CHECK(PlatformFileOpenRead(path, &file, &length) && length > 0u && length <= capacity);
    CHECK(PlatformFileReadAt(&file, 0u, bytes, (uint32_t)length, &count) && count == length);
    PlatformFileClose(&file);
    return count;
}

static void Replace(const uint8_t *bytes, uint32_t size)
{
    PlatformWriteFile file = {0};
    CHECK(PlatformFileCreateWrite(path, &file));
    CHECK(PlatformFileWrite(&file, bytes, size) && PlatformFileFlush(&file));
    PlatformFileCloseWrite(&file);
}

static void CheckRecovery(uint32_t firstLength)
{
    static uint8_t original[4096], after[4096];
    const uint32_t length = Read(original, sizeof(original));
    CHECK(firstLength < length);
    /* A lost complete record is only detectable with an external minimum. */
    Replace(original, firstLength);
    Reject(2u, LAIUE_JOURNAL_CONFLICT);
    CHECK(Read(after, sizeof(after)) == firstLength && !memcmp(original, after, firstLength));

    /* Losing one byte must fail even without a minimum. */
    Replace(original, length - 1u);
    Reject(0u, LAIUE_JOURNAL_CORRUPT);
    CHECK(Read(after, sizeof(after)) == length - 1u && !memcmp(original, after, length - 1u));
    Replace(original, length);

    /* The log can validate the record envelope but only KV can reject its payload. */
    LaiueJournal *log = NULL;
    CHECK(journal->open(path, LAIUE_KV_MAX_PACKET, 3u, &log) == LAIUE_JOURNAL_OK);
    CHECK(journal->sequence(log) == 3u);
    CHECK(journal->append(log, 3u, "?", 1u) == LAIUE_JOURNAL_OK);
    journal->close(log);
    Reject(0u, LAIUE_JOURNAL_CORRUPT);
    CHECK(journal->open(path, LAIUE_KV_MAX_PACKET, 4u, &log) == LAIUE_JOURNAL_OK);
    CHECK(journal->sequence(log) == 4u);
    journal->close(log);
}

LAIUE_TEST_ENTRY(KvRecoveryTestEntry)
{
    uint8_t random[32];
    CHECK(PlatformRandomBytes(random, sizeof(random)));
    for (size_t i = 0u; i < sizeof(random); ++i)
    {
        const char digit = "0123456789abcdef"[random[i] & 15u];
        path[sizeof(path) - 2u - i] = digit;
        backup[sizeof(backup) - 2u - i] = digit;
    }
    journal = LaiueJournalGetStaticServiceV1();
    LaiueKv *store = NULL;
    CHECK(journal && LaiueKvCreate(journal, path, &store) == LAIUE_JOURNAL_OK && store);
    CHECK(LaiueKvSequence(store) == 0u);
    CHECK(LaiueKvCommit(store, 0u, &first, 1u) == LAIUE_JOURNAL_OK);
    LaiueKvClose(store);
    LoseAcknowledgement(false);
    PlatformPathInformation info;
    CHECK(PlatformGetPathInformationUtf8(path, &info) && info.exists && info.size <= UINT32_MAX);
    LoseAcknowledgement(true);
    CheckRecovery((uint32_t)info.size);
    CHECK(PlatformFileDeleteUtf8(path));
    LAIUE_TEST_SUCCESS();
}
