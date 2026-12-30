#include "logic.h"
#include "mod/application.h"
#include "task/task_service.h"

#include <inttypes.h>
#include <stdio.h>

static FILE *Open(const char *path, const char *mode)
{
#ifdef _MSC_VER
    FILE *file = NULL;
    return fopen_s(&file, path, mode) == 0 ? file : NULL;
#else
    return fopen(path, mode);
#endif
}

/* The watcher publishes a decimal generation in a private working directory.
 * The marker cannot supply paths. A missing or invalid marker is ignored. */
static uint64_t RequestedBuild(uint64_t previous)
{
    FILE *file = Open("generation.txt", "rb");
    if (!file)
        return previous;
    uint64_t value = 0u;
    int ch = fgetc(file);
    uint32_t digits = 0u;
    while (ch >= '0' && ch <= '9' && digits < 20u)
    {
        const uint32_t digit = (uint32_t)(ch - '0');
        if (value > (UINT64_MAX - digit) / 10u)
            break;
        value = value * 10u + digit;
        ++digits;
        ch = fgetc(file);
    }
    const int valid = digits && ch == '\n' && fgetc(file) == EOF && !ferror(file);
    fclose(file);
    return valid ? value : previous;
}

typedef struct Update
{
    LaiueLiveModuleV1 pending;
    LaiueModuleDiagnostic diagnostic;
    uint64_t requested, acknowledge;
    double loadUs;
} Update;

/* Only the worker accesses this slot between submit and take. It never
 * touches the running service, the simulation state or application leases. */
static uint32_t Poll(void *context)
{
    static const LaiueLiveSpecV1 spec = {"sample.logic", "sample.logic", 1u, sizeof(DemoLogic)};
    Update *update = context;
    if (update->acknowledge)
    {
        FILE *ack = Open("processed.txt", "wb");
        if (ack)
        {
            fprintf(ack, "%" PRIu64 " %" PRIu64 "\n", update->requested, update->acknowledge);
            fclose(ack);
            update->acknowledge = 0u;
        }
    }
    const uint64_t requested = RequestedBuild(update->requested);
    if (!requested || requested <= update->requested)
    {
        if (!requested)
            update->requested = 0u;
        return LAIUE_MODULE_OK;
    }
    update->requested = requested;
    char name[32];
    snprintf(name, sizeof(name), "edit_%" PRIu64, requested);
    const double start = LaiueApplicationMonotonicSeconds();
    const LaiueModuleStatus status =
        LaiueLivePrepareV1(&update->pending, &spec, NULL, name, requested, &update->diagnostic);
    update->loadUs = (LaiueApplicationMonotonicSeconds() - start) * 1e6;
    return status;
}

static void Apply(LaiueLiveModuleV1 *active, const DemoState *state, Update *update,
                  LaiueModuleStatus status, double start)
{
    if (status == LAIUE_MODULE_OK && !update->pending.owner)
        return;
    const double ready = LaiueApplicationMonotonicSeconds();
    if (status == LAIUE_MODULE_OK)
    {
        const DemoLogic *logic = update->pending.service;
        status = logic->tick
                     ? LaiueLiveCommitV1(active, &update->pending, 1u, state, sizeof(*state))
                     : LAIUE_MODULE_SERVICE_INVALID;
    }
    const double end = LaiueApplicationMonotonicSeconds();
    update->acknowledge = active->generation;
    if (status != LAIUE_MODULE_OK)
    {
        (void)LaiueLiveCloseV1(&update->pending);
        fprintf(stderr, "Rejected %" PRIu64 " (%s) %s\n", update->requested,
                LaiueModuleStatusString(status), update->diagnostic.message);
        return;
    }
    printf("active=%" PRIu64 " ticks=%" PRIu64 " position=%" PRId64
           " load_us=%.1f commit_us=%.1f main_us=%.1f\n",
           active->generation, state->ticks, state->position, update->loadUs, (end - ready) * 1e6,
           (end - start) * 1e6);
    fflush(stdout);
}

int main(void)
{
    if (!LaiueApplicationInstallTerminationHandler())
        return 1;
    LaiueModuleHost *jobs = NULL;
    const LaiueTaskQueueServiceV1 *tasks = LaiueModuleOpenServiceV1(
        "task", LAIUE_TASK_QUEUE_SERVICE_NAME, LAIUE_TASK_QUEUE_SERVICE_ABI_VERSION_1,
        LAIUE_TASK_QUEUE_SERVICE_V1_BASE_SIZE, &jobs, NULL);
    LaiueTaskQueue *queue = tasks ? tasks->create(1u, 1u) : NULL;
    LaiueLiveModuleV1 active = {0};
    Update update = {0};
    DemoState state = {0};
    uint64_t ticket = 0u;
    /* Load the first build before ticking. With no task provider, check
     * subsequent edits synchronously at the same safe points. */
    const double start = LaiueApplicationMonotonicSeconds();
    const uint32_t initial = Poll(&update);
    Apply(&active, &state, &update, initial, start);
    int failed = !active.owner;
    for (uint64_t frame = 0u; !failed && !LaiueApplicationTerminationRequested(); ++frame)
    {
        if (ticket)
        {
            const double begin = LaiueApplicationMonotonicSeconds();
            uint32_t result;
            const uint32_t status = tasks->take(queue, ticket, &result);
            if (status == LAIUE_TASK_QUEUE_OK)
            {
                ticket = 0u;
                Apply(&active, &state, &update, result, begin);
                if (!update.requested)
                    break;
            }
            else if (status != LAIUE_TASK_QUEUE_PENDING)
            {
                failed = 1;
                break;
            }
        }
        /* A broken edit can stall ticks. Poll by host frame, independently. */
        if (!ticket && frame % 5u == 0u &&
            (!queue || tasks->submit(queue, Poll, &update, &ticket) != LAIUE_TASK_QUEUE_OK))
        {
            const double begin = LaiueApplicationMonotonicSeconds();
            const uint32_t result = Poll(&update);
            Apply(&active, &state, &update, result, begin);
            if (!update.requested)
                break;
        }
        const DemoLogic *logic = active.service;
        logic->tick(&state);
        if (frame % 50u == 49u)
        {
            printf("running=%" PRIu64 " ticks=%" PRIu64 " position=%" PRId64 "\n",
                   active.generation, state.ticks, state.position);
            fflush(stdout);
        }
        LaiueApplicationSleepMilliseconds(10u);
    }
    if (queue)
        tasks->destroy(queue);
    if (jobs)
        LaiueModuleHostDestroy(jobs);
    LaiueApplicationRemoveTerminationHandler();
    if (LaiueLiveCloseV1(&update.pending) != LAIUE_MODULE_OK)
        failed = 1;
    return LaiueLiveCloseV1(&active) == LAIUE_MODULE_OK && !failed ? 0 : 1;
}
