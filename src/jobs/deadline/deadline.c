#include "deadline/deadline.h"
#include "math/byte_ranges.h"

uint32_t LaiueDeadlineInit(LaiueDeadlineQueueV1 *queue, LaiueDeadlineSlotV1 *slots,
                           uint32_t capacity)
{
    if (!queue || queue->structSize < sizeof(*queue) || !slots || !capacity ||
        capacity > LAIUE_DEADLINE_MAXIMUM_SLOTS ||
        ByteRangesOverlap(queue, queue->structSize, slots, capacity * sizeof(*slots)))
        return 0u;
    queue->slots = slots;
    queue->capacity = capacity;
    queue->count = 0u;
    for (uint32_t i = 0u; i < capacity; ++i)
        slots[i].position = UINT32_MAX;
    return 1u;
}

static bool Valid(const LaiueDeadlineQueueV1 *queue)
{
    return queue && queue->structSize >= sizeof(*queue) && queue->slots && queue->capacity &&
           queue->capacity <= LAIUE_DEADLINE_MAXIMUM_SLOTS && queue->count <= queue->capacity;
}

static bool Earlier(uint64_t aTime, uint32_t aId, uint64_t bTime, uint32_t bId)
{
    return aTime < bTime || (aTime == bTime && aId < bId);
}

/* Two indices share each slot. The heap is indexed by position, but the
 * inverse map is indexed by id. Moving a whole slot would corrupt the map. */
static void Set(LaiueDeadlineSlotV1 *slots, uint32_t position, uint32_t id, uint64_t due)
{
    slots[position].dueNanoseconds = due;
    slots[position].id = id;
    slots[id].position = position;
}

/* Insert, reschedule and erase all leave a single hole. The replacement
 * can move up or down, never both. Move each displaced event only once. */
static void Place(LaiueDeadlineQueueV1 *queue, uint32_t position, uint32_t id, uint64_t due)
{
    LaiueDeadlineSlotV1 *slots = queue->slots;
    const uint32_t start = position;
    while (position)
    {
        const uint32_t parent = (position - 1u) / 2u;
        if (!Earlier(due, id, slots[parent].dueNanoseconds, slots[parent].id))
            break;
        Set(slots, position, slots[parent].id, slots[parent].dueNanoseconds);
        position = parent;
    }
    if (position == start)
    {
        while (position < queue->count / 2u)
        {
            uint32_t child = position * 2u + 1u;
            if (child + 1u < queue->count &&
                Earlier(slots[child + 1u].dueNanoseconds, slots[child + 1u].id,
                        slots[child].dueNanoseconds, slots[child].id))
                ++child;
            if (!Earlier(slots[child].dueNanoseconds, slots[child].id, due, id))
                break;
            Set(slots, position, slots[child].id, slots[child].dueNanoseconds);
            position = child;
        }
    }
    Set(slots, position, id, due);
}

uint32_t LaiueDeadlineArm(LaiueDeadlineQueueV1 *queue, uint32_t id, uint64_t dueNanoseconds)
{
    if (!Valid(queue) || id >= queue->capacity)
        return 0u;
    uint32_t position = queue->slots[id].position;
    if (position == UINT32_MAX)
    {
        if (queue->count == queue->capacity)
            return 0u;
        position = queue->count++;
    }
    else if (position >= queue->count || queue->slots[position].id != id)
        return 0u;
    else if (queue->slots[position].dueNanoseconds == dueNanoseconds)
        return 1u;
    Place(queue, position, id, dueNanoseconds);
    return 1u;
}

static void Remove(LaiueDeadlineQueueV1 *queue, uint32_t position)
{
    LaiueDeadlineSlotV1 *slots = queue->slots;
    slots[slots[position].id].position = UINT32_MAX;
    const uint32_t last = --queue->count;
    if (position != last)
        Place(queue, position, slots[last].id, slots[last].dueNanoseconds);
}

uint32_t LaiueDeadlineCancel(LaiueDeadlineQueueV1 *queue, uint32_t id)
{
    if (!Valid(queue) || id >= queue->capacity)
        return 0u;
    const uint32_t position = queue->slots[id].position;
    if (position >= queue->count || queue->slots[position].id != id)
        return 0u;
    Remove(queue, position);
    return 1u;
}

static uint32_t ReadFirst(const LaiueDeadlineQueueV1 *queue, uint64_t limit,
                          LaiueDeadlineEventV1 *out)
{
    if (!Valid(queue) || !queue->count || queue->slots[0].dueNanoseconds > limit || !out ||
        ByteRangesOverlap(queue, queue->structSize, out, sizeof(*out)) ||
        ByteRangesOverlap(queue->slots, queue->capacity * sizeof(*queue->slots), out, sizeof(*out)))
        return 0u;
    *out = (LaiueDeadlineEventV1){
        .dueNanoseconds = queue->slots[0].dueNanoseconds,
        .id = queue->slots[0].id,
    };
    return 1u;
}

uint32_t LaiueDeadlinePeek(const LaiueDeadlineQueueV1 *queue, LaiueDeadlineEventV1 *out)
{
    return ReadFirst(queue, UINT64_MAX, out);
}

uint32_t LaiueDeadlinePopDue(LaiueDeadlineQueueV1 *queue, uint64_t now, LaiueDeadlineEventV1 *out)
{
    if (!ReadFirst(queue, now, out))
        return 0u;
    Remove(queue, 0u);
    return 1u;
}
