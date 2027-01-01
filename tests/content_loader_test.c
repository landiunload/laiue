#include "content/content_loader.h"
#include "platform/system.h"
#include "test_runtime.h"

#include <string.h>

/* The producer holds no clock-based assumptions about the worker. Block
 * one active read while building the queue, then inspect actual open order. */
static PlatformMutex gate;
static PlatformConditionVariable signalRead;
static bool entered;
static bool proceed;
static char opened[32];
static uint32_t openCount;
static uint32_t closeCount;

static void Expect(bool condition, const char *reason)
{
    if (!condition)
    {
        LaiueTestRuntimeWrite(reason);
        LaiueTestRuntimeWrite("\n");
        LaiueTestRuntimeExit(1);
    }
}

static char LeafInitial(const char *path)
{
    const char *name = path;
    for (; *path; ++path)
        if (*path == '/' || *path == '\\')
            name = path + 1;
    return *name;
}

bool LoaderTestInfo(const char *path, PlatformPathInformation *info)
{
    *info = (PlatformPathInformation){
        .exists = true, .isDirectory = true, .isSymbolicLink = LeafInitial(path) == 'l'};
    return true;
}

bool LoaderTestOpen(const char *path, PlatformReadFile *file, uint64_t *size)
{
    const char name = LeafInitial(path);
    Expect(openCount < sizeof(opened), "unexpected extra open");
    opened[openCount++] = name;
    if (name == 'x')
        return false;
    file->opaque[0] = (uintptr_t)(uint8_t)name;
    *size = name == 'e' ? 0u : (name == 'h' ? 5u : 1u);
    return true;
}

bool LoaderTestRead(PlatformReadFile *file, uint64_t offset, void *buffer, uint32_t count,
                    uint32_t *readCount)
{
    const uint8_t name = (uint8_t)file->opaque[0];
    Expect(offset == 0u && count == 1u, "only nonempty files within budget can be read");
    if (name == 'g')
    {
        PlatformMutexLock(&gate);
        entered = true;
        PlatformConditionVariableWakeAll(&signalRead);
        while (!proceed)
            PlatformConditionVariableWait(&signalRead, &gate);
        PlatformMutexUnlock(&gate);
    }
    *(uint8_t *)buffer = name;
    *readCount = name == 't' ? 0u : count;
    return true;
}

void LoaderTestClose(PlatformReadFile *file)
{
    if (file->opaque[0] != 0u)
        ++closeCount;
    file->opaque[0] = 0u;
}

static uint64_t Submit(LaiueContentLoader *loader, const wchar_t *name, uint32_t priority)
{
    uint64_t ticket = 0u;
    Expect(LaiueContentLoaderRequest(loader, LAIUE_CONTENT_TEXTURE, name, NULL, priority,
                                     &ticket) == LAIUE_CONTENT_LOAD_OK,
           "submit texture");
    return ticket;
}

static void Release(LaiueContentLoader *loader, uint64_t ticket)
{
    Expect(LaiueContentLoaderRelease(loader, ticket) == LAIUE_CONTENT_LOAD_OK,
           "release live ticket");
}

static const uint8_t *Receive(LaiueContentLoader *loader, uint64_t ticket, uint32_t expected,
                              uint8_t value)
{
    const uint8_t *bytes = (const uint8_t *)opened;
    uint64_t size = 99u;
    uint32_t status;
    do
    {
        status = LaiueContentLoaderPoll(loader, ticket, &bytes, &size);
        if (status == LAIUE_CONTENT_LOAD_PENDING)
            PlatformSleepMilliseconds(1u);
    } while (status == LAIUE_CONTENT_LOAD_PENDING);
    Expect(status == expected, "unexpected final status");
    if (value != 0u)
        Expect(size == 1u && bytes && *bytes == value, "wrong file delivered");
    else
        Expect(size == 0u && bytes == NULL, "empty and failed reads expose no data");
    return bytes;
}

static uint64_t StartBlockedRead(LaiueContentLoader *loader)
{
    PlatformMutexLock(&gate);
    entered = false;
    proceed = false;
    PlatformMutexUnlock(&gate);
    const uint64_t ticket = Submit(loader, L"g.lt", 1u);
    PlatformMutexLock(&gate);
    while (!entered)
        PlatformConditionVariableWait(&signalRead, &gate);
    PlatformMutexUnlock(&gate);
    return ticket;
}

static void ResumeRead(void)
{
    PlatformMutexLock(&gate);
    proceed = true;
    PlatformConditionVariableWakeAll(&signalRead);
    PlatformMutexUnlock(&gate);
}

static void TestOrdering(LaiueContentLoader *loader)
{
    const uint64_t first = StartBlockedRead(loader);
    const uint64_t shared = Submit(loader, L"g.lt", 1u);
    Release(loader, first);
    const uint64_t a = Submit(loader, L"a.lt", 3u);
    const uint64_t b = Submit(loader, L"b.lt", 3u);
    const uint64_t c = Submit(loader, L"c.lt", 1u);
    const uint64_t promoted = Submit(loader, L"c.lt", 10u);
    const uint64_t dropped = Submit(loader, L"b.lt", 20u);
    const uint64_t cancelled = Submit(loader, L"z.lt", 30u);
    uint64_t extra;
    Expect(LaiueContentLoaderRequest(loader, LAIUE_CONTENT_TEXTURE, L"g.lt", NULL, 0u, &extra) ==
               LAIUE_CONTENT_LOAD_FULL,
           "capacity counts interests including duplicates");
    Release(loader, dropped);
    Release(loader, cancelled);
    Expect(LaiueContentLoaderRelease(loader, first) == LAIUE_CONTENT_LOAD_INVALID,
           "a stale ticket cannot cancel a reused slot");
    uint64_t size = 1u;
    const uint8_t *data = (const uint8_t *)opened;
    Expect(LaiueContentLoaderPoll(loader, a, &data, &size) == LAIUE_CONTENT_LOAD_PENDING &&
               data == NULL && size == 0u,
           "poll returns immediately during blocked I/O");

    ResumeRead();
    Receive(loader, shared, LAIUE_CONTENT_LOAD_OK, 'g');
    Receive(loader, a, LAIUE_CONTENT_LOAD_OK, 'a');
    Receive(loader, b, LAIUE_CONTENT_LOAD_OK, 'b');
    const uint8_t *payload = Receive(loader, promoted, LAIUE_CONTENT_LOAD_OK, 'c');
    Expect(Receive(loader, c, LAIUE_CONTENT_LOAD_OK, 'c') == payload,
           "two tickets share the same immutable buffer");
    Release(loader, c);
    Expect(openCount == 4u && memcmp(opened, "gcab", 4u) == 0,
           "priority changes with live interests, ties remain FIFO, cancelled jobs never open");

    const uint64_t limited = Submit(loader, L"d.lt", 0u);
    Receive(loader, limited, LAIUE_CONTENT_LOAD_LIMIT, 0u);
    Release(loader, limited);
    Expect(*payload == 'c', "a surviving reader keeps its allocation");
    Release(loader, promoted);
    const uint64_t retry = Submit(loader, L"d.lt", 0u);
    Receive(loader, retry, LAIUE_CONTENT_LOAD_OK, 'd');
    Release(loader, retry);
    Release(loader, a);
    Release(loader, b);
    Release(loader, shared);
}

static void TestLastCancellation(LaiueContentLoader *loader)
{
    const uint32_t before = openCount;
    const uint64_t cancelled = StartBlockedRead(loader);
    Release(loader, cancelled);
    const uint64_t next = Submit(loader, L"g.lt", 0u);
    Receive(loader, cancelled, LAIUE_CONTENT_LOAD_INVALID, 0u);
    ResumeRead();
    Receive(loader, next, LAIUE_CONTENT_LOAD_OK, 'g');
    Expect(openCount == before + 2u, "orphaned in-flight data was discarded");
    Release(loader, next);
}

static void TestMaximumCapacity(LaiueContentCatalog *catalog)
{
    static uint64_t tickets[LAIUE_CONTENT_LOADER_MAX_CAPACITY - 1u];
    const uint32_t count = LAIUE_CONTENT_LOADER_MAX_CAPACITY - 1u;
    const uint32_t before = openCount;
    LaiueContentLoader *loader =
        LaiueContentLoaderCreate(catalog, LAIUE_CONTENT_LOADER_MAX_CAPACITY, 1u);
    Expect(loader != NULL, "create maximum capacity loader");
    const uint64_t first = StartBlockedRead(loader);
    tickets[0] = first;
    for (uint32_t i = 1u; i < count; ++i)
        tickets[i] = Submit(loader, L"z.lt", i);
    const uint64_t kept = Submit(loader, L"a.lt", 0u);

    /* Leave only the last request alive between waves. Cancel the queued
     * work twice, then fill every other place with a completed duplicate. */
    const uint8_t *shared = NULL;
    for (uint32_t pass = 0u; pass < 2u; ++pass)
    {
        uint64_t extra;
        Expect(LaiueContentLoaderRequest(loader, LAIUE_CONTENT_TEXTURE, L"a.lt", NULL, 0u,
                                         &extra) == LAIUE_CONTENT_LOAD_FULL,
               "no extra ticket at maximum capacity");
        Expect(LaiueContentLoaderRequest(loader, LAIUE_CONTENT_TEXTURE, L"../a.lt", NULL, 0u,
                                         &extra) == LAIUE_CONTENT_LOAD_INVALID,
               "invalid paths are rejected even when full");
        for (uint32_t i = 0u; i < count; ++i)
            Release(loader, tickets[i]);
        if (pass)
        {
            ResumeRead();
            shared = Receive(loader, kept, LAIUE_CONTENT_LOAD_OK, 'a');
        }
        for (uint32_t i = 0u; i < count; ++i)
        {
            const uint64_t stale = tickets[i];
            tickets[i] = Submit(loader, pass ? L"a.lt" : L"z.lt", i);
            Expect(LaiueContentLoaderRelease(loader, stale) == LAIUE_CONTENT_LOAD_INVALID,
                   "cancelled ticket cannot release another request");
        }
    }
    Receive(loader, first, LAIUE_CONTENT_LOAD_INVALID, 0u);
    for (uint32_t i = 0u; i < count; ++i)
    {
        Expect(Receive(loader, tickets[i], LAIUE_CONTENT_LOAD_OK, 'a') == shared,
               "all duplicates share the retained result");
        Release(loader, tickets[i]);
    }
    Expect(Receive(loader, kept, LAIUE_CONTENT_LOAD_OK, 'a') == shared, "last ticket survives");
    Release(loader, kept);
    LaiueContentLoaderDestroy(loader);
    Expect(openCount == before + 2u, "only the active and retained files opened");
}

LAIUE_TEST_ENTRY(ContentLoaderTestEntryPoint)
{
    Expect(PlatformMutexInitialize(&gate) && PlatformConditionVariableInitialize(&signalRead),
           "initialize read gate");
    LaiueContentCatalog *catalog = LaiueContentCatalogCreate(L".");
    Expect(catalog != NULL, "create catalog");
    Expect(!LaiueContentLoaderCreate(catalog, 0u, 1u) &&
               !LaiueContentLoaderCreate(catalog, LAIUE_CONTENT_LOADER_MAX_CAPACITY + 1u, 1u) &&
               !LaiueContentLoaderCreate(catalog, 1u, 0u),
           "reject invalid loader bounds");
    LaiueContentLoader *loader = LaiueContentLoaderCreate(catalog, 7u, 4u);
    Expect(loader != NULL, "create bounded loader");
    uint64_t ticket;
    Expect(LaiueContentLoaderRequest(loader, LAIUE_CONTENT_TEXTURE, L"../a.lt", NULL, 1u,
                                     &ticket) == LAIUE_CONTENT_LOAD_INVALID &&
               LaiueContentLoaderRequest(loader, LAIUE_CONTENT_TEXTURE_PACK, L"pack.ltp",
                                         L"ui/../a.lt", 1u, &ticket) == LAIUE_CONTENT_LOAD_INVALID,
           "unsafe paths fail before queueing");
    TestOrdering(loader);
    TestLastCancellation(loader);
    const uint32_t before = openCount;
    Expect(LaiueContentLoaderRequest(loader, LAIUE_CONTENT_TEXTURE_PACK, L"link.ltp", L"icon.lt",
                                     0u, &ticket) == LAIUE_CONTENT_LOAD_OK,
           "submit linked pack");
    Receive(loader, ticket, LAIUE_CONTENT_LOAD_IO_ERROR, 0u);
    Expect(openCount == before, "refuse to traverse a linked pack");
    Release(loader, ticket);
    static const wchar_t *const names[] = {L"x.lt", L"t.lt", L"h.lt", L"e.lt", L"a.lt"};
    static const uint32_t expected[] = {LAIUE_CONTENT_LOAD_IO_ERROR, LAIUE_CONTENT_LOAD_IO_ERROR,
                                        LAIUE_CONTENT_LOAD_LIMIT, LAIUE_CONTENT_LOAD_OK,
                                        LAIUE_CONTENT_LOAD_OK};
    for (uint32_t i = 0u; i < sizeof(names) / sizeof(*names); ++i)
    {
        ticket = Submit(loader, names[i], 0u);
        Receive(loader, ticket, expected[i], i == 4u ? 'a' : 0u);
        Release(loader, ticket);
    }
    LaiueContentLoaderDestroy(loader);
    TestMaximumCapacity(catalog);
    Expect(closeCount + 1u == openCount, "all opened files were closed, one open failed");
    LaiueContentCatalogDestroy(catalog);
    PlatformConditionVariableDestroy(&signalRead);
    PlatformMutexDestroy(&gate);
    LAIUE_TEST_SUCCESS();
}
