#pragma once

#include "api.h"
#include <stdint.h>

typedef struct LaiueChannel LaiueChannel;

/* In-process FIFO for one writer and one reader. Capacity must be a power of
 * two in [1, 2^20], with nonempty records and at most 256 MiB of payload.
 * Returns NULL on failure. Stop both endpoints before destroy (NULL is OK). */
LAIUE_CHANNEL_API LaiueChannel *LaiueChannelCreate(uint32_t capacity, uint32_t elementBytes);
LAIUE_CHANNEL_API void LaiueChannelDestroy(LaiueChannel *channel);

/* Copy up to count complete records without waiting or allocating. Return the
 * accepted prefix length (zero for invalid arguments or no progress). Retry
 * the remaining suffix as appropriate. Bytes beyond the prefix are untouched.
 * Only bytes are copied, never ownership of objects pointed to by a record. */
LAIUE_CHANNEL_API uint32_t LaiueChannelWrite(LaiueChannel *channel, const void *items,
                                             uint32_t count);
LAIUE_CHANNEL_API uint32_t LaiueChannelRead(LaiueChannel *channel, void *items, uint32_t count);
