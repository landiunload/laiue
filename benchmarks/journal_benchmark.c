/* Each append includes one durable sync. Packing eight logical items into
 * one record changes the commit boundary. Open includes validation and sync;
 * replay includes another validation pass and bytewise comparison. */
#include "journal/journal.h"
#include "platform/system.h"
#include "test_runtime.h"

#include <string.h>

#define ITEMS 64u
#define LARGE_BYTES (64u * 1024u)
static uint8_t input[ITEMS * LARGE_BYTES];
static char path[] = "journal_bench_00000000000000000000000000000000";

typedef struct Replay
{
    uint32_t itemBytes;
    uint32_t batch;
    uint32_t seen;
    uint64_t checksum;
} Replay;

static void Require(bool ok)
{
    if (!ok)
    {
        LaiueTestRuntimeWrite("Journal benchmark failed\n");
        LaiueTestRuntimeExit(1);
    }
}

static void Number(uint64_t value)
{
    char text[22];
    uint32_t i = sizeof(text) - 1u;
    text[i] = '\0';
    do
    {
        text[--i] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value);
    text[--i] = ',';
    LaiueTestRuntimeWrite(text + i);
}

static bool Verify(void *context, uint64_t sequence, const void *bytes, uint32_t size)
{
    Replay *check = context;
    if (sequence != check->seen / check->batch + 1u || check->seen > ITEMS - check->batch ||
        !bytes || size != check->itemBytes * check->batch ||
        memcmp(input + check->seen * check->itemBytes, bytes, size) != 0)
        return false;
    const uint8_t *data = bytes;
    for (uint32_t i = 0u; i < size; i += check->itemBytes)
    {
        check->checksum = check->checksum * 31u + data[i] + data[i + check->itemBytes - 1u];
        ++check->seen;
    }
    return true;
}

static uint64_t Measure(uint32_t itemBytes, uint32_t batch)
{
    LaiueJournal *journal = NULL;
    const uint32_t recordBytes = itemBytes * batch;
    const uint32_t records = ITEMS / batch;
    Require(LaiueJournalCreate(path, recordBytes, &journal) == LAIUE_JOURNAL_OK);
    const uint64_t start = PlatformMonotonicNanoseconds();
    for (uint32_t index = 0u; index < records; ++index)
        Require(LaiueJournalAppend(journal, index, input + index * recordBytes, recordBytes) ==
                LAIUE_JOURNAL_OK);
    const uint64_t append = PlatformMonotonicNanoseconds() - start;
    Require(LaiueJournalSequence(journal) == records);
    LaiueJournalClose(journal);

    PlatformPathInformation info;
    Require(PlatformGetPathInformationUtf8(path, &info) &&
            info.size == 16u + records * (recordBytes + 48u));
    const uint64_t reopen = PlatformMonotonicNanoseconds();
    Require(LaiueJournalOpen(path, recordBytes, records, &journal) == LAIUE_JOURNAL_OK);
    const uint64_t open = PlatformMonotonicNanoseconds() - reopen;
    Replay check = {.itemBytes = itemBytes, .batch = batch};
    const uint64_t beginReplay = PlatformMonotonicNanoseconds();
    Require(LaiueJournalReplay(journal, Verify, &check) == LAIUE_JOURNAL_OK && check.seen == ITEMS);
    const uint64_t replay = PlatformMonotonicNanoseconds() - beginReplay;
    LaiueJournalClose(journal);
    Require(PlatformFileDeleteUtf8(path));

    LaiueTestRuntimeWrite("journal");
    Number(itemBytes);
    Number(ITEMS);
    Number(batch);
    Number(records);
    Number(info.size);
    Number(append);
    Number(open);
    Number(replay);
    Number(check.checksum);
    LaiueTestRuntimeWrite("\n");
    return check.checksum;
}

LAIUE_TEST_ENTRY(JournalBenchmarkEntryPoint)
{
    static const char digits[] = "0123456789abcdef";
    uint8_t random[16];
    Require(PlatformRandomBytes(random, sizeof(random)));
    const size_t start = sizeof(path) - 1u - sizeof(random) * 2u;
    for (size_t i = 0u; i < sizeof(random); ++i)
    {
        path[start + 2u * i] = digits[random[i] >> 4u];
        path[start + 2u * i + 1u] = digits[random[i] & 15u];
    }
    uint32_t seed = 12345u;
    for (size_t i = 0u; i < sizeof(input); ++i)
    {
        seed = 1664525u * seed + 1013904223u;
        input[i] = (uint8_t)(seed >> 24u);
    }
    LaiueTestRuntimeWrite("benchmark,item_bytes,items,batch,records,file_bytes,append_ns,open_ns,"
                          "replay_ns,checksum\n");
    const uint32_t sizes[] = {64u, LARGE_BYTES};
    for (size_t i = 0u; i < sizeof(sizes) / sizeof(*sizes); ++i)
    {
        const uint64_t single = Measure(sizes[i], 1u);
        Require(Measure(sizes[i], 8u) == single);
    }
    LAIUE_TEST_SUCCESS();
}
