#include "journal/journal_service.h"

static const LaiueJournalServiceV1 service = {
    .structSize = sizeof(LaiueJournalServiceV1),
    .abiVersion = LAIUE_JOURNAL_SERVICE_ABI_VERSION_1,
    .create = LaiueJournalCreate,
    .open = LaiueJournalOpen,
    .close = LaiueJournalClose,
    .sequence = LaiueJournalSequence,
    .append = LaiueJournalAppend,
    .replay = LaiueJournalReplay,
    .capture = LaiueJournalCapture,
    .copySnapshot = LaiueJournalCopySnapshot,
    .releaseSnapshot = LaiueJournalReleaseSnapshot,
};

typedef struct JournalModuleState
{
    const LaiueModuleHostV1 *host;
} JournalModuleState;

static uint32_t ModuleCreate(const LaiueModuleHostV1 *host, void **outContext)
{
    if (host == NULL || outContext == NULL || host->publishService == NULL ||
        host->unpublishService == NULL || host->allocate == NULL || host->free == NULL)
        return 0u;
    *outContext = NULL;
    JournalModuleState *state = host->allocate(host->context, sizeof(*state));
    if (state == NULL)
        return 0u;
    state->host = host;
    *outContext = state;
    return 1u;
}

static uint32_t ModuleStart(void *context)
{
    JournalModuleState *state = context;
    const LaiueModuleServiceV1 published = {
        .name = LAIUE_JOURNAL_SERVICE_NAME,
        .version = LAIUE_JOURNAL_SERVICE_ABI_VERSION_1,
        .table = &service,
        .tableSize = sizeof(service),
    };
    return state != NULL && state->host != NULL &&
                   state->host->publishService(state->host->context, &published) == LAIUE_MODULE_OK
               ? 1u
               : 0u;
}

static void ModuleStop(void *context)
{
    JournalModuleState *state = context;
    if (state != NULL && state->host != NULL)
        (void)state->host->unpublishService(state->host->context, LAIUE_JOURNAL_SERVICE_NAME);
}

static void ModuleDestroy(void *context)
{
    JournalModuleState *state = context;
    if (state == NULL)
        return;
    const LaiueModuleHostV1 *host = state->host;
    state->host = NULL;
    if (host != NULL)
        host->free(host->context, state);
}

static const char *const provides[] = {LAIUE_JOURNAL_SERVICE_NAME};

static const LaiueModuleApiV1 api = {
    .structSize = sizeof(LaiueModuleApiV1),
    .abiVersion = LAIUE_MODULE_ABI_VERSION_1,
    .descriptor =
        {
            .structSize = sizeof(LaiueModuleDescriptorV1),
            .abiVersion = LAIUE_MODULE_ABI_VERSION_1,
            .id = "laiue.journal",
            .version = "1.0.0",
            .providesServices = provides,
            .providesCount = 1u,
        },
    .create = ModuleCreate,
    .start = ModuleStart,
    .stop = ModuleStop,
    .destroy = ModuleDestroy,
};

const LaiueJournalServiceV1 *LaiueJournalGetStaticServiceV1(void)
{
    return &service;
}

const LaiueModuleApiV1 *LaiueJournalGetStaticModuleApiV1(void)
{
    return &api;
}

#if !defined(LAIUE_STATIC)
LAIUE_MODULE_EXPORT const LaiueModuleApiV1 *LAIUE_MODULE_CALL LaiueModuleGetApiV1(void)
{
    return &api;
}
#endif
