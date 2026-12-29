#include "csv/csv.h"
#include "math/byte_ranges.h"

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
    /* All special bytes are below 64. Inside quotes only NUL and a quote
     * stop the copy. Take the state decision once per run, not per byte. */
    const uint64_t quoted = UINT64_C(1) | (UINT64_C(1) << '"');
    const uint64_t plain = quoted | (UINT64_C(1) << '\r') | (UINT64_C(1) << '\n') |
                           (UINT64_C(1) << (uint8_t)delimiter);
    uint32_t used = p->used;
    uint8_t mode = p->mode;
    for (; i < size; ++i)
    {
        if (mode == CSV_CR)
        {
            mode = CSV_PLAIN;
            if (src[i] == '\n')
                continue;
        }
        if (mode != CSV_CLOSED)
        {
            if (mode == CSV_QUOTED)
            {
                while (i < size && src[i] && src[i] != '"')
                {
                    if (used == capacity)
                        return Fail(p, LAIUE_CSV_LIMIT, base + i);
                    bytes[used++] = src[i++];
                }
            }
            else
            {
                while (i < size)
                {
                    const uint8_t byte = (uint8_t)src[i];
                    if (byte < 64u && ((plain >> byte) & 1u))
                        break;
                    if (used == capacity)
                        return Fail(p, LAIUE_CSV_LIMIT, base + i);
                    bytes[used++] = (char)byte;
                    ++i;
                }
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
            mode = c == '\r' ? CSV_CR : CSV_PLAIN;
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

static bool WriteField(const LaiueCsvFieldV1 *field, char delimiter, bool first,
                       LaiueCsvWriteFn sink, void *context)
{
    const char *data = field->data;
    const uint32_t size = field->size;
    if (!size)
        return true;

    /* A leading BOM in the first field is data, not a file signature. */
    uint32_t i = 0u;
    if (!(first && size >= 3u && data[0] == bom[0] && data[1] == bom[1] && data[2] == bom[2]))
    {
        while (i < size && data[i] != delimiter && data[i] != '"' && data[i] != '\r' &&
               data[i] != '\n')
            ++i;
        if (i == size)
            return sink(context, data, size);
    }

    if (!sink(context, "\"", 1u))
        return false;
    uint32_t start = 0u;
    for (; i < size; ++i)
    {
        if (data[i] != '"')
            continue;
        /* End this span with the run of quotes and start the next span
         * with the same run. This doubles every quote without a copy. */
        const uint32_t firstQuote = i;
        while (i + 1u < size && data[i + 1u] == '"')
            ++i;
        if (!sink(context, data + start, i + 1u - start))
            return false;
        start = firstQuote;
    }
    return sink(context, data + start, size - start) && sink(context, "\"", 1u);
}

uint32_t LaiueCsvWriteRow(char delimiter, const LaiueCsvFieldV1 *fields, uint32_t count,
                          LaiueCsvWriteFn sink, void *context)
{
    if (!sink || !DelimiterValid(delimiter) || !RangeValid(fields, count, sizeof(*fields)))
        return LAIUE_CSV_INVALID;
    uint32_t decoded = 0u;
    for (uint32_t i = 0u; i < count; ++i)
    {
        const LaiueCsvFieldV1 field = fields[i];
        if (field.size && !RangeValid(field.data, field.size, 1u))
            return LAIUE_CSV_INVALID;
        if (field.size > UINT32_MAX - decoded)
            return LAIUE_CSV_LIMIT;
        decoded += field.size;
        for (uint32_t j = 0u; j < field.size; ++j)
            if (!field.data[j])
                return LAIUE_CSV_MALFORMED;
    }
    for (uint32_t i = 0u; i < count; ++i)
    {
        if ((i && !sink(context, &delimiter, 1u)) ||
            !WriteField(&fields[i], delimiter, i == 0u, sink, context))
            return LAIUE_CSV_CANCELLED;
    }
    return sink(context, "\r\n", 2u) ? LAIUE_CSV_OK : LAIUE_CSV_CANCELLED;
}
