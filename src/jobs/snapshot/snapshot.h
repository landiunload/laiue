#pragma once

#include "api.h"
#include <stdint.h>

typedef struct LaiueSnapshot LaiueSnapshot;

/* In-process latest state for one writer and one reader. Three fixed slots
 * of 1 byte to 64 MiB each, aligned to 64 bytes. NULL on failure. Stop both
 * endpoints and release all borrowed pointers before destroy (NULL is OK). */
LAIUE_SNAPSHOT_API LaiueSnapshot *LaiueSnapshotCreate(uint32_t bytes);
LAIUE_SNAPSHOT_API void LaiueSnapshotDestroy(LaiueSnapshot *snapshot);

/* Writer only. Fully initialize the borrowed slot before publishing. Begin
 * returns NULL while a write is pending, or for a NULL snapshot. Publish
 * and cancel end the borrow and return 1, or 0 without a pending write. */
LAIUE_SNAPSHOT_API void *LaiueSnapshotBeginWrite(LaiueSnapshot *snapshot);
LAIUE_SNAPSHOT_API uint32_t LaiueSnapshotPublish(LaiueSnapshot *snapshot);
LAIUE_SNAPSHOT_API uint32_t LaiueSnapshotCancel(LaiueSnapshot *snapshot);

/* Reader only. Returns NULL before the first publication. The read-only
 * result stays valid until the reader's next call, even across publications.
 * Intermediate states may be skipped. Optional updated is set to 1 only when
 * a new state was acquired, otherwise 0. No allocation or payload copy. */
LAIUE_SNAPSHOT_API const void *LaiueSnapshotRead(LaiueSnapshot *snapshot, uint32_t *updated);
