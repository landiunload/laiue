#include "mod/application.h"
#include "mod/module_host.h"
#include "mod/worker.h"
#include "numeric/decimal_service.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define WAIT_MS 30000u

/* The installed-consumer test has a private working directory. */
static FILE *Gate(const char *mode)
{
#if defined(_MSC_VER)
    FILE *file = NULL;
    return fopen_s(&file, "laiue-worker.ready", mode) == 0 ? file : NULL;
#else
    return fopen("laiue-worker.ready", mode);
#endif
}

/* Run a real provider in the child. Faults happen while its host is live. */
static uint32_t Parse(const void *service, uint32_t attempt, uint8_t *bytes, uint32_t *size)
{
    if (*size == 0u || *size == LAIUE_WORKER_CAPACITY)
        return 0u;
    if (*size == 1u && (bytes[0] == 'g' || bytes[0] == '#'))
    {
        if (bytes[0] == 'g')
        {
            FILE *gate;
            while ((gate = Gate("r")) == NULL)
                LaiueApplicationSleepMilliseconds(1u);
            fclose(gate);
        }
        static uint8_t sequence;
        bytes[0] = ++sequence;
        return 0u;
    }
    const LaiueDecimalServiceV1 *decimal = service;
    if (bytes[0] == '!' || (bytes[0] == '?' && attempt == 1u))
    {
        bytes[0] = 0u;
        _Exit(37);
    }
    if (bytes[0] == 'x')
        _Exit(0);
    if (bytes[0] == 'z')
        LaiueApplicationSleepMilliseconds(10000u);
    int64_t value = 0;
    const uint32_t skip = bytes[0] == '?' ? 1u : 0u;
    const uint32_t valid =
        decimal->tryParseI64((const char *)bytes + skip, *size - skip, 2u, &value);
    if (bytes[0] == '+')
    {
        *size = LAIUE_WORKER_CAPACITY + 1u;
        return 0u;
    }
    if (!valid)
        return 2u;
    memcpy(bytes, &value, sizeof(value));
    *size = sizeof(value);
    return 0u;
}

#define CHECK(condition)                                                                           \
    do                                                                                             \
    {                                                                                              \
        if (!(condition))                                                                          \
        {                                                                                          \
            fprintf(stderr, "worker check failed on line %d: %s\n", __LINE__, #condition);         \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

static int TestQueue(LaiueWorkerPool *pool)
{
    /* Hold the sole worker until the queued job has been cancelled and its
     * slot reused. This also makes the input-copy check independent of timing. */
    LaiueWorkerResultV1 result = {.size = 42u};
    uint64_t first, cancelled, next;
    CHECK(LaiueWorkerPoolSubmitV1(pool, "g", 1u, WAIT_MS, 0u, &first) == LAIUE_WORKER_OK);
    CHECK(LaiueWorkerPoolSubmitV1(pool, "!", 1u, WAIT_MS, 0u, &cancelled) == LAIUE_WORKER_OK);
    CHECK(LaiueWorkerPoolTakeV1(pool, cancelled, 0u, &result) == LAIUE_WORKER_PENDING &&
          result.size == 42u);
    CHECK(LaiueWorkerPoolCancelV1(pool, cancelled) == LAIUE_WORKER_OK);
    CHECK(LaiueWorkerPoolCancelV1(pool, cancelled) == LAIUE_WORKER_BUSY);
    CHECK(LaiueWorkerPoolSubmitV1(pool, NULL, 0u, WAIT_MS, 0u, &next) == LAIUE_WORKER_FULL);
    CHECK(LaiueWorkerPoolTakeV1(pool, cancelled, 0u, &result) == LAIUE_WORKER_CANCELLED);
    char command[] = "#1.23";
    CHECK(LaiueWorkerPoolSubmitV1(pool, command, 1u, WAIT_MS, 0u, &next) == LAIUE_WORKER_OK);
    command[0] = '?';
    CHECK(LaiueWorkerPoolCancelV1(pool, cancelled) == LAIUE_WORKER_INVALID_ARGUMENT);
    CHECK(LaiueWorkerPoolTakeV1(pool, cancelled, 0u, &result) == LAIUE_WORKER_INVALID_ARGUMENT);
    FILE *gate = Gate("wx");
    CHECK(gate != NULL && fclose(gate) == 0);
    CHECK(LaiueWorkerPoolTakeV1(pool, next, 1u, &result) == LAIUE_WORKER_OK && result.size == 1u &&
          result.bytes[0] == 2u);
    CHECK(LaiueWorkerPoolTakeV1(pool, first, 0u, &result) == LAIUE_WORKER_OK && result.size == 1u &&
          result.bytes[0] == 1u);
    CHECK(remove("laiue-worker.ready") == 0);
    CHECK(LaiueWorkerPoolTakeV1(pool, first, 0u, &result) == LAIUE_WORKER_INVALID_ARGUMENT);

    /* A handler error is a valid response and preserves the session.
     * Oversized output instead invalidates that child without replay. */
    CHECK(LaiueWorkerPoolSubmitV1(pool, "bad", 3u, WAIT_MS, 1u, &next) == LAIUE_WORKER_OK);
    CHECK(LaiueWorkerPoolTakeV1(pool, next, 1u, &result) == LAIUE_WORKER_OK && result.code == 2u &&
          result.size == 0u && result.attempts == 1u);
    CHECK(LaiueWorkerPoolSubmitV1(pool, "#", 1u, WAIT_MS, 0u, &next) == LAIUE_WORKER_OK);
    CHECK(LaiueWorkerPoolTakeV1(pool, next, 1u, &result) == LAIUE_WORKER_OK && result.size == 1u &&
          result.bytes[0] == 3u);
    CHECK(LaiueWorkerPoolSubmitV1(pool, "+", 1u, WAIT_MS, 1u, &next) == LAIUE_WORKER_OK);
    CHECK(LaiueWorkerPoolTakeV1(pool, next, 1u, &result) == LAIUE_WORKER_PROTOCOL &&
          result.size == 0u && result.attempts == 1u);
    CHECK(LaiueWorkerPoolSubmitV1(pool, "#", 1u, WAIT_MS, 0u, &next) == LAIUE_WORKER_OK);
    CHECK(LaiueWorkerPoolTakeV1(pool, next, 1u, &result) == LAIUE_WORKER_OK && result.size == 1u &&
          result.bytes[0] == 1u);

    CHECK(LaiueWorkerPoolSubmitV1(pool, command, 5u, WAIT_MS, 1u, &next) == LAIUE_WORKER_OK);
    CHECK(LaiueWorkerPoolTakeV1(pool, next, 1u, &result) == LAIUE_WORKER_OK &&
          result.attempts == 2u && !result.code && result.size == sizeof(int64_t));
    int64_t value;
    memcpy(&value, result.bytes, sizeof(value));
    CHECK(value == 123);
    CHECK(LaiueWorkerPoolSubmitV1(pool, "z", 1u, 100u, 0u, &next) == LAIUE_WORKER_OK);
    CHECK(LaiueWorkerPoolTakeV1(pool, next, 1u, &result) == LAIUE_WORKER_TIMEOUT);
    CHECK(LaiueWorkerPoolSubmitV1(pool, "#", 1u, WAIT_MS, 0u, &next) == LAIUE_WORKER_OK);
    CHECK(LaiueWorkerPoolTakeV1(pool, next, 1u, &result) == LAIUE_WORKER_OK && result.size == 1u &&
          result.bytes[0] == 1u);
    return 0;
}

static int TestParallelReplies(LaiueWorkerPool *pool)
{
    uint64_t tickets[8];
    uint8_t input[LAIUE_WORKER_CAPACITY];
    for (unsigned i = 0u; i < 8u; ++i)
    {
        memset(input, (int)i, sizeof(input));
        CHECK(LaiueWorkerPoolSubmitV1(pool, input, sizeof(input), WAIT_MS, 0u, &tickets[i]) ==
              LAIUE_WORKER_OK);
    }
    LaiueWorkerResultV1 result;
    for (unsigned i = 8u; i > 0u; --i)
    {
        memset(input, (int)(i - 1u), sizeof(input));
        CHECK(LaiueWorkerPoolTakeV1(pool, tickets[i - 1u], 1u, &result) == LAIUE_WORKER_OK &&
              result.size == sizeof(input) && memcmp(input, result.bytes, sizeof(input)) == 0);
    }
    return 0;
}

static int ExpectCounter(LaiueWorkerPool *pool, uint64_t ticket, uint32_t expected,
                         uint32_t attempts)
{
    LaiueWorkerResultV1 result;
    CHECK(LaiueWorkerPoolTakeV1(pool, ticket, 1u, &result) == LAIUE_WORKER_OK &&
          result.code == 0u && result.size == sizeof(expected) && result.attempts == attempts &&
          memcmp(result.bytes, &expected, sizeof(expected)) == 0);
    return 0;
}

static int TestIsolation(const wchar_t *path)
{
    LaiueModuleHost *owner = NULL;
    const LaiueDecimalServiceV1 *decimal = LaiueModuleOpenServiceV1(
        "numeric", LAIUE_DECIMAL_SERVICE_NAME, LAIUE_DECIMAL_SERVICE_ABI_VERSION_1,
        sizeof(*decimal), &owner, NULL);
    int64_t value;
    CHECK(decimal && decimal->tryParseI64("1.23", 4u, 2u, &value) && value == 123);
    LaiueWorkerPool *a = NULL, *b = NULL;
    CHECK(LaiueWorkerPoolCreateV1(path, 1u, 2u, &a) == LAIUE_WORKER_OK);
    CHECK(LaiueWorkerPoolCreateV1(path, 1u, 1u, &b) == LAIUE_WORKER_OK);
    uint64_t ticket, next;
    CHECK(LaiueWorkerPoolSubmitV1(b, ".", 1u, WAIT_MS, 0u, &ticket) == LAIUE_WORKER_OK);
    CHECK(!ExpectCounter(b, ticket, 1u, 1u));
    CHECK(LaiueWorkerPoolSubmitV1(a, ".", 1u, WAIT_MS, 0u, &ticket) == LAIUE_WORKER_OK);
    CHECK(!ExpectCounter(a, ticket, 1u, 1u));
    CHECK(LaiueWorkerPoolSubmitV1(a, ".", 1u, WAIT_MS, 0u, &ticket) == LAIUE_WORKER_OK);
    CHECK(!ExpectCounter(a, ticket, 2u, 1u));

    CHECK(LaiueWorkerPoolSubmitV1(a, "!", 1u, WAIT_MS, 0u, &ticket) == LAIUE_WORKER_OK);
    CHECK(LaiueWorkerPoolSubmitV1(a, ".", 1u, WAIT_MS, 0u, &next) == LAIUE_WORKER_OK);
    LaiueWorkerResultV1 result;
    CHECK(LaiueWorkerPoolTakeV1(a, ticket, 1u, &result) == LAIUE_WORKER_FAILED &&
          result.attempts == 1u && !result.size && !result.code);
    CHECK(!ExpectCounter(a, next, 1u, 1u));
    CHECK(LaiueWorkerPoolSubmitV1(b, ".", 1u, WAIT_MS, 0u, &ticket) == LAIUE_WORKER_OK);
    CHECK(!ExpectCounter(b, ticket, 2u, 1u));
    CHECK(decimal->tryParseI64("4.56", 4u, 2u, &value) && value == 456);
    CHECK(LaiueWorkerPoolSubmitV1(a, "?", 1u, WAIT_MS, 1u, &ticket) == LAIUE_WORKER_OK);
    CHECK(!ExpectCounter(a, ticket, 1u, 2u));
    LaiueWorkerPoolDestroyV1(a);
    LaiueWorkerPoolDestroyV1(b);
    LaiueModuleHostDestroy(owner);
    return 0;
}

static int WorkerPath(wchar_t *path, const wchar_t *name)
{
    CHECK(LaiueApplicationExecutableDirectory(path, LAIUE_APPLICATION_PATH_CAPACITY));
#if defined(_WIN32)
    static const wchar_t suffix[] = L".exe";
    const wchar_t separator = L'\\';
#else
    static const wchar_t suffix[] = L"";
    const wchar_t separator = L'/';
#endif
    const size_t length = wcslen(path);
    const size_t count = wcslen(name);
    CHECK(length + 1u + count + sizeof(suffix) / sizeof(*suffix) <=
          LAIUE_APPLICATION_PATH_CAPACITY);
    path[length] = separator;
    memcpy(path + length + 1u, name, count * sizeof(*name));
    memcpy(path + length + 1u + count, suffix, sizeof(suffix));
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 1)
        return LaiueWorkerServeServiceV1(argc, argv, "numeric", LAIUE_DECIMAL_SERVICE_NAME,
                                         LAIUE_DECIMAL_SERVICE_ABI_VERSION_1,
                                         sizeof(LaiueDecimalServiceV1), Parse);
    wchar_t path[LAIUE_APPLICATION_PATH_CAPACITY];
    CHECK(!WorkerPath(path, L"laiue_worker_consumer"));
    LaiueWorkerResultV1 result;
    uint8_t full[LAIUE_WORKER_CAPACITY];
    for (uint32_t i = 0u; i < sizeof(full); ++i)
        full[i] = (uint8_t)i;
    CHECK(LaiueWorkerRunV1(path, full, sizeof(full) + 1u, WAIT_MS, 0u, &result) ==
              LAIUE_WORKER_INVALID_ARGUMENT &&
          result.attempts == 0u);
    CHECK(LaiueWorkerRunV1(path, NULL, 1u, WAIT_MS, 0u, &result) == LAIUE_WORKER_INVALID_ARGUMENT);
    CHECK(LaiueWorkerRunV1(path, NULL, 0u, 0u, 0u, &result) == LAIUE_WORKER_INVALID_ARGUMENT);
    CHECK(LaiueWorkerRunV1(path, NULL, 0u, WAIT_MS, LAIUE_WORKER_MAX_RETRIES + 1u, &result) ==
          LAIUE_WORKER_INVALID_ARGUMENT);
    CHECK(LaiueWorkerRunV1(L"relative", NULL, 0u, WAIT_MS, 1u, &result) ==
              LAIUE_WORKER_LAUNCH_FAILED &&
          result.attempts == 1u);
    CHECK(LaiueWorkerRunV1(path, full, sizeof(full), WAIT_MS, 0u, &result) == LAIUE_WORKER_OK &&
          result.size == sizeof(full) && memcmp(full, result.bytes, sizeof(full)) == 0);
    CHECK(LaiueWorkerRunV1(path, NULL, 0u, WAIT_MS, 0u, &result) == LAIUE_WORKER_OK &&
          !result.size && !result.code);
    CHECK(LaiueWorkerRunV1(path, "bad", 3u, WAIT_MS, 1u, &result) == LAIUE_WORKER_OK &&
          result.code == 2u && result.size == 0u && result.attempts == 1u);
    CHECK(LaiueWorkerRunV1(path, "!", 1u, WAIT_MS, 0u, &result) == LAIUE_WORKER_FAILED &&
          result.attempts == 1u && !result.size && !result.code);
    CHECK(LaiueWorkerRunV1(path, "!", 1u, WAIT_MS, 2u, &result) == LAIUE_WORKER_FAILED &&
          result.attempts == 3u);
    CHECK(LaiueWorkerRunV1(path, "x", 1u, WAIT_MS, 1u, &result) == LAIUE_WORKER_PROTOCOL &&
          result.attempts == 1u);
    CHECK(LaiueWorkerRunV1(path, "+", 1u, WAIT_MS, 1u, &result) == LAIUE_WORKER_PROTOCOL &&
          result.attempts == 1u && !result.size);
    CHECK(LaiueWorkerRunV1(path, "z", 1u, 100u, 0u, &result) == LAIUE_WORKER_TIMEOUT);
    CHECK(LaiueWorkerRunV1(path, "?1.23", 5u, WAIT_MS, 1u, &result) == LAIUE_WORKER_OK &&
          result.attempts == 2u && !result.code && result.size == sizeof(int64_t));
    int64_t value = 0;
    memcpy(&value, result.bytes, sizeof(value));
    CHECK(value == 123);
    LaiueWorkerPool *pool = NULL;
    CHECK(LaiueWorkerPoolCreateV1(path, 0u, 2u, &pool) == LAIUE_WORKER_INVALID_ARGUMENT && !pool);
    CHECK(LaiueWorkerPoolCreateV1(path, 2u, 1u, &pool) == LAIUE_WORKER_INVALID_ARGUMENT && !pool);
    CHECK(LaiueWorkerPoolCreateV1(path, 1u, LAIUE_WORKER_MAX_CAPACITY + 1u, &pool) ==
              LAIUE_WORKER_INVALID_ARGUMENT &&
          !pool);
    CHECK(LaiueWorkerPoolCreateV1(path, 1u, 2u, &pool) == LAIUE_WORKER_OK);
    uint64_t unused;
    CHECK(LaiueWorkerPoolSubmitV1(pool, NULL, 1u, WAIT_MS, 0u, &unused) ==
          LAIUE_WORKER_INVALID_ARGUMENT);
    CHECK(LaiueWorkerPoolSubmitV1(pool, full, sizeof(full) + 1u, WAIT_MS, 0u, &unused) ==
          LAIUE_WORKER_INVALID_ARGUMENT);
    int failed = TestQueue(pool);
    LaiueWorkerPoolDestroyV1(pool);
    CHECK(!failed);
    CHECK(LaiueWorkerPoolCreateV1(path, 2u, 8u, &pool) == LAIUE_WORKER_OK);
    failed = TestParallelReplies(pool);
    LaiueWorkerPoolDestroyV1(pool);
    CHECK(!failed);
    CHECK(!WorkerPath(path, L"laiue_fault_worker2"));
    CHECK(LaiueWorkerRunV1(path, "!", 1u, WAIT_MS, 1u, &result) == LAIUE_WORKER_OK &&
          result.code == LAIUE_WORKER_SERVICE_UNAVAILABLE && !result.size && result.attempts == 1u);
    CHECK(!WorkerPath(path, L"laiue_fault_worker1"));
    return TestIsolation(path);
}
