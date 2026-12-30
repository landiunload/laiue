#include "json/json.h"
#include "json/json_syntax.h"
#include "math/byte_ranges.h"
#include "math/decimal_digits.h"
#include <string.h>

enum
{
    Empty = 1, /* At the root or just inside a new container. */
    AfterKey,
    AfterValue,
    Finished
};

static uint32_t Fail(LaiueJsonWriterV1 *w, uint32_t status)
{
    w->status = status;
    return status;
}

static uint32_t Ready(LaiueJsonWriterV1 *w)
{
    if (!w || w->structSize < sizeof(*w))
        return LAIUE_JSON_INVALID;
    if (w->status)
        return w->status;
    if (!w->state)
        return Fail(w, LAIUE_JSON_STATE);
    return w->state == Finished ? LAIUE_JSON_STATE : LAIUE_JSON_OK;
}

uint32_t LaiueJsonInit(LaiueJsonWriterV1 *w, char *buffer, size_t capacity)
{
    if (!w || w->structSize < sizeof(*w))
        return LAIUE_JSON_INVALID;
    if (capacity && (!buffer || capacity > UINTPTR_MAX - (uintptr_t)buffer ||
                     ByteRangesOverlap(w, w->structSize, buffer, capacity)))
        return Fail(w, LAIUE_JSON_INVALID);
    *w = (LaiueJsonWriterV1){.structSize = w->structSize,
                             .buffer = buffer,
                             .capacity = buffer ? capacity : SIZE_MAX,
                             .state = Empty};
    return LAIUE_JSON_OK;
}

static bool Separate(const LaiueJsonWriterV1 *w, const void *p, size_t size)
{
    return !size ||
           (p && size <= UINTPTR_MAX - (uintptr_t)p &&
            !ByteRangesOverlap(w, w->structSize, p, size) &&
            (!w->buffer || !w->capacity || !ByteRangesOverlap(w->buffer, w->capacity, p, size)));
}

static uint32_t Emit(LaiueJsonWriterV1 *w, const char *text, size_t size)
{
    if (size > w->capacity - w->used)
        return Fail(w, LAIUE_JSON_LIMIT);
    if (w->buffer && size)
        memcpy(w->buffer + w->used, text, size);
    w->used += size;
    return LAIUE_JSON_OK;
}

static uint32_t Prefix(LaiueJsonWriterV1 *w, bool key)
{
    const uint32_t status = Ready(w);
    if (status)
        return status;
    const bool wantsKey = (w->objects & 1u) && w->state != AfterKey;
    if (wantsKey != key || (!w->depth && w->state == AfterValue))
        return Fail(w, LAIUE_JSON_STATE);
    const bool comma = w->state == AfterValue;
    w->state = key ? AfterKey : AfterValue;
    return comma ? Emit(w, ",", 1u) : LAIUE_JSON_OK;
}

/* A container always occupies one value in its parent. After closing it
 * only the parent kind is needed, so a single bit suffices per level. */
static uint32_t Begin(LaiueJsonWriterV1 *w, bool object)
{
    const uint32_t status = Prefix(w, false);
    if (status)
        return status;
    if (w->depth == LAIUE_JSON_MAX_DEPTH)
        return Fail(w, LAIUE_JSON_LIMIT);
    w->objects = (w->objects << 1) | (uint64_t)object;
    ++w->depth;
    w->state = Empty;
    return Emit(w, object ? "{" : "[", 1u);
}

uint32_t LaiueJsonBeginObject(LaiueJsonWriterV1 *w)
{
    return Begin(w, true);
}

uint32_t LaiueJsonBeginArray(LaiueJsonWriterV1 *w)
{
    return Begin(w, false);
}

uint32_t LaiueJsonEnd(LaiueJsonWriterV1 *w)
{
    const uint32_t status = Ready(w);
    if (status)
        return status;
    if (!w->depth || w->state == AfterKey)
        return Fail(w, LAIUE_JSON_STATE);
    const bool object = (w->objects & 1u) != 0u;
    w->objects >>= 1;
    --w->depth;
    w->state = AfterValue;
    return Emit(w, object ? "}" : "]", 1u);
}

static uint32_t Escape(LaiueJsonWriterV1 *w, uint8_t c)
{
    static const char digits[] = "0123456789abcdef";
    static const char codes[32] = {
        ['\b'] = 'b', ['\f'] = 'f', ['\n'] = 'n', ['\r'] = 'r', ['\t'] = 't'};
    if (c < 32u && !codes[c])
    {
        const char escaped[] = {'\\', 'u', '0', '0', digits[c >> 4], digits[c & 15u]};
        return Emit(w, escaped, sizeof(escaped));
    }
    const char pair[] = {'\\', c < 32u ? codes[c] : (char)c};
    return Emit(w, pair, sizeof(pair));
}

static uint32_t Quoted(LaiueJsonWriterV1 *w, const char *text, size_t size, bool key)
{
    const uint32_t status = Prefix(w, key);
    if (status)
        return status;
    if (!Separate(w, text, size))
        return Fail(w, LAIUE_JSON_INVALID);
    if (Emit(w, "\"", 1u) || size > w->capacity - w->used)
        return Fail(w, LAIUE_JSON_LIMIT);
    size_t start = 0u, i = 0u;
    do
    {
        while (size - i >= 8u && PlainAscii(text + i))
            i += 8u;
        while (i < size)
        {
            const uint8_t c = (uint8_t)text[i];
            if (c >= 0x80u)
            {
                const size_t n = Utf8Width((const uint8_t *)text + i, size - i);
                if (!n)
                    return Fail(w, LAIUE_JSON_MALFORMED);
                i += n;
                continue;
            }
            if (c < 32u || c == '"' || c == '\\')
            {
                if ((i != start && Emit(w, text + start, i - start)) || Escape(w, c))
                    return w->status;
                ++i;
                /* Resume the word scan after a full run. Stay scalar for
                 * clusters of escapes to avoid probing the same bytes. */
                const size_t gap = i - start;
                start = i;
                if (gap > 8u)
                    break;
                continue;
            }
            ++i;
        }
    } while (i < size);
    if (start < size)
    {
        const size_t tail = size - start;
        /* The initial size check covers plain text. Escapes may have
         * expanded the prefix since then. */
        if (start && tail > w->capacity - w->used)
            return Fail(w, LAIUE_JSON_LIMIT);
        if (w->buffer)
        {
            char *out = w->buffer + w->used;
            /* Inline sub-word tails for short keys and values. */
            if (tail < 8u)
                for (size_t j = 0u; j < tail; ++j)
                    out[j] = text[start + j];
            else
                memcpy(out, text + start, tail);
        }
        w->used += tail;
    }
    return key ? Emit(w, "\":", 2u) : Emit(w, "\"", 1u);
}

uint32_t LaiueJsonKey(LaiueJsonWriterV1 *w, const char *bytes, size_t size)
{
    return Quoted(w, bytes, size, true);
}

uint32_t LaiueJsonString(LaiueJsonWriterV1 *w, const char *bytes, size_t size)
{
    return Quoted(w, bytes, size, false);
}

static uint32_t Literal(LaiueJsonWriterV1 *w, const char *text, size_t size)
{
    const uint32_t status = Prefix(w, false);
    return status ? status : Emit(w, text, size);
}

uint32_t LaiueJsonBoolean(LaiueJsonWriterV1 *w, bool value)
{
    return value ? Literal(w, "true", 4u) : Literal(w, "false", 5u);
}

uint32_t LaiueJsonNullValue(LaiueJsonWriterV1 *w)
{
    return Literal(w, "null", 4u);
}

static uint32_t Integer(LaiueJsonWriterV1 *w, uint64_t value, bool negative)
{
    char bytes[20];
    uint32_t i = PrependDecimalU64(bytes, sizeof(bytes), value);
    if (negative)
        bytes[--i] = '-';
    return Literal(w, bytes + i, sizeof(bytes) - i);
}

uint32_t LaiueJsonI64(LaiueJsonWriterV1 *w, int64_t value)
{
    return Integer(w, value < 0 ? 0u - (uint64_t)value : (uint64_t)value, value < 0);
}

uint32_t LaiueJsonU64(LaiueJsonWriterV1 *w, uint64_t value)
{
    return Integer(w, value, false);
}

uint32_t LaiueJsonNumber(LaiueJsonWriterV1 *w, const char *bytes, size_t size)
{
    const uint32_t status = Prefix(w, false);
    if (status)
        return status;
    if (!Separate(w, bytes, size))
        return Fail(w, LAIUE_JSON_INVALID);
    if (!size || NumberSize(bytes, size) != size)
        return Fail(w, LAIUE_JSON_MALFORMED);
    return Emit(w, bytes, size);
}

uint32_t LaiueJsonFinish(LaiueJsonWriterV1 *w, size_t *written)
{
    if (!w || w->structSize < sizeof(*w))
        return LAIUE_JSON_INVALID;
    if (w->status)
        return w->status;
    if (!Separate(w, written, sizeof(*written)))
        return w->state == Finished ? LAIUE_JSON_INVALID : Fail(w, LAIUE_JSON_INVALID);
    if (w->depth || (w->state != AfterValue && w->state != Finished))
        return Fail(w, LAIUE_JSON_STATE);
    *written = w->used;
    w->state = Finished;
    return LAIUE_JSON_OK;
}
