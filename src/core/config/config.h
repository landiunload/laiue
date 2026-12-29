#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Views borrow the input bytes. No terminator, allocation or text encoding is
 * required. Comments, headers and the meaning of keys belong to the caller. */
typedef struct LaiueConfigSliceV1
{
    const char *data;
    uint32_t size;
} LaiueConfigSliceV1;

static inline bool LaiueConfigSpace(char c)
{
    return c == ' ' || c == '\t' || c == '\r';
}

static inline LaiueConfigSliceV1 LaiueConfigTrim(LaiueConfigSliceV1 text)
{
    if (!text.data)
        text.size = 0u;
    while (text.size && LaiueConfigSpace(*text.data))
    {
        ++text.data;
        --text.size;
    }
    while (text.size && LaiueConfigSpace(text.data[text.size - 1u]))
        --text.size;
    return text;
}

/* Consume one LF-delimited line, including blank lines and a final line
 * without LF. False with rest->size != 0 means invalid input (e.g. NUL).
 * Failure never advances the cursor or replaces a previous result. */
static inline bool LaiueConfigNextLine(LaiueConfigSliceV1 *rest, LaiueConfigSliceV1 *line)
{
    if (!rest || !line || rest == line || !rest->data || !rest->size)
        return false;
    uint32_t end = 0u;
    while (end < rest->size && rest->data[end] != '\n')
    {
        if (!rest->data[end])
            return false;
        ++end;
    }
    const LaiueConfigSliceV1 raw = {rest->data, end};
    *line = LaiueConfigTrim(raw);
    if (end < rest->size)
        ++end;
    rest->data += end;
    rest->size -= end;
    return true;
}

/* Split at the first separator. Either trimmed side may be empty.
 * The input is passed by value so one output may replace it. */
static inline bool LaiueConfigSplit(LaiueConfigSliceV1 text, char separator,
                                    LaiueConfigSliceV1 *left, LaiueConfigSliceV1 *right)
{
    if (!text.data || !left || !right || left == right)
        return false;
    uint32_t i = 0u;
    while (i < text.size && text.data[i] != separator)
        ++i;
    if (i == text.size)
        return false;
    const LaiueConfigSliceV1 first = {text.data, i};
    const LaiueConfigSliceV1 second = {text.data + i + 1u, text.size - i - 1u};
    *left = LaiueConfigTrim(first);
    *right = LaiueConfigTrim(second);
    return true;
}

static inline bool LaiueConfigEquals(LaiueConfigSliceV1 text, const char *literal)
{
    if (!text.data || !literal)
        return false;
    for (uint32_t i = 0u; i < text.size; ++i)
        if (!literal[i] || text.data[i] != literal[i])
            return false;
    return literal[text.size] == '\0';
}

/* Decimal digits only. Leading zeros are allowed. */
static inline bool LaiueConfigParseU32(LaiueConfigSliceV1 text, uint32_t *out)
{
    if (!out || !text.data || !text.size)
        return false;
    uint32_t value = 0u;
    for (uint32_t i = 0u; i < text.size; ++i)
    {
        const uint32_t digit = (unsigned char)text.data[i] - (unsigned)'0';
        if (digit > 9u || value > (UINT32_MAX - digit) / 10u)
            return false;
        value = value * 10u + digit;
    }
    *out = value;
    return true;
}
