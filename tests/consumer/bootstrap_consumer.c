#include "flow/flow.h"
#include "mod/application.h"
#include "numeric/decimal_service.h"
#include "mod/module_host.h"
#include "numeric/numeric_service.h"

#include <stdint.h>
#include <string.h>
#include <wchar.h>

#if defined(LAIUE_CONSUMER_HAS_CONFIG)
#include "config/config.h"

static bool CheckConfig(void)
{
    static const char text[] = "limit = 250\r\n";
    LaiueConfigSliceV1 rest = {text, sizeof(text) - 1u}, line, key, value;
    uint32_t limit;
    return LaiueConfigNextLine(&rest, &line) && !rest.size &&
           LaiueConfigSplit(line, '=', &key, &value) && LaiueConfigEquals(key, "limit") &&
           LaiueConfigParseU32(value, &limit) && limit == 250u;
}
#endif

#if defined(LAIUE_CONSUMER_HAS_ARENA)
#include "arena/arena.h"

static bool CheckArena(void)
{
    unsigned char storage[64];
    LaiueArenaV1 pool;
    if (!LaiueArenaInit(&pool, storage, sizeof(storage)) || !LaiueArenaTake(&pool, 3u, 1u, 1u))
        return false;
    const size_t mark = pool.used;
    void *temporary = LaiueArenaTake(&pool, 4u, 8u, 8u);
    return temporary && (uintptr_t)temporary % 8u == 0u &&
           !LaiueArenaTake(&pool, sizeof(storage), 1u, 1u) && LaiueArenaRewind(&pool, mark) &&
           LaiueArenaTake(&pool, 4u, 8u, 8u) == temporary;
}
#endif

#if defined(LAIUE_CONSUMER_HAS_CHANNEL)
#include "channel/channel_service.h"

static bool CheckChannel(void)
{
    LaiueModuleHost *owner = NULL;
    LaiueModuleDiagnostic diagnostic;
    const LaiueChannelServiceV1 *api = LaiueModuleOpenServiceV1(
        "channel", LAIUE_CHANNEL_SERVICE_NAME, LAIUE_CHANNEL_SERVICE_ABI_VERSION_1, sizeof(*api),
        &owner, &diagnostic);
    if (!api)
        return false;
    const uint32_t input[] = {7u, 13u, 39u};
    uint32_t output[2] = {0};
    LaiueChannel *channel = api->create(2u, sizeof(input[0]));
    const bool valid = channel && api->write(channel, input, 3u) == 2u &&
                       api->read(channel, output, 2u) == 2u && output[0] == 7u && output[1] == 13u;
    api->destroy(channel);
    LaiueModuleHostDestroy(owner);
    return valid;
}
#endif

#if defined(LAIUE_CONSUMER_HAS_SNAPSHOT)
#include "snapshot/snapshot_service.h"

static bool CheckSnapshot(void)
{
    LaiueModuleHost *owner = NULL;
    LaiueModuleDiagnostic diagnostic;
    const LaiueSnapshotServiceV1 *api = LaiueModuleOpenServiceV1(
        "snapshot", LAIUE_SNAPSHOT_SERVICE_NAME, LAIUE_SNAPSHOT_SERVICE_ABI_VERSION_1, sizeof(*api),
        &owner, &diagnostic);
    if (!api)
        return false;
    LaiueSnapshot *snapshot = api->create(sizeof(uint32_t));
    uint32_t *frame = api->beginWrite(snapshot);
    if (frame)
        *frame = 17u;
    uint32_t updated = 0u;
    const uint32_t *value = frame && api->publish(snapshot) ? api->read(snapshot, &updated) : NULL;
    const bool valid = value && updated && *value == 17u && api->beginWrite(snapshot) &&
                       api->cancel(snapshot) && api->read(snapshot, &updated) == value && !updated;
    api->destroy(snapshot);
    LaiueModuleHostDestroy(owner);
    return valid;
}
#endif

#if defined(LAIUE_CONSUMER_HAS_FILE_READER)
#include "file_reader/file_reader_service.h"
#include "read_window/read_window.h"
#include <stdio.h>

static bool CheckFileReader(void)
{
    LaiueModuleHost *owner = NULL;
    LaiueModuleDiagnostic diagnostic;
    const LaiueFileReaderServiceV1 *api = LaiueModuleOpenServiceV1(
        "file_reader", LAIUE_FILE_READER_SERVICE_NAME, LAIUE_FILE_READER_SERVICE_ABI_VERSION_1,
        sizeof(*api), &owner, &diagnostic);
    if (!api)
        return false;
    const char *path = "laiue-reader-test.bin";
    FILE *fixture = NULL;
#if defined(_WIN32)
    fopen_s(&fixture, path, "wbx");
#else
    fixture = fopen(path, "wbx");
#endif
    bool ok = false;
    if (fixture)
    {
        const size_t written = fwrite("0123456789", 1u, 10u, fixture);
        ok = fclose(fixture) == 0 && written == 10u && api->open && api->readAt && api->close;
        for (uint32_t capacity = 0u; ok && capacity <= 8u; capacity += 8u)
        {
            uint64_t size = 0u;
            void *handle = api->open(path, capacity, &size);
            char bytes[5], cache[5];
            LaiueReadWindowV1 window;
            ok = handle && size == 10u &&
                 LaiueReadWindowInit(&window, handle, api->readAt, size, cache, sizeof(cache)) &&
                 LaiueReadWindowViewAt(&window, 0u, 5u) == (uint8_t *)cache &&
                 !memcmp(cache, "01234", 5u) && LaiueReadWindowReadAt(&window, 1u, bytes, 4u) &&
                 !memcmp(bytes, "1234", 4u) && api->readAt(handle, 5u, bytes, 5u) &&
                 !memcmp(bytes, "56789", 5u) && api->readAt(handle, 6u, bytes, 4u) &&
                 !memcmp(bytes, "6789", 4u) && api->readAt(handle, 0u, bytes, 4u) &&
                 !memcmp(bytes, "0123", 4u) && !api->readAt(handle, 7u, bytes, 4u);
            api->close(handle);
        }
        ok = remove(path) == 0 && ok;
        uint64_t size = 1u;
        ok = ok && !api->open(path, 8u, &size) && !size;
    }
    LaiueModuleHostDestroy(owner);
    return ok;
}
#endif

#if defined(LAIUE_CONSUMER_HAS_CSV)
#include "csv/csv_service.h"
#include "write_buffer/write_buffer.h"

typedef struct CsvSink
{
    const LaiueCsvServiceV1 *api;
    LaiueCsvParserV1 *parser;
} CsvSink;

static bool FeedCsv(void *context, const void *bytes, size_t size)
{
    CsvSink *sink = context;
    return sink->api->feed(sink->parser, bytes, size) == LAIUE_CSV_OK;
}

static bool CheckRow(void *context, const LaiueCsvFieldV1 *fields, uint32_t count)
{
    ++*(unsigned *)context;
    return count == 2u && fields[0].size == 3u && !memcmp(fields[0].data, "a;b", 3u) &&
           fields[1].size == 2u && !memcmp(fields[1].data, "42", 2u);
}

static bool CheckCsv(void)
{
    LaiueModuleHost *owner = NULL;
    LaiueModuleDiagnostic diagnostic;
    const LaiueCsvServiceV1 *api =
        LaiueModuleOpenServiceV1("csv", LAIUE_CSV_SERVICE_NAME, LAIUE_CSV_SERVICE_ABI_VERSION_1,
                                 sizeof(*api), &owner, &diagnostic);
    if (!api)
        return false;
    LaiueCsvParserV1 parser = {.structSize = sizeof(parser)};
    char row[5];
    LaiueCsvFieldV1 fields[2];
    const LaiueCsvFieldV1 output[] = {{"a;b", 3u}, {"42", 2u}};
    CsvSink sink = {api, &parser};
    LaiueWriteBuffer buffer = {0};
    char storage[4];
    unsigned rows = 0u;
    const bool valid =
        api->init && api->feed && api->finish && LaiueCsvServiceV1HasWriter(api, sizeof(*api)) &&
        LaiueWriteBufferInit(&buffer, storage, sizeof(storage), FeedCsv, &sink) &&
        api->init(&parser, ';', row, sizeof(row), fields, 2u, CheckRow, &rows) == LAIUE_CSV_OK &&
        api->feed(&parser, "\"a;", 3u) == LAIUE_CSV_OK &&
        api->feed(&parser, "b\";42\n", 6u) == LAIUE_CSV_OK &&
        api->writeRow(';', output, 2u, LaiueWriteBufferWrite, &buffer) == LAIUE_CSV_OK &&
        LaiueWriteBufferFlush(&buffer) && api->finish(&parser) == LAIUE_CSV_OK && rows == 2u;
    LaiueModuleHostDestroy(owner);
    return valid;
}
#endif

#if defined(LAIUE_CONSUMER_HAS_JSON)
#include "json/json_service.h"

static const struct
{
    uint32_t kind, depth;
    const char *text;
} jsonEvents[] = {
    {LAIUE_JSON_BEGIN_OBJECT, 0u, "{"},
    {LAIUE_JSON_KEY, 1u, "rows"},
    {LAIUE_JSON_BEGIN_ARRAY, 1u, "["},
    {LAIUE_JSON_NUMBER, 2u, "-7"},
    {LAIUE_JSON_NUMBER, 2u, "18446744073709551615"},
    {LAIUE_JSON_NUMBER, 2u, "2.50"},
    {LAIUE_JSON_TRUE, 2u, "true"},
    {LAIUE_JSON_NULL, 2u, "null"},
    {LAIUE_JSON_STRING, 2u, "a\"b\n"},
    {LAIUE_JSON_END_ARRAY, 1u, "]"},
    {LAIUE_JSON_END_OBJECT, 0u, "}"},
};

static bool CheckJsonEvent(void *context, const LaiueJsonEventV1 *event)
{
    const size_t i = (*(size_t *)context)++;
    return i < sizeof(jsonEvents) / sizeof(jsonEvents[0]) && event && event->data &&
           event->kind == jsonEvents[i].kind && event->depth == jsonEvents[i].depth &&
           event->size == strlen(jsonEvents[i].text) &&
           !memcmp(event->data, jsonEvents[i].text, event->size);
}

static bool CheckJson(void)
{
    LaiueModuleHost *owner = NULL;
    LaiueModuleDiagnostic diagnostic;
    const LaiueJsonServiceV1 *api =
        LaiueModuleOpenServiceV1("json", LAIUE_JSON_SERVICE_NAME, LAIUE_JSON_SERVICE_ABI_VERSION_1,
                                 LAIUE_JSON_SERVICE_V1_WRITER_SIZE, &owner, &diagnostic);
    if (!api)
        return false;
    static const char expected[] =
        "{\"rows\":[-7,18446744073709551615,2.50,true,null,\"a\\\"b\\n\"]}";
    char bytes[sizeof(expected) - 1u];
    LaiueJsonWriterV1 writer = {.structSize = sizeof(writer)};
    char scratch[4];
    size_t written = 0u, offset = 0u, count = 0u;
    const bool valid =
        api->init && api->beginObject && api->key && api->beginArray && api->i64 && api->u64 &&
        api->number && api->boolean && api->nullValue && api->string && api->end && api->finish &&
        api->init(&writer, bytes, sizeof(bytes)) == LAIUE_JSON_OK &&
        api->beginObject(&writer) == LAIUE_JSON_OK &&
        api->key(&writer, "rows", 4u) == LAIUE_JSON_OK &&
        api->beginArray(&writer) == LAIUE_JSON_OK && api->i64(&writer, -7) == LAIUE_JSON_OK &&
        api->u64(&writer, UINT64_MAX) == LAIUE_JSON_OK &&
        api->number(&writer, "2.50", 4u) == LAIUE_JSON_OK &&
        api->boolean(&writer, true) == LAIUE_JSON_OK && api->nullValue(&writer) == LAIUE_JSON_OK &&
        api->string(&writer, "a\"b\n", 4u) == LAIUE_JSON_OK && api->end(&writer) == LAIUE_JSON_OK &&
        api->end(&writer) == LAIUE_JSON_OK && api->finish(&writer, &written) == LAIUE_JSON_OK &&
        written == sizeof(bytes) && !memcmp(bytes, expected, written) &&
        LaiueJsonServiceV1HasReader(api, api->structSize) &&
        api->read(bytes, written, scratch, sizeof(scratch), CheckJsonEvent, &count, &offset) ==
            LAIUE_JSON_OK &&
        offset == written && count == sizeof(jsonEvents) / sizeof(jsonEvents[0]);
    LaiueModuleHostDestroy(owner);
    return valid;
}
#endif

#if defined(LAIUE_CONSUMER_HAS_DEADLINE)
#include "deadline/deadline_service.h"

static bool CheckDeadlines(void)
{
    LaiueModuleHost *owner = NULL;
    LaiueModuleDiagnostic diagnostic;
    const LaiueDeadlineServiceV1 *api = LaiueModuleOpenServiceV1(
        "deadline", LAIUE_DEADLINE_SERVICE_NAME, LAIUE_DEADLINE_SERVICE_ABI_VERSION_1, sizeof(*api),
        &owner, &diagnostic);
    if (!api)
        return false;
    LaiueDeadlineQueueV1 queue = {.structSize = sizeof(queue)};
    LaiueDeadlineSlotV1 slots[2];
    LaiueDeadlineEventV1 event;
    const bool valid = api->init && api->arm && api->peek && api->cancel && api->popDue &&
                       api->init(&queue, slots, 2u) && api->arm(&queue, 0u, 5u) &&
                       api->arm(&queue, 1u, 10u) && api->arm(&queue, 0u, 20u) &&
                       api->peek(&queue, &event) && event.id == 1u && api->cancel(&queue, 1u) &&
                       !api->popDue(&queue, 19u, &event) && api->popDue(&queue, 20u, &event) &&
                       event.id == 0u && event.dueNanoseconds == 20u && !queue.count;
    LaiueModuleHostDestroy(owner);
    return valid;
}
#endif

#if defined(LAIUE_CONSUMER_HAS_LATENCY)
#include "latency/latency_service.h"

static bool CheckLatency(void)
{
    LaiueModuleHost *owner = NULL;
    LaiueModuleDiagnostic diagnostic;
    const LaiueLatencyServiceV1 *api = LaiueModuleOpenServiceV1(
        "latency", LAIUE_LATENCY_SERVICE_NAME, LAIUE_LATENCY_SERVICE_ABI_VERSION_1, sizeof(*api),
        &owner, &diagnostic);
    if (!api)
        return false;
    LaiueLatencyWindowV1 window = {.structSize = sizeof(window)};
    LaiueLatencySummaryV1 summary = {.structSize = sizeof(summary)};
    uint64_t samples[4], scratch[4];
    const uint64_t durations[] = {9999u, 20u, 10u, 40u, 31u};
    bool valid =
        api->init && api->submit && api->summarize && api->init(&window, samples, 4u) == 1u;
    for (size_t i = 0; valid && i < sizeof(durations) / sizeof(*durations); ++i)
        valid = api->submit(&window, durations[i]) == 1u;
    valid = valid && api->summarize(&window, 31u, scratch, 4u, &summary) == 1u &&
            summary.count == 4u && summary.overBudget == 1u && summary.meanNanoseconds == 25u &&
            summary.p50Nanoseconds == 20u && summary.p95Nanoseconds == 40u &&
            summary.p99Nanoseconds == 40u && summary.maximumNanoseconds == 40u;
    LaiueModuleHostDestroy(owner);
    return valid;
}
#endif

#if defined(LAIUE_CONSUMER_HAS_SERVICES)
#include "http/http_service.h"
#include "journal/journal_service.h"
#include <stdio.h>

#if defined(LAIUE_CONSUMER_HAS_KV)
#include "kv/kv_service.h"
#include "task/task_service.h"

static bool StoreMatches(const LaiueKvServiceV1 *kv, const LaiueJournalServiceV1 *journal,
                         const char *path, uint64_t sequence, const LaiueKvMutation *expected)
{
    LaiueKv *store = NULL;
    if (kv->open(journal, path, sequence, &store) != LAIUE_JOURNAL_OK)
        return false;
    LaiueKvSlice value;
    uint64_t version;
    const bool matches = kv->sequence(store) == sequence &&
                         kv->get(store, expected->key, &value, &version) == LAIUE_JOURNAL_OK &&
                         version == sequence && value.size == expected->value.size && value.data &&
                         memcmp(value.data, expected->value.data, value.size) == 0;
    kv->close(store);
    return matches;
}

static uint32_t TimedCommit(const LaiueKvServiceV1 *kv, LaiueKv *store, uint64_t expected,
                            const LaiueKvMutation *mutation, double *commitSeconds)
{
    if (!commitSeconds)
        return kv->commit(store, expected, mutation, 1u);
    const double started = LaiueApplicationMonotonicSeconds();
    const uint32_t result = kv->commit(store, expected, mutation, 1u);
    *commitSeconds += LaiueApplicationMonotonicSeconds() - started;
    return result;
}

static int CheckStore(const LaiueJournalServiceV1 *journal, double *commitSeconds)
{
    LaiueModuleHost *owner = NULL;
    LaiueModuleDiagnostic diagnostic;
    const LaiueKvServiceV1 *kv =
        LaiueModuleOpenServiceV1("kv", LAIUE_KV_SERVICE_NAME, LAIUE_KV_SERVICE_ABI_VERSION_1,
                                 sizeof(*kv), &owner, &diagnostic);
    if (!kv)
        return 36;
    const char *path = "consumer.kv";
    LaiueKv *store = NULL;
    int result = 37;
    if (kv->create(journal, path, &store) == LAIUE_JOURNAL_OK)
    {
        const LaiueKvMutation insert = {LAIUE_KV_INSERT, {"key", 3u}, {"value", 5u}, 0u};
        const uint32_t written = TimedCommit(kv, store, 0u, &insert, commitSeconds);
#if defined(LAIUE_KV_SERVICE_V1_BASE_SIZE)
        const char *backup = "consumer.snapshot.kv";
        const LaiueKvMutation update = {LAIUE_KV_UPDATE, insert.key, {"new", 3u}, 1u};
        LaiueJournalSnapshot *snapshot = NULL;
        const bool updated = written == LAIUE_JOURNAL_OK && kv->structSize >= sizeof(*kv) &&
                             journal->structSize >= sizeof(*journal) && kv->capture &&
                             journal->copySnapshot && journal->releaseSnapshot &&
                             kv->capture(store, 1u, &snapshot) == LAIUE_JOURNAL_OK && snapshot &&
                             TimedCommit(kv, store, 1u, &update, commitSeconds) == LAIUE_JOURNAL_OK;
        kv->close(store);
        const bool copied =
            updated && journal->copySnapshot(snapshot, backup, NULL, NULL) == LAIUE_JOURNAL_OK;
        if (snapshot)
            journal->releaseSnapshot(snapshot);
        if (copied)
        {
            if (StoreMatches(kv, journal, backup, 1u, &insert) &&
                StoreMatches(kv, journal, path, 2u, &update))
                result = 0;
            if (remove(backup) != 0)
                result = 38;
        }
#else
        kv->close(store);
        if (written == LAIUE_JOURNAL_OK && StoreMatches(kv, journal, path, 1u, &insert))
            result = 0;
#endif
        if (remove(path) != 0)
            result = 38;
    }
    LaiueModuleHostDestroy(owner);
    return result;
}

#if defined(LAIUE_TASK_QUEUE_SERVICE_NAME)
typedef struct StoreRun
{
    const LaiueJournalServiceV1 *journal;
    double started;
    double finished;
    double commitSeconds;
} StoreRun;

static uint32_t RunStore(void *context)
{
    StoreRun *run = context;
    run->started = LaiueApplicationMonotonicSeconds();
    const uint32_t result = (uint32_t)CheckStore(run->journal, &run->commitSeconds);
    run->finished = LaiueApplicationMonotonicSeconds();
    return result;
}

static int CheckQueuedStore(const LaiueJournalServiceV1 *journal)
{
    LaiueModuleHost *owner = NULL;
    LaiueModuleDiagnostic diagnostic;
#if defined(LAIUE_TASK_QUEUE_SERVICE_V1_BASE_SIZE)
    const uint32_t minimum = LAIUE_TASK_QUEUE_SERVICE_V1_BASE_SIZE;
#else
    const uint32_t minimum = sizeof(LaiueTaskQueueServiceV1);
#endif
    const LaiueTaskQueueServiceV1 *api = LaiueModuleOpenServiceV1(
        "task", LAIUE_TASK_QUEUE_SERVICE_NAME, LAIUE_TASK_QUEUE_SERVICE_ABI_VERSION_1, minimum,
        &owner, &diagnostic);
    if (!api)
        return 39;
    LaiueTaskQueue *(*create)(uint32_t, uint32_t) = api->create;
    uint32_t (*takeNext)(LaiueTaskQueue *, uint64_t *, uint32_t *) = NULL;
    void (*join)(LaiueTaskQueue *) = NULL;
#if defined(LAIUE_TASK_QUEUE_SERVICE_V1_JOIN_SIZE)
    if (api->structSize >= LAIUE_TASK_QUEUE_SERVICE_V1_JOIN_SIZE)
        join = api->join;
    const uint32_t completionSize = LAIUE_TASK_QUEUE_SERVICE_V1_COMPLETIONS_SIZE;
#elif defined(LAIUE_TASK_QUEUE_SERVICE_V1_BASE_SIZE)
    const uint32_t completionSize = sizeof(*api);
#endif
#if defined(LAIUE_TASK_QUEUE_SERVICE_V1_BASE_SIZE)
    if (api->structSize >= completionSize && api->createWithCompletions && api->takeNext)
    {
        create = api->createWithCompletions;
        takeNext = api->takeNext;
    }
#endif
    LaiueTaskQueue *queue = create(1u, 2u);
    uint64_t ticket = 0u, received = 0u;
    uint32_t result = 40u, value = 40u, unused = 0u;
    StoreRun run = {journal, 0.0, 0.0, 0.0};
    double submitted = 0.0, collected = 0.0;
    const char *stage = "create";
    uint32_t status = LAIUE_TASK_QUEUE_INVALID;
    if (!queue)
        goto done;
    stage = "initial takeNext";
    if (takeNext && (status = takeNext(queue, &received, &unused)) != LAIUE_TASK_QUEUE_PENDING)
        goto done;
    stage = "submit";
    submitted = LaiueApplicationMonotonicSeconds();
    status = api->submit(queue, RunStore, &run, &ticket);
    if (status != LAIUE_TASK_QUEUE_OK)
        goto done;

    /* Durable sync can outlast an arbitrary polling budget. The outer
     * CTest watchdog bounds the entire process, including shutdown. */
    if (join)
        join(queue);
    else
        api->stop(queue);
    stage = "collect";
    for (;;)
    {
        status = takeNext ? takeNext(queue, &received, &value) : api->take(queue, ticket, &value);
        if (join || status != LAIUE_TASK_QUEUE_PENDING)
            break;
        LaiueApplicationSleepMilliseconds(1u); /* Older providers only. */
    }
    if (status != LAIUE_TASK_QUEUE_OK || (takeNext && received != ticket))
        goto done;
    collected = LaiueApplicationMonotonicSeconds();
    stage = "drained";
    if (takeNext && (status = takeNext(queue, &received, &unused)) != LAIUE_TASK_QUEUE_STOPPED)
        goto done;
    if (value == 0u)
    {
        stage = "timing";
        /* The completion synchronizes access to the callback's measurements. */
        const double workerSeconds = run.finished - run.started;
        if (!(submitted <= run.started && run.started <= run.finished &&
              run.finished <= collected && run.commitSeconds >= 0.0 &&
              run.commitSeconds <= workerSeconds))
            goto done;
        printf("kv_queue_timing_ms submit_to_start=%.3f worker=%.3f kv_commit=%.3f "
               "finish_to_collect=%.3f total=%.3f\n",
               (run.started - submitted) * 1000.0, workerSeconds * 1000.0,
               run.commitSeconds * 1000.0, (collected - run.finished) * 1000.0,
               (collected - submitted) * 1000.0);
    }
    result = value;
done:
    if (result == 40u)
        fprintf(stderr, "KV queue %s failed (status %u, ticket %llu, received %llu)\n", stage,
                status, (unsigned long long)ticket, (unsigned long long)received);
    api->destroy(queue);
    LaiueModuleHostDestroy(owner);
    return (int)result;
}
#endif
#endif

static int CheckServices(void)
{
    LaiueModuleHost *owner = NULL;
    LaiueModuleDiagnostic diagnostic;
    const LaiueJournalServiceV1 *journal = LaiueModuleOpenServiceV1(
        "journal", LAIUE_JOURNAL_SERVICE_NAME, LAIUE_JOURNAL_SERVICE_ABI_VERSION_1,
        sizeof(*journal), &owner, &diagnostic);
    if (!journal)
        return 30;
    const char *path = "consumer.journal";
    LaiueJournal *log = NULL;
    int result = 31;
    if (journal->create(path, 64u, &log) == LAIUE_JOURNAL_OK)
    {
        const uint32_t written = journal->append(log, 0u, "sdk", 3u);
        journal->close(log);
        if (written == LAIUE_JOURNAL_OK && journal->open(path, 64u, 1u, &log) == LAIUE_JOURNAL_OK)
        {
            if (journal->sequence(log) == 1u)
                result = 0;
            journal->close(log);
        }
        if (remove(path) != 0)
            result = 32;
    }
#if defined(LAIUE_CONSUMER_HAS_KV)
    if (result == 0)
#if defined(LAIUE_TASK_QUEUE_SERVICE_NAME)
        result = CheckQueuedStore(journal);
#else
        result = CheckStore(journal, NULL);
#endif
#endif
    LaiueModuleHostDestroy(owner);
    if (result != 0)
        return result;

    const LaiueHttpServiceV1 *http =
        LaiueModuleOpenServiceV1("http", LAIUE_HTTP_SERVICE_NAME, LAIUE_HTTP_SERVICE_ABI_VERSION_1,
                                 sizeof(*http), &owner, &diagnostic);
    if (!http)
        return 33;
    LaiueHttpServer *server =
        http->openPool ? http->openPool(0u, 1024u, 1000u, 4u, LAIUE_HTTP_STRICT_BROWSER) : NULL;
    if (!server || !http->port(server) || !http->header || !http->replyTyped)
        result = 34;
    http->close(server);
    LaiueModuleHostDestroy(owner);
    return result;
}
#endif

/* Exercises the installed SDK from an ordinary console application. */
int main(int argc, char **argv)
{
    (void)argv;
    wchar_t directory[LAIUE_APPLICATION_PATH_CAPACITY];
    wchar_t fileName[LAIUE_MODULE_ARTIFACT_NAME_CAPACITY];
    if (LaiueApplicationExecutableDirectory(directory, LAIUE_APPLICATION_PATH_CAPACITY) == 0u ||
        LaiueModuleArtifactFileNameV1("numeric", fileName, LAIUE_MODULE_ARTIFACT_NAME_CAPACITY) !=
            LAIUE_MODULE_OK)
        return 1;
    const double started = LaiueApplicationMonotonicSeconds();

    LaiueModuleHostConfigV1 config;
    LaiueModuleHostConfigInitialize(&config);
    LaiueModuleDiagnostic diagnostic;
#if defined(LAIUE_CONSUMER_HAS_ARENA)
    if (!CheckArena())
        return 46;
#endif
#if defined(LAIUE_CONSUMER_HAS_CONFIG)
    if (!CheckConfig())
        return 47;
#endif
#if defined(LAIUE_CONSUMER_HAS_CHANNEL)
    if (!CheckChannel())
        return 44;
#endif
#if defined(LAIUE_CONSUMER_HAS_SNAPSHOT)
    if (!CheckSnapshot())
        return 45;
#endif
#if defined(LAIUE_CONSUMER_HAS_FILE_READER)
    if (!CheckFileReader())
        return 49;
#endif
#if defined(LAIUE_CONSUMER_HAS_CSV)
    if (!CheckCsv())
        return 48;
#endif
#if defined(LAIUE_CONSUMER_HAS_JSON)
    if (!CheckJson())
        return 50;
#endif
#if defined(LAIUE_CONSUMER_HAS_DEADLINE)
    if (!CheckDeadlines())
        return 43;
#endif
#if defined(LAIUE_CONSUMER_HAS_LATENCY)
    /* Also runs before the SDK-wide DLL copy, with numeric moved out of the way. */
    if (!CheckLatency())
        return 42;
#endif
    if (argc == 2)
    {
        /* The adapter's providers are outside the executable directory. */
        static const wchar_t suffix[] = L"/providers";
        const size_t length = wcslen(directory);
        if (length + sizeof(suffix) / sizeof(*suffix) > LAIUE_APPLICATION_PATH_CAPACITY)
            return 9;
        wmemcpy(directory + length, suffix, sizeof(suffix) / sizeof(*suffix));
        LaiueModuleHost *owner = NULL;
        const LaiueDecimalServiceV1 *table = LaiueModuleOpenServiceAtV1(
            directory, "numeric", LAIUE_DECIMAL_SERVICE_NAME, LAIUE_DECIMAL_SERVICE_ABI_VERSION_1,
            sizeof(*table), &owner, &diagnostic);
        int64_t units = 0;
        if (!table)
            return 10;
        const int valid = table->tryParseI64 && table->tryParseI64("2", 1u, 2u, &units);
        LaiueModuleHostDestroy(owner);
        return valid && units == 200 ? 0 : 11;
    }
    LaiueModuleHost *host = LaiueModuleHostCreate(&config, &diagnostic);
    if (host == NULL)
        return 2;

    static const char *const names[] = {"numeric"};
    LaiueModuleLoadReportEntryV1 entries[1];
    LaiueModuleLoadReportV1 report;
    LaiueModuleLoadReportInitialize(&report, entries, 1u);
    const LaiueModuleNamedProfileV1 profile = {
        .structSize = sizeof(profile),
        .names = names,
        .nameCount = 1u,
    };
    const LaiueModuleStatus status =
        LaiueModuleHostLoadNamedProfileV1(host, &profile, &report, &diagnostic);
    int result = 0;
    if (status != LAIUE_MODULE_OK || report.loadedCount != 1u ||
        LaiueModuleHostIsLoaded(host, "laiue.numeric") == 0u)
        result = 3;
    else
    {
        const LaiueNumericServiceV1 *numeric = LaiueModuleHostQueryService(
            host, LAIUE_NUMERIC_SERVICE_NAME, LAIUE_NUMERIC_SERVICE_ABI_VERSION_1,
            sizeof(LaiueNumericServiceV1), NULL, NULL);
        if (numeric == NULL || numeric->structSize < sizeof(*numeric) ||
            numeric->abiVersion != LAIUE_NUMERIC_SERVICE_ABI_VERSION_1 || numeric->init == NULL ||
            numeric->destroy == NULL || numeric->tryAddInt64InPlace == NULL ||
            numeric->compareAddInt64ToInt64 == NULL)
            result = 4;
        else
        {
            InfiniteCoord value;
            numeric->init(&value);
            if (numeric->tryAddInt64InPlace(&value, -17) == 0u ||
                numeric->compareAddInt64ToInt64(&value, 0, -17) != 0)
                result = 5;
            numeric->destroy(&value);
        }
    }
    LaiueModuleServiceLeaseV1 lease = {0};
    if (result == 0)
    {
        if (LaiueModuleHostAcquireServiceV1(
                host, LAIUE_DECIMAL_SERVICE_NAME, LAIUE_DECIMAL_SERVICE_ABI_VERSION_1,
                sizeof(LaiueDecimalServiceV1), &lease) != LAIUE_MODULE_OK)
            result = 20;
        else
        {
            const LaiueDecimalServiceV1 *retained = lease.table;
            int64_t parsed = 0;
            if (LaiueModuleHostUnloadV1(host, "laiue.numeric", LAIUE_MODULE_UNLOAD_DEPENDENTS,
                                        &diagnostic) != LAIUE_MODULE_IN_USE ||
                !LaiueModuleHostIsLoaded(host, "laiue.numeric") ||
                !retained->tryParseI64("1.23", 4u, 2u, &parsed) || parsed != 123)
                result = 21;
            if (LaiueModuleHostReleaseServiceV1(host, &lease) != LAIUE_MODULE_OK ||
                LaiueModuleHostUnloadV1(host, "laiue.numeric", 0u, &diagnostic) !=
                    LAIUE_MODULE_OK ||
                LaiueModuleHostQueryService(host, LAIUE_DECIMAL_SERVICE_NAME, 1u, 1u, NULL, NULL))
                result = 22;
        }
    }
    if (result == 0 && LaiueApplicationMonotonicSeconds() < started)
        result = 6;
    LaiueModuleHostUnloadAll(host);
    LaiueModuleHostDestroy(host);
    if (result != 0)
        return result;

    const uint32_t offsets[] = {0u, 1u, 1u};
    const uint32_t targets[] = {1u};
    const LaiueFlowV1 graph = {sizeof(graph), 2u, offsets, 1u, targets};
    uint32_t cursor = 0u;
    if (!LaiueFlowValidate(&graph) || !LaiueFlowStep(&graph, &cursor, 0u) || cursor != 1u)
        return 7;
    const LaiueDecimalServiceV1 *decimal = LaiueModuleOpenServiceV1(
        "numeric", LAIUE_DECIMAL_SERVICE_NAME, LAIUE_DECIMAL_SERVICE_ABI_VERSION_1,
        sizeof(*decimal), &host, &diagnostic);
    int64_t units = 0;
    if (!decimal || !decimal->tryParseI64 || !decimal->tryParseI64("1.23", 4u, 2u, &units) ||
        units != 123)
        result = 8;
#if defined(LAIUE_UINT128_TEXT_CAPACITY)
    const LaiueUInt128 one = {0u, 1u};
    const LaiueUInt128 boundary = {1u, 0u};
    LaiueUInt128 wide;
    char text[LAIUE_UINT128_TEXT_CAPACITY];
    if (result == 0 &&
        (!decimal->tryParseU128 || !decimal->formatU128 || !decimal->tryAddU128 ||
         !decimal->trySubU128 || !decimal->compareU128 ||
         !decimal->tryParseU128("18446744073709551615", 20u, &wide) ||
         !decimal->tryAddU128(wide, one, &wide) || decimal->compareU128(wide, boundary) != 0 ||
         decimal->formatU128(wide, text, sizeof(text)) != 20u ||
         strcmp(text, "18446744073709551616") != 0 || !decimal->trySubU128(wide, one, &wide) ||
         wide.hi != 0u || wide.lo != UINT64_MAX))
        result = 35;
#endif
#if defined(LAIUE_DECIMAL_HAS_MULDIV_U64)
    uint64_t quotient = 0u;
    if (result == 0 && (!decimal->tryMulDivFloorU64 ||
                        !decimal->tryMulDivFloorU64(UINT64_MAX, 3u, 5u, &quotient) ||
                        quotient != (UINT64_MAX / 5u) * 3u ||
                        decimal->tryMulDivFloorU64(UINT64_MAX, 2u, 1u, &quotient) ||
                        quotient != (UINT64_MAX / 5u) * 3u))
        result = 41;
#endif
    LaiueModuleHostDestroy(host);
#if defined(LAIUE_CONSUMER_HAS_SERVICES)
    if (result == 0)
        result = CheckServices();
#endif
    return result;
}
