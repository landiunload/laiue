#include "csv/csv.h"
#include "math/byte_ranges.h"

#include <string.h>

enum
{
    CSV_PLAIN,
    CSV_QUOTED,
    CSV_CLOSED,
    CSV_CR,
    CSV_FINISHED
};

static bool RangeValid(const void *p, size_t count, size_t width)
{
    return p && count && count <= (UINTPTR_MAX - (uintptr_t)p) / width;
}

static bool DelimiterValid(char delimiter)
{
    return delimiter == ',' || delimiter == ';' || delimiter == '\t';
}

uint32_t LaiueCsvInit(LaiueCsvParserV1 *p, char delimiter, char *bytes, uint32_t byteCapacity,
                      LaiueCsvFieldV1 *fields, uint32_t fieldCapacity, LaiueCsvRowFn row,
                      void *context)
{
    if (!p || p->structSize < sizeof(*p))
        return LAIUE_CSV_INVALID;
    if (p->status == LAIUE_CSV_BUSY)
        return LAIUE_CSV_BUSY;
    if (!row || !DelimiterValid(delimiter) || !RangeValid(bytes, byteCapacity, 1u) ||
        !RangeValid(fields, fieldCapacity, sizeof(*fields)))
        return LAIUE_CSV_INVALID;
    const size_t fieldBytes = fieldCapacity * sizeof(*fields);
    if (ByteRangesOverlap(p, p->structSize, bytes, byteCapacity) ||
        ByteRangesOverlap(p, p->structSize, fields, fieldBytes) ||
        ByteRangesOverlap(bytes, byteCapacity, fields, fieldBytes))
        return LAIUE_CSV_INVALID;

    *p = (LaiueCsvParserV1){
        .structSize = p->structSize,
        .bytes = bytes,
        .fields = fields,
        .row = row,
        .context = context,
        .byteCapacity = byteCapacity,
        .fieldCapacity = fieldCapacity,
        .delimiter = delimiter,
    };
    return LAIUE_CSV_OK;
}

static uint32_t Status(const LaiueCsvParserV1 *p)
{
    return p && p->structSize >= sizeof(*p) && p->row ? p->status : LAIUE_CSV_INVALID;
}

static uint32_t Fail(LaiueCsvParserV1 *p, uint32_t status, uint64_t offset)
{
    p->offset = offset;
    p->status = status;
    return status;
}

/* Hold a possible BOM outside the row buffer. Even a one-byte buffer can
 * accept it. On mismatch or EOF replay the tentative prefix as ordinary data. */
static const char bom[] = "\xef\xbb\xbf";

static uint32_t ReplayPrefix(LaiueCsvParserV1 *p)
{
    if (p->bom > p->byteCapacity)
        return Fail(p, LAIUE_CSV_LIMIT, p->byteCapacity);
    for (uint32_t i = 0u; i < p->bom; ++i)
        p->bytes[p->used++] = bom[i];
    p->bom = 0u;
    return LAIUE_CSV_OK;
}

static void StoreField(LaiueCsvParserV1 *p, uint32_t used)
{
    p->fields[p->count] = (LaiueCsvFieldV1){p->bytes + p->start, used - p->start};
    p->start = used;
    ++p->count;
}

static uint32_t Emit(LaiueCsvParserV1 *p, uint32_t used)
{
    StoreField(p, used);
    p->status = LAIUE_CSV_BUSY;
    const bool accepted = p->row(p->context, p->fields, p->count);
    p->status = accepted ? LAIUE_CSV_OK : LAIUE_CSV_CANCELLED;
    p->count = 0u;
    p->start = 0u;
    return p->status;
}

/* The three delimiters have separate bits. All three stop at a quote,
 * a line break or a zero byte, even when the input contains high bytes. */
static const uint8_t stops[256] = {
    [0] = 7u, ['"'] = 7u, ['\r'] = 7u, ['\n'] = 7u, [','] = 1u, [';'] = 2u, ['\t'] = 4u,
};

/* A subtraction can also flag an adjacent byte, so only test the whole word. */
static bool HasZeroByte(uint64_t word)
{
    return ((word - UINT64_C(0x0101010101010101)) & ~word & UINT64_C(0x8080808080808080)) != 0;
}

uint32_t LaiueCsvFeed(LaiueCsvParserV1 *p, const void *input, size_t size)
{
    const uint32_t status = Status(p);
    if (status != LAIUE_CSV_OK)
        return status;
    if (p->mode == CSV_FINISHED)
        return LAIUE_CSV_INVALID;
    if (!size)
        return LAIUE_CSV_OK;
    if (!RangeValid(input, size, 1u) || size > UINT64_MAX - p->offset ||
        ByteRangesOverlap(input, size, p, p->structSize) ||
        ByteRangesOverlap(input, size, p->bytes, p->byteCapacity) ||
        ByteRangesOverlap(input, size, p->fields, p->fieldCapacity * sizeof(*p->fields)))
        return LAIUE_CSV_INVALID;

    const char *src = input;
    const uint64_t base = p->offset;
    size_t i = 0u;
    if (!base || p->bom)
    {
        while (i < size && src[i] == bom[p->bom])
        {
            ++i;
            if (++p->bom == sizeof(bom) - 1u)
            {
                p->bom = 0u;
                break;
            }
        }
        if (i < size && p->bom && ReplayPrefix(p) != LAIUE_CSV_OK)
            return p->status;
    }

    char *bytes = p->bytes;
    const uint32_t capacity = p->byteCapacity;
    const char delimiter = p->delimiter;
    const uint8_t plain = stops[(uint8_t)delimiter];
    uint32_t used = p->used;
    uint8_t mode = p->mode;
    /* Only carry a CR across calls when it was the last input byte. */
    if (mode == CSV_CR && i < size)
    {
        mode = CSV_PLAIN;
        if (src[i] == '\n')
            ++i;
    }
    for (; i < size; ++i)
    {
        if (mode != CSV_CLOSED)
        {
            if (mode == CSV_QUOTED)
            {
                /* A whole word is safe only when both spans have room. */
                while (size - i >= 8u && capacity - used >= 8u)
                {
                    uint64_t word;
                    memcpy(&word, src + i, sizeof(word));
                    if (HasZeroByte(word) || HasZeroByte(word ^ UINT64_C(0x2222222222222222)))
                        break;
                    memcpy(bytes + used, &word, sizeof(word));
                    used += 8u;
                    i += 8u;
                }
                while (i < size && src[i] && src[i] != '"')
                {
                    if (used == capacity)
                        return Fail(p, LAIUE_CSV_LIMIT, base + i);
                    bytes[used++] = src[i++];
                }
            }
            else
            {
                do
                {
                    const uint8_t byte = (uint8_t)src[i];
                    if (stops[byte] & plain)
                        break;
                    if (used == capacity)
                        return Fail(p, LAIUE_CSV_LIMIT, base + i);
                    bytes[used++] = (char)byte;
                } while (++i < size);
            }
            if (i == size)
                break;
        }

        const char c = src[i];
        if (c == delimiter)
        {
            if (p->count + 1u == p->fieldCapacity)
                return Fail(p, LAIUE_CSV_LIMIT, base + i);
            StoreField(p, used);
            mode = CSV_PLAIN;
        }
        else if (c == '\r' || c == '\n')
        {
            p->offset = base + i;
            if (Emit(p, used) != LAIUE_CSV_OK)
                return p->status;
            used = 0u;
            mode = CSV_PLAIN;
            if (c == '\r')
            {
                if (i + 1u == size)
                    mode = CSV_CR;
                else if (src[i + 1u] == '\n')
                    ++i;
            }
        }
        else if (c == '"')
        {
            if (mode == CSV_PLAIN && used != p->start)
                return Fail(p, LAIUE_CSV_MALFORMED, base + i);
            if (mode == CSV_CLOSED)
            {
                if (used == capacity)
                    return Fail(p, LAIUE_CSV_LIMIT, base + i);
                bytes[used++] = '"';
            }
            mode = mode == CSV_QUOTED ? CSV_CLOSED : CSV_QUOTED;
        }
        else
            return Fail(p, LAIUE_CSV_MALFORMED, base + i);
    }
    p->offset = base + size;
    p->used = used;
    p->mode = mode;
    return LAIUE_CSV_OK;
}

uint32_t LaiueCsvFinish(LaiueCsvParserV1 *p)
{
    const uint32_t status = Status(p);
    if (status != LAIUE_CSV_OK || p->mode == CSV_FINISHED)
        return status;
    if (p->mode == CSV_QUOTED)
        return Fail(p, LAIUE_CSV_MALFORMED, p->offset);
    if (p->bom && ReplayPrefix(p) != LAIUE_CSV_OK)
        return p->status;
    if (p->used || p->count || p->mode == CSV_CLOSED)
        Emit(p, p->used);
    p->mode = CSV_FINISHED;
    return p->status;
}

static uint32_t ValidateRow(const LaiueCsvFieldV1 *fields, uint32_t count)
{
    uint32_t decoded = 0u;
    for (uint32_t i = 0u; i < count; ++i)
    {
        const LaiueCsvFieldV1 field = fields[i];
        if (!field.size)
            continue;
        if (!RangeValid(field.data, field.size, 1u))
            return LAIUE_CSV_INVALID;
        if (field.size > UINT32_MAX - decoded)
            return LAIUE_CSV_LIMIT;
        decoded += field.size;
        uint32_t j = 0u;
        for (; j < (field.size & 7u); ++j)
            if (!field.data[j])
                return LAIUE_CSV_MALFORMED;
        for (; j < field.size; j += 8u)
        {
            uint64_t word;
            memcpy(&word, field.data + j, sizeof(word));
            if (HasZeroByte(word))
                return LAIUE_CSV_MALFORMED;
        }
    }
    return LAIUE_CSV_OK;
}

/* Find the prefix requiring no escaping. For short fields also stage
 * these bytes as we go. A BOM at the start of a row is always data. */
static uint32_t PlainPrefix(const char *data, uint32_t size, char delimiter, bool first, char *out)
{
    if (first && size >= 3u && data[0] == bom[0] && data[1] == bom[1] && data[2] == bom[2])
        return 0u;
    const uint64_t one = UINT64_C(0x0101010101010101);
    uint32_t i = 0u;
    for (; size - i >= 8u; i += 8u)
    {
        uint64_t word;
        memcpy(&word, data + i, sizeof(word));
        if (HasZeroByte(word ^ (uint8_t)delimiter * one) || HasZeroByte(word ^ '"' * one) ||
            HasZeroByte(word ^ '\r' * one) || HasZeroByte(word ^ '\n' * one))
            break;
        if (out)
            memcpy(out + i, &word, sizeof(word));
    }
    const uint8_t plain = stops[(uint8_t)delimiter];
    for (; i < size; ++i)
    {
        const uint8_t c = (uint8_t)data[i];
        if (stops[c] & plain)
            break;
        if (out)
            out[i] = (char)c;
    }
    return i;
}

enum
{
    RowCapacity = 512,
    PayloadCapacity = RowCapacity - 4
};

/* Reserve space for two output bytes per input byte. */
static uint32_t Escape(char *out, const char *data, uint32_t size)
{
    uint32_t used = 0u;
    for (uint32_t i = 0u; i < size;)
    {
        if (size - i >= 8u)
        {
            uint64_t word;
            memcpy(&word, data + i, sizeof(word));
            const uint64_t diff = word ^ UINT64_C(0x2222222222222222);
            /* Whole words with zero or eight quotes need no per-byte branches. */
            if (!diff || !HasZeroByte(diff))
            {
                memcpy(out + used, &word, sizeof(word));
                used += 8u;
                if (!diff)
                {
                    memcpy(out + used, &word, sizeof(word));
                    used += 8u;
                }
                i += 8u;
                continue;
            }
        }
        const uint32_t end = size - i >= 8u ? i + 8u : size;
        do
        {
            const char c = data[i++];
            /* For ordinary bytes the two stores target the same position. */
            out[used] = c;
            used += c == '"';
            out[used++] = c;
        } while (i != end);
    }
    return used;
}

static bool WriteLarge(const char *data, uint32_t size, char delimiter, bool first, char *row,
                       LaiueCsvWriteFn sink, void *context)
{
    uint32_t i = PlainPrefix(data, size, delimiter, first, NULL);
    if (i == size)
        return sink(context, data, size);
    if (!sink(context, "\"", 1u))
        return false;
    /* Forward large runs without copying. For interleaved quotes, double
     * the bytes in the now empty row buffer instead of calling the sink
     * for each quote. The prefix before i contains no quotes. */
    if (i && !sink(context, data, i))
        return false;
    while (i < size)
    {
        const uint32_t start = i;
        const bool quotes = data[i] == '"';
        for (; size - i >= 8u; i += 8u)
        {
            uint64_t word;
            memcpy(&word, data + i, sizeof(word));
            word ^= UINT64_C(0x2222222222222222);
            if (quotes ? word != 0u : HasZeroByte(word))
                break;
        }
        if (i != start)
        {
            if (!sink(context, data + start, i - start) ||
                (quotes && !sink(context, data + start, i - start)))
                return false;
            continue;
        }
        uint32_t n = size - i;
        if (n > RowCapacity / 2u)
            n = RowCapacity / 2u;
        const uint32_t used = Escape(row, data + i, n);
        i += n;
        if (!sink(context, row, used))
            return false;
    }
    return sink(context, "\"", 1u);
}

uint32_t LaiueCsvWriteRow(char delimiter, const LaiueCsvFieldV1 *fields, uint32_t count,
                          LaiueCsvWriteFn sink, void *context)
{
    if (!sink || !DelimiterValid(delimiter) || !RangeValid(fields, count, sizeof(*fields)))
        return LAIUE_CSV_INVALID;

    const uint32_t status = ValidateRow(fields, count);
    if (status != LAIUE_CSV_OK)
        return status;

    /* Reserve two enclosing quotes plus CRLF beyond the doubled payload. */
    char row[RowCapacity];
    uint32_t used = 0u;
    for (uint32_t i = 0u; i < count; ++i)
    {
        /* The two bytes reserved for CRLF also leave room for a separator. */
        if (i)
            row[used++] = delimiter;
        const uint32_t size = fields[i].size;
        const char *data = fields[i].data;
        if (used > PayloadCapacity || size > (PayloadCapacity - used) / 2u)
        {
            if (used && !sink(context, row, used))
                return LAIUE_CSV_CANCELLED;
            used = 0u;
            if (size > PayloadCapacity / 2u)
            {
                if (!WriteLarge(data, size, delimiter, !i, row, sink, context))
                    return LAIUE_CSV_CANCELLED;
                continue;
            }
        }
        if (!size)
            continue;
        if (PlainPrefix(data, size, delimiter, !i, row + used) == size)
        {
            used += size;
            continue;
        }
        row[used++] = '"';
        used += Escape(row + used, data, size);
        row[used++] = '"';
    }
    row[used++] = '\r';
    row[used++] = '\n';
    return sink(context, row, used) ? LAIUE_CSV_OK : LAIUE_CSV_CANCELLED;
}
