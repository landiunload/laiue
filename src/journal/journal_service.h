#pragma once

#include <stddef.h>

#include "journal/journal.h"
#include "mod/module_api.h"

#define LAIUE_JOURNAL_SERVICE_NAME "laiue.journal"
#define LAIUE_JOURNAL_SERVICE_ABI_VERSION_1 1u

typedef struct LaiueJournalServiceV1
{
    uint32_t structSize;
    uint32_t abiVersion;
    uint32_t (*create)(const char *, uint32_t, LaiueJournal **);
    uint32_t (*open)(const char *, uint32_t, uint64_t, LaiueJournal **);
    void (*close)(LaiueJournal *);
    uint64_t (*sequence)(const LaiueJournal *);
    uint32_t (*append)(LaiueJournal *, uint64_t, const void *, uint32_t);
    uint32_t (*replay)(LaiueJournal *, LaiueJournalVisitor, void *);
    /* Optional snapshot extension. Check structSize before accessing. */
    uint32_t (*capture)(LaiueJournal *, uint64_t, LaiueJournalSnapshot **);
    uint32_t (*copySnapshot)(LaiueJournalSnapshot *, const char *, LaiueJournalContinue, void *);
    void (*releaseSnapshot)(LaiueJournalSnapshot *);
} LaiueJournalServiceV1;

#define LAIUE_JOURNAL_SERVICE_V1_BASE_SIZE ((uint32_t)offsetof(LaiueJournalServiceV1, capture))

LAIUE_JOURNAL_API const LaiueModuleApiV1 *LaiueJournalGetStaticModuleApiV1(void);
LAIUE_JOURNAL_API const LaiueJournalServiceV1 *LaiueJournalGetStaticServiceV1(void);
