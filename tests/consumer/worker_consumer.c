#include "mod/application.h"
#include "mod/module_host.h"
#include "mod/worker.h"
#include "numeric/decimal_service.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define WAIT_MS 30000u

/* Run a real provider in the child. Faults happen while its host is live. */
static uint32_t Parse(void *context, uint32_t attempt, uint8_t *bytes, uint32_t *size)
{
    (void)context;
    if (*size == 0u || *size == LAIUE_WORKER_CAPACITY)
        return 0u;
    LaiueModuleHost *host = NULL;
    const LaiueDecimalServiceV1 *decimal = LaiueModuleOpenServiceV1(
        "numeric", LAIUE_DECIMAL_SERVICE_NAME, LAIUE_DECIMAL_SERVICE_ABI_VERSION_1,
        sizeof(*decimal), &host, NULL);
    if (!decimal)
        return 1u;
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
    LaiueModuleHostDestroy(host);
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

int main(int argc, char **argv)
{
    if (argc > 1)
        return LaiueWorkerServeV1(argc, argv, Parse, NULL);
    wchar_t path[LAIUE_APPLICATION_PATH_CAPACITY];
    CHECK(LaiueApplicationExecutableDirectory(path, LAIUE_APPLICATION_PATH_CAPACITY));
#if defined(_WIN32)
    static const wchar_t suffix[] = L"\\laiue_worker_consumer.exe";
#else
    static const wchar_t suffix[] = L"/laiue_worker_consumer";
#endif
    const size_t length = wcslen(path);
    CHECK(length + sizeof(suffix) / sizeof(*suffix) <= LAIUE_APPLICATION_PATH_CAPACITY);
    memcpy(path + length, suffix, sizeof(suffix));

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
    return 0;
}
