#include "mod/service.h"
#include <stdio.h>
#include <string.h>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <unistd.h>
#endif

extern const LaiueServiceSpecV1 counter, amounts;
#define CHECK(test)                                                                                \
    do                                                                                             \
    {                                                                                              \
        if (!(test))                                                                               \
        {                                                                                          \
            fprintf(stderr, "profile line %d: %s\n", __LINE__, #test);                             \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

static uint32_t Counter(LaiueService *service, uint8_t command)
{
    LaiueWorkerResultV1 p = {.size = 1u, .bytes = {command}};
    if (LaiueServiceCallV1(service, &p, 30000u) != LAIUE_WORKER_OK || p.attempts != 1u || p.code ||
        p.size != sizeof(uint32_t))
        return 0u;
    uint32_t value;
    memcpy(&value, p.bytes, sizeof(value));
    return value;
}

static int CheckAmount(LaiueService *service)
{
    LaiueWorkerResultV1 p = {.size = 4u, .bytes = "1.23"};
    const int64_t expected = 123;
    CHECK(LaiueServiceCallV1(service, &p, 30000u) == LAIUE_WORKER_OK && p.attempts == 1u &&
          !p.code && p.size == sizeof(expected) && !memcmp(p.bytes, &expected, sizeof(expected)));
    return 0;
}

int main(void)
{
    LaiueService *a = NULL, *b = NULL;
    CHECK(LaiueServiceOpenV1(&counter, &a) == LAIUE_WORKER_OK);
    CHECK(LaiueServiceOpenV1(&amounts, &b) == LAIUE_WORKER_OK);
    LaiueWorkerResultV1 p = {.size = LAIUE_WORKER_CAPACITY + 1u};
    CHECK(LaiueServiceCallV1(a, &p, 30000u) == LAIUE_WORKER_INVALID_ARGUMENT);
    p.size = 0u;
    CHECK(LaiueServiceCallV1(a, &p, 0u) == LAIUE_WORKER_INVALID_ARGUMENT);
    CHECK(LaiueServiceCallV1(a, &p, 30000u) == LAIUE_WORKER_OK && p.code == 2u && p.size == 0u);
    CHECK(!CheckAmount(b));
#if defined(_WIN32)
    const uint32_t parent = GetCurrentProcessId();
#else
    const uint32_t parent = (uint32_t)getpid();
#endif
    const uint32_t pid = Counter(a, 'p');
    CHECK(pid && Counter(a, '.') == 1u && Counter(a, '.') == 2u);
#if defined(LAIUE_ISOLATED)
    CHECK(pid != parent);
    p.size = 1u;
    p.bytes[0] = '!';
    CHECK(LaiueServiceCallV1(a, &p, 30000u) == LAIUE_WORKER_FAILED && p.attempts == 1u && !p.size &&
          !p.code);
    CHECK(!CheckAmount(b) && Counter(a, '.') == 1u);
    p.size = 1u;
    p.bytes[0] = 'h';
    CHECK(LaiueServiceCallV1(a, &p, 100u) == LAIUE_WORKER_TIMEOUT && !p.size && !p.code);
    CHECK(!CheckAmount(b) && Counter(a, '.') == 1u);
    LaiueService *missing = NULL;
    const LaiueServiceSpecV1 invalid = {.workerPath = L"../bad"};
    CHECK(LaiueServiceOpenV1(&invalid, &missing) == LAIUE_WORKER_INVALID_ARGUMENT && !missing);
    const LaiueServiceSpecV1 absent = {.workerPath = L"absent-worker"};
    CHECK(LaiueServiceOpenV1(&absent, &missing) == LAIUE_WORKER_OK);
    CHECK(LaiueServiceCallV1(missing, &p, 30000u) == LAIUE_WORKER_LAUNCH_FAILED && !p.size);
    LaiueServiceCloseV1(missing);
#else
    CHECK(pid == parent && Counter(a, '.') == 3u);
#endif
    p.size = 1u;
    p.bytes[0] = '+';
    CHECK(LaiueServiceCallV1(a, &p, 30000u) == LAIUE_WORKER_PROTOCOL && !p.size && !p.code);
    LaiueServiceCloseV1(a);
    LaiueServiceCloseV1(b);
    LaiueServiceCloseV1(NULL);
    return 0;
}
