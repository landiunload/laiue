#include "ui/ui_format.h"

static void Terminate(UiTextBuilder* builder)
{
    if (builder->destination != NULL && builder->capacity > 0)
    {
        uint32_t index = builder->length < builder->capacity
            ? builder->length : builder->capacity - 1u;
        builder->destination[index] = L'\0';
    }
}

void UiTextBuilderInit(UiTextBuilder* builder,
    wchar_t* destination, uint32_t capacity)
{
    builder->destination = destination;
    builder->capacity = capacity;
    builder->length = 0;
    Terminate(builder);
}

void UiTextBuilderAppendChar(UiTextBuilder* builder, wchar_t character)
{
    if (builder->destination == NULL || builder->capacity == 0)
    {
        return;
    }
    if (builder->length + 1u < builder->capacity)
    {
        builder->destination[builder->length++] = character;
    }
    Terminate(builder);
}

void UiTextBuilderAppend(UiTextBuilder* builder, const wchar_t* text)
{
    if (text == NULL || *text == L'\0' ||
        builder->destination == NULL || builder->capacity == 0u)
    {
        return;
    }
    const uint32_t limit = builder->capacity - 1u;
    while (builder->length < limit)
    {
        builder->destination[builder->length++] = *text++;
        builder->destination[builder->length] = L'\0';
        if (*text == L'\0')
            break;
    }
}

void UiTextBuilderAppendUnsigned(UiTextBuilder* builder, uint64_t value)
{
    wchar_t reversedDigits[20];
    uint32_t digitCount = 0;
    do
    {
        reversedDigits[digitCount++] =
            (wchar_t)(L'0' + (wchar_t)(value % 10u));
        value /= 10u;
    }
    while (value != 0u && digitCount < 20u);

    while (digitCount > 0)
    {
        UiTextBuilderAppendChar(builder, reversedDigits[--digitCount]);
    }
}

void UiFormatUnsigned(wchar_t* destination, uint32_t capacity, uint64_t value)
{
    UiTextBuilder builder;
    UiTextBuilderInit(&builder, destination, capacity);
    UiTextBuilderAppendUnsigned(&builder, value);
}

void UiFormatUnsignedSuffix(wchar_t* destination, uint32_t capacity,
    uint64_t value, const wchar_t* suffix)
{
    UiTextBuilder builder;
    UiTextBuilderInit(&builder, destination, capacity);
    UiTextBuilderAppendUnsigned(&builder, value);
    UiTextBuilderAppend(&builder, suffix);
}

void UiFormatDegrees(wchar_t* destination, uint32_t capacity, int32_t value)
{
    UiTextBuilder builder;
    UiTextBuilderInit(&builder, destination, capacity);
    UiTextBuilderAppendUnsigned(&builder,
        value > 0 ? (uint32_t)value : 1u);
    UiTextBuilderAppendChar(&builder, 0x00B0);
}

void UiFormatClock(wchar_t* destination, uint32_t capacity,
    uint32_t timeMinutes)
{
    if (destination == NULL || capacity == 0u)
        return;

    // HH:MM has five characters. Terminate once and write only the prefix that fits.
    const uint32_t count = capacity > 5u ? 5u : capacity - 1u;
    destination[count] = L'\0';
    if (count == 0u)
        return;

    const uint32_t hours = (timeMinutes / 60u) % 24u;
    destination[0] = (wchar_t)(L'0' + hours / 10u);
    if (count >= 2u)
        destination[1] = (wchar_t)(L'0' + hours % 10u);
    if (count >= 3u)
        destination[2] = L':';
    if (count >= 4u)
    {
        const uint32_t minutes = timeMinutes % 60u;
        destination[3] = (wchar_t)(L'0' + minutes / 10u);
        if (count >= 5u)
            destination[4] = (wchar_t)(L'0' + minutes % 10u);
    }
}
