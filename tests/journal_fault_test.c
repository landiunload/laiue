#include "platform/journal_io.h"
#include "test_runtime.h"

static unsigned shortWriteAt;
static bool failSync;
static bool synced;
static bool damageRead;
static unsigned attempts;

static bool FaultAppend(PlatformJournalFile *file, const void *data, uint32_t bytes)
{
    const bool shortWrite = ++attempts == shortWriteAt;
    return PlatformJournalAppend(file, data, shortWrite ? bytes / 2u : bytes) && !shortWrite;
}

static bool FaultSync(PlatformJournalFile *file)
{
    synced = !failSync && PlatformJournalSync(file);
    return synced;
}

static bool FaultRead(PlatformJournalFile *file, uint64_t offset, void *data, uint32_t bytes)
{
    if (!PlatformJournalRead(file, offset, data, bytes))
        return false;
    /* Flip the first payload byte in the read buffer only. */
    if (damageRead && offset <= 32u && 32u - offset < bytes)
    {
        ((uint8_t *)data)[32u - offset] ^= 1u;
        damageRead = false;
    }
    return true;
}

/* Inject failures at the OS boundary without adding switches to the DLL. */
#define PlatformJournalAppend FaultAppend
#define PlatformJournalSync FaultSync
#define PlatformJournalRead FaultRead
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

static bool UntilSync(void *context)
{
    return !*(const bool *)context;
}

static void Missing(const char *path)
{
    PlatformPathInformation info;
    CHECK(PlatformGetPathInformationUtf8(path, &info) && !info.exists);
}

static void CopyFailures(const char *path, const char *target)
{
    LaiueJournal *log = NULL;
    LaiueJournalSnapshot *snapshot = NULL;
    CHECK(LaiueJournalCreate(path, 64u, &log) == LAIUE_JOURNAL_OK);
    CHECK(LaiueJournalAppend(log, 0u, "a", 1u) == LAIUE_JOURNAL_OK);
    CHECK(LaiueJournalCapture(log, 1u, &snapshot) == LAIUE_JOURNAL_OK && snapshot);
    /* Fail the staging marker and the subsequent payload independently. */
    for (unsigned write = 1u; write <= 2u; ++write)
    {
        shortWriteAt = attempts + write;
        CHECK(LaiueJournalCopySnapshot(snapshot, target, NULL, NULL) == LAIUE_JOURNAL_IO_ERROR);
        CHECK(attempts == shortWriteAt);
        Missing(target);
    }
    failSync = true;
    CHECK(LaiueJournalCopySnapshot(snapshot, target, NULL, NULL) == LAIUE_JOURNAL_IO_ERROR);
    failSync = false;
    Missing(target);
    damageRead = true;
    CHECK(LaiueJournalCopySnapshot(snapshot, target, NULL, NULL) == LAIUE_JOURNAL_CORRUPT);
    CHECK(!damageRead);
    Missing(target);
    synced = false;
    CHECK(LaiueJournalCopySnapshot(snapshot, target, UntilSync, &synced) == LAIUE_JOURNAL_STOPPED);
    CHECK(synced);
    Missing(target);

    /* None of these failures may poison the writer or the captured prefix. */
    unsigned seen = 0u;
    CHECK(LaiueJournalAppend(log, 1u, "a", 1u) == LAIUE_JOURNAL_OK);
    CHECK(LaiueJournalReplay(log, Visit, &seen) == LAIUE_JOURNAL_OK && seen == 2u);
    LaiueJournalClose(log);
    CHECK(LaiueJournalCopySnapshot(snapshot, target, NULL, NULL) == LAIUE_JOURNAL_OK);
    LaiueJournalReleaseSnapshot(snapshot);
    CHECK(LaiueJournalOpen(target, 64u, 1u, &log) == LAIUE_JOURNAL_OK);
    seen = 0u;
    CHECK(LaiueJournalReplay(log, Visit, &seen) == LAIUE_JOURNAL_OK && seen == 1u);
    LaiueJournalClose(log);
    CHECK(PlatformFileDeleteUtf8(target) && PlatformFileDeleteUtf8(path));
}

LAIUE_TEST_ENTRY(JournalFaultTestEntryPoint)
{
    char path[] = "journal_fault_0000000000000000";
    char target[] = "journal_copy_0000000000000000";
    uint8_t random[16];
    CHECK(PlatformRandomBytes(random, sizeof(random)));
    for (unsigned i = 0u; i < sizeof(random); ++i)
    {
        const char digit = "0123456789abcdef"[random[i] & 15u];
        path[sizeof(path) - 2u - i] = digit;
        target[sizeof(target) - 2u - i] = digit;
    }

    LaiueJournal *log = NULL;
    LaiueJournalSnapshot *snapshot = NULL;
    unsigned count = 0u;
    CHECK(LaiueJournalCreate(path, 64u, &log) == LAIUE_JOURNAL_OK);
    CHECK(LaiueJournalAppend(log, 0u, "a", 1u) == LAIUE_JOURNAL_OK);
    failSync = true;
    CHECK(LaiueJournalAppend(log, 1u, "a", 1u) == LAIUE_JOURNAL_UNCERTAIN);
    CHECK(LaiueJournalSequence(log) == 1u);
    CHECK(LaiueJournalCapture(log, 1u, &snapshot) == LAIUE_JOURNAL_UNCERTAIN && !snapshot);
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
    shortWriteAt = attempts + 1u;
    CHECK(LaiueJournalAppend(log, 3u, "c", 1u) == LAIUE_JOURNAL_UNCERTAIN);
    CHECK(LaiueJournalCapture(log, 3u, &snapshot) == LAIUE_JOURNAL_UNCERTAIN && !snapshot);
    CHECK(LaiueJournalAppend(log, 3u, "c", 1u) == LAIUE_JOURNAL_UNCERTAIN);
    CHECK(attempts == 5u);
    LaiueJournalClose(log);
    CHECK(LaiueJournalOpen(path, 64u, 0u, &log) == LAIUE_JOURNAL_CORRUPT && !log);
    CHECK(LaiueJournalOpen(path, 64u, 0u, &log) == LAIUE_JOURNAL_CORRUPT && !log);
    CHECK(PlatformFileDeleteUtf8(path));
    CopyFailures(path, target);
    LAIUE_TEST_SUCCESS();
}
