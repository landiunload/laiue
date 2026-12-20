#pragma once

#include "journal/journal_service.h"

#define LAIUE_KV_INSERT 1u
#define LAIUE_KV_UPDATE 2u
#define LAIUE_KV_DELETE 3u

#define LAIUE_KV_MAX_KEY 4096u
#define LAIUE_KV_MAX_VALUE 1048576u
#define LAIUE_KV_MAX_BATCH 256u
#define LAIUE_KV_MAX_PACKET 16777216u
#define LAIUE_KV_MAX_KEYS 65536u
#define LAIUE_KV_MAX_BYTES 67108864u

/* Operations return LAIUE_JOURNAL_* statuses. MISSING also indicates an
 * absent key in Get. Key bytes are non-empty, values may be empty. */
typedef struct LaiueKv LaiueKv;
typedef struct LaiueKvSlice
{
    const void *data;
    uint32_t size;
} LaiueKvSlice;

typedef struct LaiueKvMutation
{
    uint32_t operation;
    LaiueKvSlice key;
    LaiueKvSlice value;
    uint64_t expectedVersion;
} LaiueKvMutation;

typedef bool (*LaiueKvVisitor)(void *context, LaiueKvSlice key, LaiueKvSlice value,
                               uint64_t version);

/* Single owner. Retain the journal provider until close. Commit numbers
 * start at zero for an empty store. Open rejects rollback below minimum. */
LAIUE_KV_API uint32_t LaiueKvCreate(const LaiueJournalServiceV1 *provider, const char *path,
                                    LaiueKv **out);
LAIUE_KV_API uint32_t LaiueKvOpen(const LaiueJournalServiceV1 *provider, const char *path,
                                  uint64_t minimum, LaiueKv **out);
LAIUE_KV_API void LaiueKvClose(LaiueKv *store);
LAIUE_KV_API uint64_t LaiueKvSequence(const LaiueKv *store);

/* Read results are borrowed until the next successful commit or close.
 * An empty prefix visits all keys in unsigned lexicographic byte order. */
LAIUE_KV_API uint32_t LaiueKvGet(const LaiueKv *store, LaiueKvSlice key, LaiueKvSlice *value,
                                 uint64_t *version);
LAIUE_KV_API uint32_t LaiueKvVisit(LaiueKv *store, LaiueKvSlice prefix, LaiueKvVisitor visitor,
                                   void *context);

/* Distinct keys only. Insert requires absence and version zero. Update
 * and delete require the current nonzero key version. Delete has no value.
 * On success every changed key gets the same new commit number. */
LAIUE_KV_API uint32_t LaiueKvCommit(LaiueKv *store, uint64_t expectedCommit,
                                    const LaiueKvMutation *changes, uint32_t count);

/* On the store owner, capture exactly expectedCommit. Use copySnapshot and
 * releaseSnapshot from the same journal provider that opened the store. */
LAIUE_KV_API uint32_t LaiueKvCapture(LaiueKv *store, uint64_t expectedCommit,
                                     LaiueJournalSnapshot **out);
