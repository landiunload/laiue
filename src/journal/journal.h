#pragma once

#include "api.h"

#include <stdbool.h>
#include <stdint.h>

typedef struct LaiueJournal LaiueJournal;
typedef bool (*LaiueJournalVisitor)(void *context, uint64_t sequence, const void *bytes,
                                    uint32_t size);

#define LAIUE_JOURNAL_OK 0u
#define LAIUE_JOURNAL_INVALID 1u
#define LAIUE_JOURNAL_IO_ERROR 2u
#define LAIUE_JOURNAL_BUSY 3u
#define LAIUE_JOURNAL_MISSING 4u
#define LAIUE_JOURNAL_EXISTS 5u
#define LAIUE_JOURNAL_CORRUPT 6u
#define LAIUE_JOURNAL_LIMIT 7u
#define LAIUE_JOURNAL_CONFLICT 8u
#define LAIUE_JOURNAL_UNCERTAIN 9u
#define LAIUE_JOURNAL_STOPPED 10u
#define LAIUE_JOURNAL_OUT_OF_MEMORY 11u
#define LAIUE_JOURNAL_MAX_RECORD_BYTES (64u * 1024u * 1024u)

/* UTF-8 paths, local regular files in a stable directory. Single owner
 * with an exclusive writer lock until Close. Create never replaces a file.
 * Open requires an existing, complete log with at least minimumSequence
 * records. The read and write limit ranges from 1 byte to 64 MiB. */
LAIUE_JOURNAL_API uint32_t LaiueJournalCreate(const char *path, uint32_t maxRecordBytes,
                                              LaiueJournal **out);
LAIUE_JOURNAL_API uint32_t LaiueJournalOpen(const char *path, uint32_t maxRecordBytes,
                                            uint64_t minimumSequence, LaiueJournal **out);
LAIUE_JOURNAL_API void LaiueJournalClose(LaiueJournal *journal);

/* The last confirmed sequence, zero for an empty journal. After UNCERTAIN
 * only Close and recovery by Open can establish the actual durable state. */
LAIUE_JOURNAL_API uint64_t LaiueJournalSequence(const LaiueJournal *journal);
LAIUE_JOURNAL_API uint32_t LaiueJournalAppend(LaiueJournal *journal, uint64_t expectedPrevious,
                                              const void *bytes, uint32_t size);

/* Replay starts at sequence 1. The visitor borrows bytes for this call
 * only and must not close the journal. False stops with STOPPED. Publish
 * the reconstructed state only if replay succeeds completely. */
LAIUE_JOURNAL_API uint32_t LaiueJournalReplay(LaiueJournal *journal, LaiueJournalVisitor visitor,
                                              void *context);
