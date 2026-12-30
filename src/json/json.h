#pragma once

#include "api.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LAIUE_JSON_OK 0u
#define LAIUE_JSON_INVALID 1u
#define LAIUE_JSON_MALFORMED 2u
#define LAIUE_JSON_LIMIT 3u
#define LAIUE_JSON_STATE 4u
#define LAIUE_JSON_CANCELLED 5u
#define LAIUE_JSON_MAX_DEPTH 64u

/* One writer per document, owned by the caller. Set structSize before Init.
 * Init with NULL, 0 to measure. A non-NULL buffer holds at most capacity
 * bytes, with no trailing NUL. Keep the writer and buffer disjoint and
 * intact. Publish only after Finish succeeds. Failed documents may leave
 * a partial prefix. Errors stay latched until Init resets the writer. */
typedef struct LaiueJsonWriterV1
{
    uint32_t structSize;
    uint32_t status;
    /* Private state. */
    char *buffer;
    size_t capacity, used;
    uint64_t objects;
    uint32_t depth, state;
} LaiueJsonWriterV1;

/* Write one root. End closes the innermost object or array. Objects
 * alternate keys and values. Key uniqueness is up to the application.
 * Keys and strings are UTF-8 byte spans, including embedded NUL. NULL
 * is valid only for empty spans. Inputs and the written result must
 * each be disjoint from the writer and its output buffer.
 * Number accepts one complete JSON number without surrounding whitespace.
 * Finish sets written only on success. A repeated Finish is harmless.
 * Further writes return STATE without changing a finished document.
 * INVALID indicates bad arguments or overlapping spans, MALFORMED
 * rejects invalid UTF-8 or number syntax, LIMIT signals a capacity or
 * nesting limit and STATE rejects calls out of sequence. */
LAIUE_JSON_API uint32_t LaiueJsonInit(LaiueJsonWriterV1 *writer, char *buffer, size_t capacity);
LAIUE_JSON_API uint32_t LaiueJsonBeginObject(LaiueJsonWriterV1 *writer);
LAIUE_JSON_API uint32_t LaiueJsonBeginArray(LaiueJsonWriterV1 *writer);
LAIUE_JSON_API uint32_t LaiueJsonEnd(LaiueJsonWriterV1 *writer);
LAIUE_JSON_API uint32_t LaiueJsonKey(LaiueJsonWriterV1 *writer, const char *bytes, size_t size);
LAIUE_JSON_API uint32_t LaiueJsonString(LaiueJsonWriterV1 *writer, const char *bytes, size_t size);
LAIUE_JSON_API uint32_t LaiueJsonBoolean(LaiueJsonWriterV1 *writer, bool value);
LAIUE_JSON_API uint32_t LaiueJsonNullValue(LaiueJsonWriterV1 *writer);
LAIUE_JSON_API uint32_t LaiueJsonI64(LaiueJsonWriterV1 *writer, int64_t value);
LAIUE_JSON_API uint32_t LaiueJsonU64(LaiueJsonWriterV1 *writer, uint64_t value);
LAIUE_JSON_API uint32_t LaiueJsonNumber(LaiueJsonWriterV1 *writer, const char *bytes, size_t size);
LAIUE_JSON_API uint32_t LaiueJsonFinish(LaiueJsonWriterV1 *writer, size_t *written);

/* Event kinds. Paired delimiters have the same depth, with the root at 0. */
#define LAIUE_JSON_BEGIN_OBJECT 1u
#define LAIUE_JSON_END_OBJECT 2u
#define LAIUE_JSON_BEGIN_ARRAY 3u
#define LAIUE_JSON_END_ARRAY 4u
#define LAIUE_JSON_KEY 5u
#define LAIUE_JSON_STRING 6u
#define LAIUE_JSON_NUMBER 7u
#define LAIUE_JSON_TRUE 8u
#define LAIUE_JSON_FALSE 9u
#define LAIUE_JSON_NULL 10u

typedef struct LaiueJsonEventV1
{
    uint32_t kind, depth;
    /* Decoded UTF-8 for keys and strings, original token otherwise.
     * Byte spans may contain NUL and have no terminator. */
    const char *data;
    size_t size, offset;
} LaiueJsonEventV1;

typedef bool (*LaiueJsonVisitFn)(void *context, const LaiueJsonEventV1 *event);

/* Read one complete UTF-8 document with at most MAX_DEPTH containers.
 * Pass NULL for visit to validate only, without scratch. With a visitor,
 * only strings containing escapes need scratch, reused for each decoded
 * key or value. Plain strings borrow the input. All events and their data
 * are borrowed only during the call to visit. Keep the input immutable.
 * Input, scratch and offset must be pairwise disjoint. NULL spans
 * require zero length.
 * Duplicate keys are delivered in order. A false result stops the scan
 * with CANCELLED. Events before an error remain delivered. Commit only
 * after OK. Optional offset receives the token or delimiter position on
 * error, input size on success or missing input at EOF, unchanged on
 * INVALID. LIMIT signals exhausted scratch or excessive nesting. */
LAIUE_JSON_API uint32_t LaiueJsonRead(const char *data, size_t size, char *scratch, size_t capacity,
                                      LaiueJsonVisitFn visit, void *context, size_t *offset);
