#include "json/json.h"
#include "json/json_syntax.h"
#include "math/byte_ranges.h"

static bool Space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static uint32_t HexUnit(const char *s)
{
    uint32_t value = 0u;
    for (size_t i = 0; i < 4u; ++i)
    {
        const uint32_t digit = (uint8_t)s[i];
        const uint32_t letter = digit | 32u;
        if (digit >= '0' && digit <= '9')
            value = value * 16u + (digit - '0');
        else if (letter >= 'a' && letter <= 'f')
            value = value * 16u + (letter - 'a' + 10u);
        else
            return UINT32_MAX;
    }
    return value;
}

/* Start just after the backslash. Decode one scalar, including both
 * halves of an escaped surrogate pair. Zero bytes means invalid input. */
static size_t Unescape(const char *s, size_t size, size_t *at, char out[4])
{
    if (*at == size)
        return 0u;
    const uint8_t c = (uint8_t)s[(*at)++];
    if (c != 'u')
    {
        static const char codes['t' + 1] = {['"'] = '"',  ['\\'] = '\\', ['/'] = '/',
                                            ['b'] = '\b', ['f'] = '\f',  ['n'] = '\n',
                                            ['r'] = '\r', ['t'] = '\t'};
        if (c >= sizeof(codes) || !codes[c])
            return 0u;
        out[0] = codes[c];
        return 1u;
    }
    if (size - *at < 4u)
        return 0u;
    uint32_t value = HexUnit(s + *at);
    *at += 4u;
    if (value == UINT32_MAX || (value >= 0xdc00u && value <= 0xdfffu))
        return 0u;
    if (value >= 0xd800u && value <= 0xdbffu)
    {
        if (size - *at < 6u || s[*at] != '\\' || s[*at + 1u] != 'u')
            return 0u;
        const uint32_t low = HexUnit(s + *at + 2u);
        if (low < 0xdc00u || low > 0xdfffu)
            return 0u;
        value = 0x10000u + ((value - 0xd800u) << 10) + (low - 0xdc00u);
        *at += 6u;
    }
    if (value < 0x80u)
    {
        out[0] = (char)value;
        return 1u;
    }
    const size_t width = value < 0x800u ? 2u : value < 0x10000u ? 3u : 4u;
    for (size_t i = width - 1u; i; --i)
    {
        out[i] = (char)(0x80u | (value & 63u));
        value >>= 6;
    }
    out[0] = (char)((width == 2u ? 0xc0u : width == 3u ? 0xe0u : 0xf0u) | value);
    return width;
}

/* Keep ordinary strings in place. Copy a run only on seeing an escape
 * or the final quote of a string that needed decoding. */
static uint32_t ReadString(LaiueJsonEventV1 *event, size_t size, size_t *at, char *scratch,
                           size_t capacity, bool decode)
{
    const char *s = event->data;
    size_t i = 1u, start = 1u, used = 0u, plain = 1u;
    while (i < size)
    {
        const uint8_t c = (uint8_t)s[i];
        if (c < 32u)
            return LAIUE_JSON_MALFORMED;
        if (c >= 128u)
        {
            const size_t n = Utf8Width((const uint8_t *)s + i, size - i);
            if (!n)
                return LAIUE_JSON_MALFORMED;
            i += n;
            plain = i;
            continue;
        }
        if (c != '"' && c != '\\')
        {
            ++i;
            /* Probe whole words only after an ASCII run. Short keys and
             * clusters of escapes or Unicode stay on the byte path. */
            if (i - plain == 8u)
                while (size - i >= 8u && PlainAscii(s + i))
                    i += 8u;
            continue;
        }
        if (decode && (used || c == '\\'))
        {
            const size_t length = i - start;
            if (length > capacity - used)
                return LAIUE_JSON_LIMIT;
            if (length)
                memcpy(scratch + used, s + start, length);
            used += length;
        }
        if (c == '"')
        {
            event->data = used ? scratch : s + 1u;
            event->size = used ? used : i - 1u;
            *at = event->offset + i + 1u;
            return LAIUE_JSON_OK;
        }
        ++i;
        char bytes[4];
        const size_t n = Unescape(s, size, &i, bytes);
        if (!n)
            return LAIUE_JSON_MALFORMED;
        if (decode)
        {
            if (n > capacity - used)
                return LAIUE_JSON_LIMIT;
            if (n == 1u)
                scratch[used] = bytes[0];
            else
                memcpy(scratch + used, bytes, n);
            used += n;
        }
        plain = start = i;
    }
    return LAIUE_JSON_MALFORMED;
}

static bool Scalar(LaiueJsonEventV1 *event, size_t size)
{
    const char *s = event->data;
    switch (*s)
    {
    case 't':
        event->kind = LAIUE_JSON_TRUE;
        event->size = 4u;
        return size >= 4u && !memcmp(s, "true", 4u);
    case 'f':
        event->kind = LAIUE_JSON_FALSE;
        event->size = 5u;
        return size >= 5u && !memcmp(s, "false", 5u);
    case 'n':
        event->kind = LAIUE_JSON_NULL;
        event->size = 4u;
        return size >= 4u && !memcmp(s, "null", 4u);
    default:
        event->kind = LAIUE_JSON_NUMBER;
        event->size = NumberSize(s, size);
        return event->size != 0u;
    }
}

uint32_t LaiueJsonRead(const char *data, size_t size, char *scratch, size_t capacity,
                       LaiueJsonVisitFn visit, void *context, size_t *offset)
{
    if ((size && (!data || size > UINTPTR_MAX - (uintptr_t)data)) ||
        (capacity && (!scratch || capacity > UINTPTR_MAX - (uintptr_t)scratch)) ||
        (size && capacity && ByteRangesOverlap(data, size, scratch, capacity)) ||
        (offset && (sizeof(*offset) > UINTPTR_MAX - (uintptr_t)offset ||
                    (size && ByteRangesOverlap(data, size, offset, sizeof(*offset))) ||
                    (capacity && ByteRangesOverlap(scratch, capacity, offset, sizeof(*offset))))))
        return LAIUE_JSON_INVALID;

    /* Only the innermost container can be waiting for a value or a
     * separator. Popping always completes one value in its parent. */
    enum
    {
        First,
        AfterKey,
        AfterValue
    } state = First;
    uint64_t objects = 0u;
    uint32_t depth = 0u;
    size_t i = 0u;
    for (;;)
    {
        while (i < size && Space(data[i]))
            ++i;
        if (offset)
            *offset = i;
        if (i == size)
            return !depth && state == AfterValue ? LAIUE_JSON_OK : LAIUE_JSON_MALFORMED;
        const bool object = (objects & 1u) != 0u;
        const bool closing = data[i] == (object ? '}' : ']') && state != AfterKey && depth;
        if (!closing && state != First)
        {
            if (!depth || data[i] != (state == AfterKey ? ':' : ','))
                return LAIUE_JSON_MALFORMED;
            ++i;
            while (i < size && Space(data[i]))
                ++i;
            if (offset)
                *offset = i;
            if (i == size)
                return LAIUE_JSON_MALFORMED;
        }

        const char c = data[i];
        const bool key = object && state != AfterKey;
        LaiueJsonEventV1 event = {.depth = depth, .data = data + i, .size = 1u, .offset = i};
        state = AfterValue;
        if (closing)
        {
            event.kind = object ? LAIUE_JSON_END_OBJECT : LAIUE_JSON_END_ARRAY;
            event.depth = --depth;
            objects >>= 1;
            ++i;
        }
        else if (c == '"')
        {
            event.kind = key ? LAIUE_JSON_KEY : LAIUE_JSON_STRING;
            const uint32_t status =
                ReadString(&event, size - i, &i, scratch, capacity, visit != NULL);
            if (status)
                return status;
            if (key)
                state = AfterKey;
        }
        else if (key)
            return LAIUE_JSON_MALFORMED;
        else if (c == '{' || c == '[')
        {
            if (depth == LAIUE_JSON_MAX_DEPTH)
                return LAIUE_JSON_LIMIT;
            event.kind = c == '{' ? LAIUE_JSON_BEGIN_OBJECT : LAIUE_JSON_BEGIN_ARRAY;
            objects = (objects << 1) | (uint64_t)(c == '{');
            ++depth;
            state = First;
            ++i;
        }
        else
        {
            if (!Scalar(&event, size - i))
                return LAIUE_JSON_MALFORMED;
            i += event.size;
            if (i < size && !Space(data[i]) && data[i] != ',' && data[i] != ']' && data[i] != '}')
                return LAIUE_JSON_MALFORMED;
        }
        if (visit && !visit(context, &event))
            return LAIUE_JSON_CANCELLED;
    }
}
