#include "platform/journal_io.h"
#include "test_runtime.h"

static bool shortWrite;
static bool failSync;
static unsigned attempts;

static bool FaultAppend(PlatformJournalFile *file, const void *data, uint32_t bytes)
{
    ++attempts;
    return PlatformJournalAppend(file, data, shortWrite ? bytes / 2u : bytes) && !shortWrite;
}

static bool FaultSync(PlatformJournalFile *file)
{
    return !failSync && PlatformJournalSync(file);
}

/* Inject failures at the OS boundary without adding switches to the DLL. */
#define PlatformJournalAppend FaultAppend
#define PlatformJournalSync FaultSync
#include "journal/journal.c"

#define CHECK(condition)                                                                           \
    do                                                                                             \
    {                                                                                              \
        if (!(condition))                                                                          \
        {                                                                                          \
            LaiueTestRuntimeWrite("Fault test failed " #condition "\n");                           \
            LaiueTestRuntimeExit(1);                                                               \
        }                                                                                          \
    } while (0)

static bool Visit(void *context, uint64_t sequence, const void *bytes, uint32_t size)
{
    unsigned *count = context;
    ++*count;
    CHECK(sequence == *count && size == 1u && *(const uint8_t *)bytes == 'a');
    return true;
}

LAIUE_TEST_ENTRY(JournalFaultTestEntryPoint)
{
    char path[] = "journal_fault_0000000000000000";
    uint8_t random[16];
    CHECK(PlatformRandomBytes(random, sizeof(random)));
    for (unsigned i = 0u; i < sizeof(random); ++i)
        path[sizeof(path) - 2u - i] = "0123456789abcdef"[random[i] & 15u];

    LaiueJournal *log = NULL;
    unsigned count = 0u;
    CHECK(LaiueJournalCreate(path, 64u, &log) == LAIUE_JOURNAL_OK);
    CHECK(LaiueJournalAppend(log, 0u, "a", 1u) == LAIUE_JOURNAL_OK);
    failSync = true;
    CHECK(LaiueJournalAppend(log, 1u, "a", 1u) == LAIUE_JOURNAL_UNCERTAIN);
    CHECK(LaiueJournalSequence(log) == 1u);
    CHECK(LaiueJournalAppend(log, 1u, "b", 1u) == LAIUE_JOURNAL_UNCERTAIN);
    CHECK(LaiueJournalReplay(log, Visit, &count) == LAIUE_JOURNAL_UNCERTAIN);
    CHECK(attempts == 3u && !count);
    LaiueJournalClose(log);

    CHECK(LaiueJournalOpen(path, 64u, 1u, &log) == LAIUE_JOURNAL_UNCERTAIN && !log);
    failSync = false;
    CHECK(LaiueJournalOpen(path, 64u, 1u, &log) == LAIUE_JOURNAL_OK);
    CHECK(LaiueJournalReplay(log, Visit, &count) == LAIUE_JOURNAL_OK && count == 2u);
    CHECK(LaiueJournalAppend(log, 1u, "b", 1u) == LAIUE_JOURNAL_CONFLICT);
    CHECK(LaiueJournalAppend(log, 2u, "b", 1u) == LAIUE_JOURNAL_OK);
    shortWrite = true;
    CHECK(LaiueJournalAppend(log, 3u, "c", 1u) == LAIUE_JOURNAL_UNCERTAIN);
    shortWrite = false;
    CHECK(LaiueJournalAppend(log, 3u, "c", 1u) == LAIUE_JOURNAL_UNCERTAIN);
    CHECK(attempts == 5u);
    LaiueJournalClose(log);
    CHECK(LaiueJournalOpen(path, 64u, 0u, &log) == LAIUE_JOURNAL_CORRUPT && !log);
    CHECK(LaiueJournalOpen(path, 64u, 0u, &log) == LAIUE_JOURNAL_CORRUPT && !log);
    CHECK(PlatformFileDeleteUtf8(path));
    LAIUE_TEST_SUCCESS();
}
