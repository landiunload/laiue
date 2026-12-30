#include "kv/kv_service.h"
#include "mod/module_host.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static bool Restore(const LaiueKvServiceV1 *kv, LaiueKv *store, const LaiueKvMutation saved[2])
{
    LaiueKvSlice values[2];
    for (unsigned i = 0; i < 2; ++i)
    {
        uint64_t version = 0;
        if (kv->get(store, saved[i].key, &values[i], &version) != LAIUE_JOURNAL_OK ||
            version != 1 || values[i].size != saved[i].value.size ||
            memcmp(values[i].data, saved[i].value.data, values[i].size) != 0)
            return false;
    }

    /* Values are borrowed byte spans. Print them before closing the store. */
    return printf("Restored checkpoint 1 in %.*s with score %.*s.\n", (int)values[0].size,
                  (const char *)values[0].data, (int)values[1].size,
                  (const char *)values[1].data) >= 0;
}

static int Checkpoint(const LaiueKvServiceV1 *kv, const LaiueJournalServiceV1 *journal,
                      const char *path)
{
    LaiueKv *store = NULL;
    const uint32_t status = kv->create(journal, path, &store);
    if (status == LAIUE_JOURNAL_EXISTS)
    {
        fputs("File already exists. Choose a new path.\n", stderr);
        return 2;
    }
    if (status != LAIUE_JOURNAL_OK)
    {
        fprintf(stderr, "Cannot create checkpoint (status %" PRIu32 ").\n", status);
        return 1;
    }

    const LaiueKvMutation saved[] = {
        {LAIUE_KV_INSERT, {"room", 4}, {"Atrium", 6}, 0},
        {LAIUE_KV_INSERT, {"score", 5}, {"2400", 4}, 0},
    };
    const uint32_t written = kv->commit(store, 0, saved, 2);
    if (written != LAIUE_JOURNAL_OK)
    {
        kv->close(store);
        fprintf(stderr, "Checkpoint commit returned status %" PRIu32 ".\n", written);
        return 3;
    }

    /* The score has version 1, but the writer still expects an empty store. */
    const LaiueKvMutation stale = {LAIUE_KV_UPDATE, saved[1].key, {"0", 1}, 1};
    const uint32_t conflict = kv->commit(store, 0, &stale, 1);
    kv->close(store);
    if (conflict != LAIUE_JOURNAL_CONFLICT)
    {
        fputs("Expected a version conflict.\n", stderr);
        return 3;
    }
    puts("Stale update rejected.");

    if (kv->open(journal, path, 1, &store) != LAIUE_JOURNAL_OK)
    {
        fputs("Cannot reopen checkpoint.\n", stderr);
        return 3;
    }
    const bool restored = kv->sequence(store) == 1 && Restore(kv, store, saved);
    kv->close(store);
    if (!restored)
        fputs("Checkpoint verification failed.\n", stderr);
    return restored ? 0 : 3;
}

int main(int argc, char **argv)
{
    if (argc != 2 || !argv[1][0])
    {
        fputs("Usage: checkpoint NEW_FILE\n", stderr);
        return 2;
    }

    LaiueModuleHost *logHost = NULL, *kvHost = NULL;
    LaiueModuleDiagnostic error = {0};
    const LaiueJournalServiceV1 *journal = LaiueModuleOpenServiceV1(
        "journal", LAIUE_JOURNAL_SERVICE_NAME, LAIUE_JOURNAL_SERVICE_ABI_VERSION_1,
        LAIUE_JOURNAL_SERVICE_V1_BASE_SIZE, &logHost, &error);
    if (!journal)
    {
        fprintf(stderr, "Journal unavailable. %s\n", error.message);
        return 1;
    }
    const LaiueKvServiceV1 *kv =
        LaiueModuleOpenServiceV1("kv", LAIUE_KV_SERVICE_NAME, LAIUE_KV_SERVICE_ABI_VERSION_1,
                                 LAIUE_KV_SERVICE_V1_BASE_SIZE, &kvHost, &error);
    int result = 1;
    if (kv && kv->create && kv->commit && kv->close && kv->open && kv->sequence && kv->get)
        result = Checkpoint(kv, journal, argv[1]);
    else
        fprintf(stderr, "KV unavailable. %s\n", error.message);
    if (kvHost)
        LaiueModuleHostDestroy(kvHost);
    LaiueModuleHostDestroy(logHost);
    return result;
}
