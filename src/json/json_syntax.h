#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* Check one non-ASCII scalar. Restrict the second byte to exclude
 * overlong sequences, surrogates and values above U+10FFFF. */
static inline size_t Utf8Width(const uint8_t *s, size_t size)
{
    const uint8_t lead = s[0];
    if (size < 2u || (s[1] & 0xc0u) != 0x80u || lead < 0xc2)
        return 0u;
    if (lead < 0xe0)
        return 2u;
    if (size < 3u || (s[2] & 0xc0u) != 0x80u)
        return 0u;
    if (lead < 0xf0)
        return (lead == 0xe0 && s[1] < 0xa0) || (lead == 0xed && s[1] >= 0xa0) ? 0u : 3u;
    if (size < 4u || (s[3] & 0xc0u) != 0x80u || lead > 0xf4)
        return 0u;
    return (lead == 0xf0 && s[1] < 0x90) || (lead == 0xf4 && s[1] >= 0x90) ? 0u : 4u;
}

/* With high bits clear, subtracting 0x20 detects controls. XOR then
 * subtract 1 similarly detects a quote or backslash. A borrow can flag
 * an adjacent byte, but the entire word is retried in that case. */
static inline bool PlainAscii(const char *text)
{
    uint64_t word;
    memcpy(&word, text, sizeof(word));
    const uint64_t one = UINT64_C(0x0101010101010101);
    const uint64_t flags =
        word | (word - 32u * one) | ((word ^ ('"' * one)) - one) | ((word ^ ('\\' * one)) - one);
    return (flags & (128u * one)) == 0u;
}

static inline bool Digits(const char *s, size_t size, size_t *at)
{
    const size_t first = *at;
    while (*at < size && s[*at] >= '0' && s[*at] <= '9')
        ++*at;
    return *at != first;
}

/* Prefix length, or zero for a missing or incomplete number. */
static inline size_t NumberSize(const char *s, size_t size)
{
    size_t i = size && s[0] == '-' ? 1u : 0u;
    if (i < size && s[i] == '0')
        ++i;
    else if (!Digits(s, size, &i))
        return 0u;
    if (i < size && s[i] == '.')
    {
        ++i;
        if (!Digits(s, size, &i))
            return 0u;
    }
    if (i < size && (s[i] == 'e' || s[i] == 'E'))
    {
        ++i;
        if (i < size && (s[i] == '-' || s[i] == '+'))
            ++i;
        if (!Digits(s, size, &i))
            return 0u;
    }
    return i;
}
