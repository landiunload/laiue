#pragma once

#include "api.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LAIUE_CSV_OK 0u
#define LAIUE_CSV_INVALID 1u
#define LAIUE_CSV_MALFORMED 2u
#define LAIUE_CSV_LIMIT 3u
#define LAIUE_CSV_CANCELLED 4u
#define LAIUE_CSV_BUSY 5u

/* A byte span, without a trailing NUL. The row and all spans are borrowed
 * only during the callback. Copy anything needed later. Return false to stop. */
typedef struct LaiueCsvFieldV1
{
    const char *data;
    uint32_t size;
} LaiueCsvFieldV1;

typedef bool (*LaiueCsvRowFn)(void *context, const LaiueCsvFieldV1 *fields, uint32_t count);
typedef bool (*LaiueCsvWriteFn)(void *context, const void *bytes, size_t size);

typedef struct LaiueCsvParserV1
{
    uint32_t structSize;
    uint32_t status;
    /* Bytes fed on success, otherwise the zero-based offending byte, including
     * the BOM. Cancellation points to the record terminator. EOF is input size. */
    uint64_t offset;

    /* Internal state. Keep the initialized parser and both buffers intact. */
    char *bytes;
    LaiueCsvFieldV1 *fields;
    LaiueCsvRowFn row;
    void *context;
    uint32_t byteCapacity;
    uint32_t fieldCapacity;
    uint32_t used;
    uint32_t start;
    uint32_t count;
    char delimiter;
    uint8_t mode;
    uint8_t bom;
    uint8_t reserved;
} LaiueCsvParserV1;

/* One owner. Initially zero the parser and set structSize to sizeof(*parser).
 * Init also resets an existing parser. Supply positive capacities for decoded
 * bytes and fields per record. Delimiter is comma, semicolon or tab. Parser,
 * byte storage, field storage and input must be disjoint. The caller owns all
 * storage. No allocation, no I/O. Calls on this parser from row return BUSY. */
LAIUE_CSV_API uint32_t LaiueCsvInit(LaiueCsvParserV1 *parser, char delimiter, char *bytes,
                                    uint32_t byteCapacity, LaiueCsvFieldV1 *fields,
                                    uint32_t fieldCapacity, LaiueCsvRowFn row, void *context);

/* Input is borrowed until Feed returns. NULL with zero size is valid.
 * Strip one initial UTF-8 BOM. Other bytes are not transcoded or validated
 * as UTF-8. LF, CRLF and CR end records except inside quoted fields. A quote
 * may open a field only at its start. Double an interior quote to escape it.
 * NUL and malformed quoting return MALFORMED. LIMIT, MALFORMED and CANCELLED
 * persist until Init. Previously delivered records remain delivered.
 * INVALID (bad arguments or Feed after Finish) leaves the parser unchanged. */
LAIUE_CSV_API uint32_t LaiueCsvFeed(LaiueCsvParserV1 *parser, const void *input, size_t size);

/* Emit a pending final record once. An empty line has one empty field.
 * Empty input, a BOM alone and the end after a terminator add no record. */
LAIUE_CSV_API uint32_t LaiueCsvFinish(LaiueCsvParserV1 *parser);

/* Write one CRLF-terminated row of at least one field. Use the same delimiters
 * as Init. A zero-length field may have NULL data. Invalid arguments and NUL
 * bytes (MALFORMED) are rejected before the first write, as are rows exceeding
 * UINT32_MAX decoded bytes (LIMIT). Keep all input spans unchanged until return.
 * The sink borrows each nonempty fragment only during the call. A false result
 * stops immediately with CANCELLED, possibly after partial output. No storage
 * is retained and no output is retried. */
LAIUE_CSV_API uint32_t LaiueCsvWriteRow(char delimiter, const LaiueCsvFieldV1 *fields,
                                        uint32_t count, LaiueCsvWriteFn sink, void *context);
