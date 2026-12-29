#pragma once

#include "api.h"
#include <stdint.h>

#define LAIUE_DEADLINE_MAXIMUM_SLOTS 65536u

/* A queue has a single owner. Supply capacity slots and leave both the
 * queue and the borrowed storage intact until reinitialization or last use.
 * Slot fields are internal. No clock, allocation, callback or thread. */
typedef struct LaiueDeadlineSlotV1
{
    uint64_t dueNanoseconds;
    uint32_t id;
    uint32_t position;
} LaiueDeadlineSlotV1;

typedef struct LaiueDeadlineQueueV1
{
    uint32_t structSize;
    uint32_t capacity;
    uint32_t count;
    LaiueDeadlineSlotV1 *slots;
} LaiueDeadlineQueueV1;

typedef struct LaiueDeadlineEventV1
{
    uint64_t dueNanoseconds;
    uint32_t id;
    uint32_t reserved;
} LaiueDeadlineEventV1;

/* All calls return 1 on success. A zero result leaves the queue and outputs
 * unchanged. Set queue->structSize before init. Capacity is 1..65536.
 * Init also clears all pending deadlines. Storage areas must be disjoint. */
LAIUE_DEADLINE_API uint32_t LaiueDeadlineInit(LaiueDeadlineQueueV1 *queue,
                                              LaiueDeadlineSlotV1 *slots, uint32_t capacity);
/* Each caller-assigned id in [0, capacity) has at most one deadline.
 * Arm replaces its previous time, even at capacity. Cancel returns zero
 * for inactive ids. Both operations take O(log capacity) worst case. */
LAIUE_DEADLINE_API uint32_t LaiueDeadlineArm(LaiueDeadlineQueueV1 *queue, uint32_t id,
                                             uint64_t dueNanoseconds);
LAIUE_DEADLINE_API uint32_t LaiueDeadlineCancel(LaiueDeadlineQueueV1 *queue, uint32_t id);
/* The earliest time wins, then the lowest id. Peek is O(1). PopDue removes
 * one event at or before now, in O(log capacity). Use one nonwrapping
 * nanosecond time base for both calls to Arm and PopDue. */
LAIUE_DEADLINE_API uint32_t LaiueDeadlinePeek(const LaiueDeadlineQueueV1 *queue,
                                              LaiueDeadlineEventV1 *out);
LAIUE_DEADLINE_API uint32_t LaiueDeadlinePopDue(LaiueDeadlineQueueV1 *queue, uint64_t now,
                                                LaiueDeadlineEventV1 *out);
