// Регрессионный тест UI-путей.
//
// Проверяет без тайминга:
//   * UiFontFindGlyph — точное соответствие "кодпоинт -> глиф" для всего
//     запечённого набора, строгий порядок, отказ для отсутствующих
//     кодпоинтов (быстрый O(1)-индекс и запасной поиск дают тот же ответ);
//   * UiFontMeasure/UiTextWidth — совпадение с суммой авансов;
//   * UiTextBuilder/UiFormat* — терминация, усечение по ёмкости, границы
//     значений (0, UINT64_MAX, часы, градусы);
//   * UiText/UiTextCentered/UiRect/UiImage/клип — точная геометрия квадов,
//     порядок, флаги, отсечение.
//
// Тест не измеряет время и не зависит от производительности.

#include "ui/ui.h"
#include "ui/ui_font_internal.h"
#include "ui/ui_format.h"
#include "render/ui_quad.h"

#include "platform/system.h"

#include "test_runtime.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static uint32_t gFailures = 0u;
static uint32_t gChecks = 0u;

static void WriteText(const char* text)
{
    LaiueTestRuntimeWrite(text);
}

static void WriteUnsigned(uint64_t value)
{
    char digits[21];
    uint32_t length = 0u;
    if (value == 0u)
    {
        digits[length++] = '0';
    }
    while (value != 0u)
    {
        digits[length++] = (char)('0' + (value % 10u));
        value /= 10u;
    }
    char text[22];
    for (uint32_t index = 0u; index < length; ++index)
    {
        text[index] = digits[length - index - 1u];
    }
    text[length] = '\0';
    WriteText(text);
}

static void Fail(const char* message, uint32_t line)
{
    ++gFailures;
    WriteText("FAIL line=");
    WriteUnsigned(line);
    WriteText(" ");
    WriteText(message);
    WriteText("\n");
}

#define CHECK(condition, message) \
    do { ++gChecks; if (!(condition)) { Fail(message, __LINE__); } } while (0)

static bool WideEqual(const wchar_t* left, const wchar_t* right)
{
    while (*left != L'\0' && *right != L'\0')
    {
        if (*left != *right)
        {
            return false;
        }
        ++left;
        ++right;
    }
    return *left == *right;
}

static bool FloatEqual(float left, float right)
{
    float difference = left - right;
    if (difference < 0.0f)
    {
        difference = -difference;
    }
    return difference <= 0.0f;
}

static void TestFontLookup(const UiContext* ui)
{
    const UiFont* font = &ui->font;
    CHECK(font->glyphCount == 164u, "glyph count is 164");
    CHECK(font->glyphs != NULL, "glyph array allocated");

    // Строгий возрастающий порядок без дублей.
    bool sorted = true;
    for (uint32_t index = 1u; index < font->glyphCount; ++index)
    {
        if (font->glyphs[index - 1u].codepoint >= font->glyphs[index].codepoint)
        {
            sorted = false;
        }
    }
    CHECK(sorted, "glyphs sorted and unique");

    // Каждый запечённый кодпоинт находится ровно по своему индексу.
    bool allFound = true;
    for (uint32_t index = 0u; index < font->glyphCount; ++index)
    {
        const UiGlyph* found =
            UiFontFindGlyph(font, font->glyphs[index].codepoint);
        if (found != &font->glyphs[index])
        {
            allFound = false;
        }
    }
    CHECK(allFound, "every glyph found by codepoint");

    // Документированные диапазоны: выборка известных точек.
    const uint16_t present[] = {0x0020u, 0x0041u, 0x007Au, 0x00B0u, 0x00D7u,
                                0x0401u, 0x0410u, 0x044Fu, 0x0451u, 0x2014u};
    for (uint32_t index = 0u; index < sizeof(present) / sizeof(present[0]); ++index)
    {
        CHECK(UiFontFindGlyph(font, present[index]) != NULL,
            "documented codepoint present");
    }

    // Точки вне запечённых диапазонов отсутствуют.
    const uint16_t absent[] = {
        0x001Fu, 0x007Fu, 0x0100u, 0x0400u, 0x0402u, 0x040Fu,
        0x0450u, 0x0452u, 0x4E00u, 0xFFFFu
    };
    bool noneFound = true;
    for (uint32_t index = 0u; index < 10u; ++index)
    {
        if (UiFontFindGlyph(font, absent[index]) != NULL)
        {
            noneFound = false;
        }
    }
    CHECK(noneFound, "absent codepoints return NULL");
}

// Дифференциальная проверка ускоренного пути поиска глифа, которым теперь
// пользуются UiText/UiFontMeasure: для каждого 16-битного кодпоинта
// UiFontLookupGlyph(layout=true) обязан вернуть тот же глиф, что и
// независимый линейный поиск по массиву. Проверка ловит ошибку в вычислении
// индекса фиксированной раскладки (сдвиг диапазона, неверная база).
static void TestFontLookupLayout(const UiContext *ui)
{
    const UiFont *font = &ui->font;
    bool identical = true;
    for (uint32_t codepoint = 0u; codepoint <= 0xFFFFu; ++codepoint)
    {
        const UiGlyph *expected = NULL;
        for (uint32_t index = 0u; index < font->glyphCount; ++index)
        {
            if (font->glyphs[index].codepoint == (uint16_t)codepoint)
            {
                expected = &font->glyphs[index];
                break;
            }
        }
        const UiGlyph *fast = UiFontLookupGlyph(font, (uint16_t)codepoint, true);
        if (fast != expected)
        {
            identical = false;
        }
    }
    CHECK(identical, "layout fast path matches linear scan for all codepoints");

    // У пользовательского шрифта могут совпасть count и крайние точки, но
    // один внутренний кодпоинт может быть другим. Индексный путь должен
    // проверить сам элемент и перейти к бинарному поиску.
    UiGlyph *customGlyphs =
        PlatformAllocate((size_t)font->glyphCount * sizeof(*customGlyphs), false);
    CHECK(customGlyphs != NULL, "custom font test allocation succeeds");
    if (customGlyphs != NULL)
    {
        for (uint32_t index = 0u; index < font->glyphCount; ++index)
        {
            customGlyphs[index] = font->glyphs[index];
        }
        customGlyphs[UI_GLYPH_INDEX_DEGREE].codepoint = 0x00AFu;
        UiFont customFont = *font;
        customFont.glyphs = customGlyphs;
        CHECK(UiFontLookupGlyph(&customFont, 0x00AFu, true) == &customGlyphs[UI_GLYPH_INDEX_DEGREE],
              "shape-compatible custom font finds a nonstandard interior glyph");
        CHECK(UiFontLookupGlyph(&customFont, 0x00B0u, true) == NULL,
              "shape-compatible custom font does not invent a replaced glyph");
        PlatformFree(customGlyphs);
    }

    UiFont emptyFont = {0};
    CHECK(!UiFontHasBakedGlyphShape(&emptyFont), "empty font is not treated as baked layout");
    CHECK(UiFontLookupGlyph(&emptyFont, 0x0041u, true) == NULL, "empty font lookup returns NULL");
    CHECK(!UiFontHasBakedGlyphShape(NULL), "NULL font is not treated as baked layout");
}

static void TestMeasure(const UiContext* ui)
{
    const wchar_t *text = L"ABC abc 0123 °Ёё\x00D7\x2014";
    float expected = 0.0f;
    for (const wchar_t* character = text; *character != L'\0'; ++character)
    {
        const UiGlyph* glyph = UiFontFindGlyph(&ui->font, (uint16_t)*character);
        if (glyph != NULL)
        {
            expected += glyph->advance;
        }
    }
    CHECK(UiFontMeasure(&ui->font, text) == expected, "measure equals advance sum");
    CHECK(UiTextWidth(ui, text) == expected, "UiTextWidth equals UiFontMeasure");
    CHECK(UiFontMeasure(&ui->font, L"") == 0.0f, "empty measure is zero");

    // Отсутствующие кодпоинты не добавляют ширины.
    CHECK(UiFontMeasure(&ui->font, L"\x4E00\xFFFF") == 0.0f,
        "unsupported codepoints add no width");
}

static void TestBuilderAndFormat(void)
{
    wchar_t buffer[32];
    UiTextBuilder builder;

    UiTextBuilderInit(&builder, buffer, 4u);
    UiTextBuilderAppend(&builder, L"abcdef");
    CHECK(builder.length == 3u, "append truncates to capacity-1");
    CHECK(WideEqual(buffer, L"abc"), "append terminates at capacity");

    UiTextBuilderInit(&builder, buffer, 4u);
    UiTextBuilderAppendUnsigned(&builder, 12345u);
    CHECK(WideEqual(buffer, L"123"), "unsigned truncates to capacity-1");

    UiTextBuilderInit(&builder, buffer, 32u);
    UiTextBuilderAppendUnsigned(&builder, UINT64_MAX);
    CHECK(WideEqual(buffer, L"18446744073709551615"),
        "UINT64_MAX formats fully");
    CHECK(builder.length == 20u, "UINT64_MAX length is 20");

    UiTextBuilderInit(&builder, buffer, 32u);
    UiTextBuilderAppendUnsigned(&builder, 0u);
    CHECK(WideEqual(buffer, L"0"), "zero formats as 0");

    // Ёмкость 0 и NULL-приёмник не пишут и не падают.
    UiTextBuilderInit(&builder, buffer, 0u);
    UiTextBuilderAppend(&builder, L"ignored");
    UiTextBuilderAppendUnsigned(&builder, 7u);
    CHECK(builder.length == 0u, "zero capacity keeps length zero");
    UiTextBuilderInit(&builder, NULL, 0u);
    UiTextBuilderAppend(&builder, L"ignored");
    UiTextBuilderAppendUnsigned(&builder, 7u);
    CHECK(builder.length == 0u && builder.destination == NULL,
        "NULL destination is a no-op");

    UiFormatUnsigned(buffer, 32u, 0u);
    CHECK(WideEqual(buffer, L"0"), "UiFormatUnsigned zero");
    UiFormatUnsignedSuffix(buffer, 32u, 1234u, L" ms");
    CHECK(WideEqual(buffer, L"1234 ms"), "UiFormatUnsignedSuffix");
    UiFormatDegrees(buffer, 32u, 45);
    CHECK(WideEqual(buffer, L"45\x00B0"), "UiFormatDegrees positive");
    UiFormatDegrees(buffer, 32u, 0);
    CHECK(WideEqual(buffer, L"1\x00B0"), "UiFormatDegrees clamps to 1");
    UiFormatClock(buffer, 32u, 0u);
    CHECK(WideEqual(buffer, L"00:00"), "UiFormatClock zero");
    UiFormatClock(buffer, 32u, 90u);
    CHECK(WideEqual(buffer, L"01:30"), "UiFormatClock 01:30");
    UiFormatClock(buffer, 32u, 1515u);
    CHECK(WideEqual(buffer, L"01:15"), "UiFormatClock wraps hours");
    UiFormatUnsignedSuffix(buffer, 32u, 9u, NULL);
    CHECK(WideEqual(buffer, L"9"), "NULL suffix appends nothing");
}

static bool ClockCaseMatches(uint32_t time, uint32_t capacity, const wchar_t expected[6])
{
    wchar_t buffer[10];
    for (uint32_t i = 0u; i < 10u; ++i)
        buffer[i] = (wchar_t)0x7777;
    UiFormatClock(buffer, capacity, time);
    uint32_t length = capacity > 0u ? capacity - 1u : 0u;
    if (length > 5u) length = 5u;
    for (uint32_t i = 0u; i < 10u; ++i)
    {
        const wchar_t value = capacity == 0u ? (wchar_t)0x7777 :
            i < length ? expected[i] : i == length ? L'\0' : (wchar_t)0x7777;
        if (buffer[i] != value) return false;
    }
    return true;
}

static void TestClockBoundaries(void)
{
    const uint32_t days[] = {0u, 1u, 7u, 2982615u};
    bool identical = true;
    for (uint32_t day = 0u; day < sizeof(days) / sizeof(days[0]); ++day)
    {
        uint32_t time = days[day] * 1440u;
        for (uint32_t hour = 0u; hour < 24u; ++hour)
            for (uint32_t minute = 0u; minute < 60u; ++minute, ++time)
            {
                const wchar_t expected[6] = {(wchar_t)(L'0' + hour / 10u),
                    (wchar_t)(L'0' + hour % 10u), L':', (wchar_t)(L'0' + minute / 10u),
                    (wchar_t)(L'0' + minute % 10u), L'\0'};
                for (uint32_t capacity = 0u; capacity <= 8u; ++capacity)
                    if (!ClockCaseMatches(time, capacity, expected)) identical = false;
            }
    }
    for (uint32_t capacity = 0u; capacity <= 8u; ++capacity)
        if (!ClockCaseMatches(UINT32_MAX, capacity, L"04:15")) identical = false;
    CHECK(identical, "all 51849 clock cases match independent day, capacity and sentinel expectations");

    uint32_t state = 240u;
    identical = true;
    for (uint32_t sample = 0u; sample < 4096u; ++sample)
    {
        state = state * 1664525u + 1013904223u;
        const uint32_t minute = state % 1440u;
        const wchar_t expected[6] = {(wchar_t)(L'0' + minute / 600u),
            (wchar_t)(L'0' + (minute / 60u) % 10u), L':',
            (wchar_t)(L'0' + (minute % 60u) / 10u), (wchar_t)(L'0' + minute % 10u), L'\0'};
        for (uint32_t capacity = 0u; capacity <= 8u; ++capacity)
            if (!ClockCaseMatches(state, capacity, expected)) identical = false;
        UiFormatClock(NULL, sample % 9u, state);
    }
    CHECK(identical, "all 36864 sampled clock cases preserve capacity and sentinels");
}

static void TestUnsignedBuilderBoundaries(void)
{
    static const struct { uint64_t value; const wchar_t* digits; } samples[] = {
        {0u, L"0"}, {1u, L"1"}, {9u, L"9"}, {10u, L"10"},
        {99u, L"99"}, {100u, L"100"}, {999u, L"999"}, {1000u, L"1000"},
        {9999u, L"9999"}, {10000u, L"10000"},
        {UINT64_C(4294967295), L"4294967295"}, {UINT64_C(4294967296), L"4294967296"},
        {UINT64_C(999999999999999999), L"999999999999999999"},
        {UINT64_C(1000000000000000000), L"1000000000000000000"},
        {UINT64_C(9223372036854775807), L"9223372036854775807"},
        {UINT64_C(9223372036854775808), L"9223372036854775808"},
        {UINT64_C(9999999999999999999), L"9999999999999999999"},
        {UINT64_C(10000000000000000000), L"10000000000000000000"},
        {UINT64_MAX - 1u, L"18446744073709551614"},
        {UINT64_MAX, L"18446744073709551615"},
    };
    bool identical = true;
    for (uint32_t capacity = 0u; capacity <= 32u; ++capacity)
        for (uint32_t prefix = 0u; prefix <= 35u; ++prefix)
            for (uint32_t value = 0u; value < sizeof(samples) / sizeof(samples[0]); ++value)
            {
                wchar_t actual[36], expected[36];
                for (uint32_t i = 0u; i < 36u; ++i)
                    actual[i] = expected[i] = L'#';
                UiTextBuilder left, right;
                UiTextBuilderInit(&left, actual, capacity);
                UiTextBuilderInit(&right, expected, capacity);
                for (uint32_t i = 0u; i < prefix; ++i)
                {
                    UiTextBuilderAppendChar(&left, L'x');
                    UiTextBuilderAppendChar(&right, L'x');
                }
                UiTextBuilderAppendUnsigned(&left, samples[value].value);
                for (const wchar_t* digit = samples[value].digits; *digit != L'\0'; ++digit)
                    UiTextBuilderAppendChar(&right, *digit);
                if (left.length != right.length)
                    identical = false;
                for (uint32_t i = 0u; i < 36u; ++i)
                    if (actual[i] != expected[i])
                        identical = false;
            }
    CHECK(identical, "all 23760 unsigned append boundary cases match expected decimal digits");
}
static void TestBoundedBuilderAppend(void)
{
    wchar_t source[97];
    for (uint32_t i = 0u; i < 96u; ++i)
        source[i] = (wchar_t)(L'a' + (i % 26u));
    source[96] = L'\0';
    bool identical = true;
    for (uint32_t capacity = 0u; capacity <= 32u; ++capacity)
        for (uint32_t prefix = 0u; prefix <= 35u; ++prefix)
            for (uint32_t length = 0u; length <= 96u; length += 8u)
            {
                const wchar_t saved = source[length];
                source[length] = L'\0';
                wchar_t actual[36], expected[36];
                for (uint32_t i = 0u; i < 36u; ++i)
                    actual[i] = expected[i] = L'#';
                UiTextBuilder left, right;
                UiTextBuilderInit(&left, actual, capacity);
                UiTextBuilderInit(&right, expected, capacity);
                for (uint32_t i = 0u; i < prefix; ++i)
                {
                    UiTextBuilderAppendChar(&left, L'x');
                    UiTextBuilderAppendChar(&right, L'x');
                }
                UiTextBuilderAppend(&left, source);
                for (const wchar_t* text = source; *text != L'\0'; ++text)
                    UiTextBuilderAppendChar(&right, *text);
                if (left.length != right.length)
                    identical = false;
                for (uint32_t i = 0u; i < 36u; ++i)
                    if (actual[i] != expected[i])
                        identical = false;
                source[length] = saved;
            }
    CHECK(identical, "all 15444 bounded append combinations match character-by-character reference");

    // Preserve the established forward-copy behaviour when the source lies
    // inside the same destination, including early saturation.
    wchar_t actual[32], expected[32];
    for (uint32_t i = 0u; i < 32u; ++i)
        actual[i] = expected[i] = L'#';
    UiTextBuilder left, right;
    UiTextBuilderInit(&left, actual, 32u);
    UiTextBuilderInit(&right, expected, 32u);
    UiTextBuilderAppend(&left, L"abc");
    UiTextBuilderAppend(&right, L"abc");
    UiTextBuilderAppend(&left, actual + 1);
    for (const wchar_t* text = expected + 1; *text != L'\0'; ++text)
        UiTextBuilderAppendChar(&right, *text);
    bool aliasIdentical = left.length == right.length;
    for (uint32_t i = 0u; i < 32u; ++i)
        if (actual[i] != expected[i])
            aliasIdentical = false;
    CHECK(aliasIdentical, "aliased append retains forward-copy output");
}

static void TestEmptyRectangles(UiContext* ui)
{
    if (!UiBegin(ui, 640, 480, 0.0f, 0.0f, false, false, 0.0f, 0.0f))
    {
        CHECK(false, "UiBegin for empty rectangles");
        return;
    }
    UiClearClip(ui);
    for (uint32_t i = 0u; i < UI_MAX_DRAW_QUADS; ++i)
    {
        UiRect(ui, 10.0f, 10.0f, i % 2u ? 10.0f : 0.0f,
            i % 2u ? 0.0f : 10.0f, 0.0f, 0xFFFFFFFFu);
    }
    CHECK(ui->quadCount == 0u, "empty solid rectangles do not consume draw slots");
    UiRect(ui, 5.0f, 6.0f, 7.0f, 8.0f, 2.0f, 0xFF112233u);
    CHECK(ui->quadCount == 1u, "valid rectangle remains after empty rectangles");
    if (ui->quadCount == 1u)
    {
        const RendererUiQuad* quad = &ui->quads[0];
        CHECK(quad->rect[0] == 5.0f && quad->rect[1] == 6.0f &&
              quad->rect[2] == 12.0f && quad->rect[3] == 14.0f &&
              quad->cornerRadius == 2.0f && quad->colorRGBA == 0xFF112233u,
              "valid solid rectangle geometry and color stay exact");
    }
    if (UiBegin(ui, 640, 480, 0.0f, 0.0f, false, false, 0.0f, 0.0f))
    {
        UiSetClip(ui, 0.0f, 0.0f, 100.0f, 100.0f);
        UiRect(ui, 10.0f, 10.0f, 0.0f, 10.0f, 0.0f, 0xFFFFFFFFu);
        UiRect(ui, 10.0f, 10.0f, 10.0f, -0.0f, 0.0f, 0xFFFFFFFFu);
        CHECK(ui->quadCount == 0u, "empty rectangle is also dropped with clip enabled");
    }
}
static void TestQuads(UiContext* ui)
{
    if (!UiBegin(ui, 640, 480, 0.0f, 0.0f, false, false, 0.0f, 0.0f))
    {
        CHECK(false, "UiBegin bakes font");
        return;
    }
    UiClearClip(ui);

    // Один глиф: точная геометрия, UV, цвет и флаг.
    UiText(ui, 100.0f, 50.0f, 0xFFAABBCCu, L"A");
    CHECK(ui->quadCount == 1u, "UiText A pushes one quad");
    const UiGlyph* glyph = UiFontFindGlyph(&ui->font, (uint16_t)L'A');
    if (glyph != NULL && ui->quadCount == 1u)
    {
        const RendererUiQuad* quad = &ui->quads[0];
        float glyphX = 100.0f + (float)glyph->offsetX;
        float baseline = 50.0f + ui->font.ascent;
        float glyphY = (float)(int32_t)(baseline - (float)glyph->offsetY + 0.5f);
        CHECK(FloatEqual(quad->rect[0], glyphX), "glyph rect x0");
        CHECK(FloatEqual(quad->rect[1], glyphY), "glyph rect y0");
        CHECK(FloatEqual(quad->rect[2], glyphX + (float)glyph->width),
            "glyph rect x1");
        CHECK(FloatEqual(quad->rect[3], glyphY + (float)glyph->height),
            "glyph rect y1");
        CHECK(quad->uv[0] == glyph->u0 && quad->uv[1] == glyph->v0
            && quad->uv[2] == glyph->u1 && quad->uv[3] == glyph->v1,
            "glyph UV copied");
        CHECK(quad->colorRGBA == 0xFFAABBCCu, "glyph color copied");
        CHECK(quad->flags == RENDERER_UI_QUAD_TEXT, "glyph flag is text");
    }

    // Пробел не даёт квада; две буквы дают два.
    if (UiBegin(ui, 640, 480, 0.0f, 0.0f, false, false, 0.0f, 0.0f))
    {
        UiClearClip(ui);
        UiText(ui, 10.0f, 10.0f, 0xFF000000u, L"A B");
        CHECK(ui->quadCount == 2u, "space emits no quad");
    }

    // Клип: полностью снаружи — ноль квадов; внутри — один.
    if (UiBegin(ui, 640, 480, 0.0f, 0.0f, false, false, 0.0f, 0.0f))
    {
        UiSetClip(ui, 500.0f, 400.0f, 100.0f, 100.0f);
        UiText(ui, 0.0f, 0.0f, 0xFF000000u, L"A");
        CHECK(ui->quadCount == 0u, "text outside clip is dropped");
        UiRect(ui, 520.0f, 420.0f, 10.0f, 10.0f, 0.0f, 0xFF112233u);
        CHECK(ui->quadCount == 1u, "rect inside clip kept");
        UiRect(ui, 0.0f, 0.0f, 10.0f, 10.0f, 0.0f, 0xFF112233u);
        CHECK(ui->quadCount == 1u, "rect outside clip dropped");
    }

    // Unsupported supplementary characters must not alias BMP glyphs.
    if (UiBegin(ui, 640, 480, 0.0f, 0.0f, false, false, 0.0f, 0.0f))
    {
        const wchar_t* supplementary = L"\U00010041\U00010410\U00012014";
        CHECK(UiFontMeasure(&ui->font, supplementary) == 0.0f,
              "supplementary characters do not alias BMP glyph widths");
        CHECK(UiFontMeasure(&ui->font, L"A\U00010041B") ==
                  UiFontMeasure(&ui->font, L"AB"),
              "supplementary text preserves adjacent BMP advances");
        UiText(ui, 10.0f, 10.0f, 0xFFFFFFFFu, supplementary);
        CHECK(ui->quadCount == 0u, "supplementary characters emit no BMP quads");
        UiText(ui, 10.0f, 10.0f, 0xFFFFFFFFu, L"A\U00010041B");
        CHECK(ui->quadCount == 2u, "supplementary text preserves adjacent BMP quads");
    }

    // UiImage: флаг и UV.
    if (UiBegin(ui, 640, 480, 0.0f, 0.0f, false, false, 0.0f, 0.0f))
    {
        UiClearClip(ui);
        UiImage(ui, 0.0f, 0.0f, 10.0f, 20.0f, 0.1f, 0.2f, 0.3f, 0.4f, 0xFFFFFFFFu);
        CHECK(ui->quadCount == 1u, "image pushes one quad");
        CHECK(ui->quads[0].flags == RENDERER_UI_QUAD_IMAGE, "image flag");
        CHECK(ui->quads[0].uv[0] == 0.1f && ui->quads[0].uv[3] == 0.4f,
            "image UV copied");
        UiImage(ui, 0.0f, 0.0f, 0.0f, 10.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0xFFFFFFFFu);
        CHECK(ui->quadCount == 1u, "zero-size image dropped");
    }

    // Центрирование: pen сдвинут на половину измеренной ширины.
    if (UiBegin(ui, 640, 480, 0.0f, 0.0f, false, false, 0.0f, 0.0f))
    {
        UiClearClip(ui);
        UiTextCentered(ui, 300.0f, 50.0f, 0xFF445566u, L"A");
        if (glyph != NULL && ui->quadCount == 1u)
        {
            float width = UiFontMeasure(&ui->font, L"A");
            float penX = 300.0f - width * 0.5f;
            CHECK(FloatEqual(ui->quads[0].rect[0],
                             (float)(int32_t)(penX + 0.5f) + (float)glyph->offsetX),
                  "centered pen snaps to nearest pixel");
        }
    }
}

static void TestTextPixelPlacement(UiContext *ui)
{
    // Дробные метрики заданы самим тестом: результат не зависит от GDI,
    // системного шрифта и целочисленности его авансов или ascent.
    UiFont savedFont = ui->font;
    UiGlyph glyph = {0};
    glyph.codepoint = (uint16_t)L'A';
    glyph.offsetX = -2;
    glyph.offsetY = 4;
    glyph.width = 8u;
    glyph.height = 8u;
    glyph.advance = 5.25f;
    glyph.u0 = 0.125f;
    glyph.v0 = 0.25f;
    glyph.u1 = 0.625f;
    glyph.v1 = 0.75f;
    ui->font.glyphs = &glyph;
    ui->font.glyphCount = 1u;
    ui->font.ascent = 4.25f;
    const struct
    {
        float x, lineTopY, expectedX, expectedY;
    } cases[] = {
        {10.24f, 20.24f, 8.0f, 20.0f}, {10.5f, 20.25f, 9.0f, 21.0f},
        {-0.5f, -0.75f, -2.0f, 0.0f},  {-0.51f, -0.76f, -3.0f, -1.0f},
        {-1.5f, -1.75f, -3.0f, -1.0f}, {-1.51f, -1.76f, -4.0f, -2.0f},
    };
    for (uint32_t index = 0u; index < sizeof(cases) / sizeof(cases[0]); ++index)
    {
        ui->quadCount = 0u;
        UiClearClip(ui);
        UiText(ui, cases[index].x, cases[index].lineTopY, 0xFFFFFFFFu, L"A");
        CHECK(ui->quadCount == 1u, "fractional text emits one quad");
        if (ui->quadCount == 1u)
        {
            CHECK(ui->quads[0].rect[0] == cases[index].expectedX,
                  "text x rounds to nearest pixel with ties toward positive infinity");
            CHECK(ui->quads[0].rect[1] == cases[index].expectedY,
                  "text baseline rounds to nearest pixel with negative origins");
            CHECK(ui->quads[0].rect[2] == cases[index].expectedX + 8.0f &&
                      ui->quads[0].rect[3] == cases[index].expectedY + 8.0f,
                  "pixel placement preserves glyph dimensions");
        }
    }

    // Авансы накапливаются без округления, привязывается каждый готовый глиф.
    ui->quadCount = 0u;
    UiText(ui, 0.25f, -0.75f, 0xFFFFFFFFu, L"AAA");
    CHECK(ui->quadCount == 3u, "fractional advances emit three glyphs");
    if (ui->quadCount == 3u)
    {
        CHECK(ui->quads[0].rect[0] == -2.0f && ui->quads[1].rect[0] == 4.0f &&
                  ui->quads[2].rect[0] == 9.0f,
              "fractional advances do not accumulate rounding drift");
    }

    ui->quadCount = 0u;
    UiTextCentered(ui, 0.0f, -0.75f, 0xFFFFFFFFu, L"AAA");
    CHECK(ui->quadCount == 3u, "centered fractional text emits three glyphs");
    if (ui->quadCount == 3u)
    {
        CHECK(ui->quads[0].rect[0] == -10.0f && ui->quads[1].rect[0] == -5.0f &&
                  ui->quads[2].rect[0] == 1.0f,
              "centered text snaps each glyph across negative coordinates");
    }

    // Клип сохраняет дробные границы и интерполированные UV после привязки.
    ui->quadCount = 0u;
    UiSetClip(ui, 9.25f, 21.5f, 7.25f, 6.75f);
    UiText(ui, 10.5f, 20.25f, 0xFFFFFFFFu, L"A");
    CHECK(ui->quadCount == 1u, "fractional clip keeps the intersecting glyph");
    if (ui->quadCount == 1u)
    {
        CHECK(ui->quads[0].rect[0] == 9.25f && ui->quads[0].rect[1] == 21.5f &&
                  ui->quads[0].rect[2] == 16.5f && ui->quads[0].rect[3] == 28.25f,
              "clipping preserves fractional boundaries");
        CHECK(ui->quads[0].uv[0] == 0.140625f && ui->quads[0].uv[1] == 0.28125f &&
                  ui->quads[0].uv[2] == 0.59375f && ui->quads[0].uv[3] == 0.703125f,
              "clipped glyph UV follows the snapped rectangle");
    }
    UiClearClip(ui);
    ui->font = savedFont;
}

static void TestClippedImagesAndInteraction(UiContext *ui)
{
    ui->quadCount = 0u;
    UiSetClip(ui, 8.0f, 4.0f, 8.0f, 8.0f);
    UiImage(ui, 0.0f, 0.0f, 32.0f, 16.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0xFF112233u);
    CHECK(ui->quadCount == 1u, "partially clipped image is retained");
    if (ui->quadCount == 1u)
    {
        const LaiueGraphicsUiQuadV1 *quad = &ui->quads[0];
        CHECK(quad->rect[0] == 8.0f && quad->rect[1] == 4.0f &&
                  quad->rect[2] == 16.0f && quad->rect[3] == 12.0f,
              "image rect intersects the clip");
        CHECK(quad->uv[0] == 0.75f && quad->uv[1] == 0.25f &&
                  quad->uv[2] == 0.5f && quad->uv[3] == 0.75f,
              "clipped image UVs preserve reversed horizontal orientation");
        CHECK(quad->flags == RENDERER_UI_QUAD_IMAGE && quad->colorRGBA == 0xFF112233u,
              "clipped image keeps flags and color");
    }
    UiImage(ui, 16.0f, 4.0f, 8.0f, 8.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0xFFFFFFFFu);
    CHECK(ui->quadCount == 1u, "image touching the outer edge is not drawn");
    ui->quadCount = 0u;
    UiImage(ui, 9.0f, 5.0f, 2.0f, 2.0f, 1.0f, 0.0f, 0.00000001f, 1.0f, 0xFFFFFFFFu);
    CHECK(ui->quadCount == 1u, "fully contained image is retained");
    if (ui->quadCount == 1u)
    {
        CHECK(ui->quads[0].uv[2] == 0.00000001f, "untouched endpoint retains exact UV");
    }
    ui->quadCount = 0u;
    UiImage(ui, 0.0f, 4.0f, 16.0f, 8.0f, 1.0f, 0.0f, 0.00000001f, 1.0f, 0xFFFFFFFFu);
    CHECK(ui->quadCount == 1u && ui->quads[0].uv[2] == 0.00000001f &&
              ui->quads[0].rect[0] == 8.0f && ui->quads[0].uv[0] == 0.5f,
          "partial clip also preserves the untouched endpoint");

    // Mouse is geometrically inside the widget but outside the clip.
    ui->scale = 1.0f;
    ui->activeId = 0u;
    ui->mouseX = 25.0f;
    ui->mouseY = 8.0f;
    ui->mousePressed = true;
    ui->mouseDown = true;
    bool toggled = false;
    int32_t value = 0;
    CHECK(!UiButton(ui, 10u, 0.0f, 0.0f, 32.0f, 16.0f, L""),
          "hidden button area cannot be clicked");
    CHECK(!UiToggle(ui, 11u, 0.0f, 0.0f, &toggled) && !toggled,
          "hidden toggle area cannot change state");
    CHECK(!UiSliderInt(ui, 12u, 0.0f, 0.0f, 32.0f, 0, 100, &value) &&
              ui->activeId == 0u && value == 0,
          "hidden slider area cannot acquire mouse capture");
    ui->activeId = 0u;
    value = 0;
    ui->mouseX = 16.0f;
    CHECK(!UiButton(ui, 13u, 0.0f, 0.0f, 32.0f, 16.0f, L""),
          "outer clip edge uses the same half-open hit test");
    ui->mouseX = 8.0f;
    CHECK(UiButton(ui, 14u, 0.0f, 0.0f, 32.0f, 16.0f, L""),
          "visible button area is clickable");
    CHECK(UiSliderInt(ui, 15u, 0.0f, 0.0f, 32.0f, 0, 100, &value) &&
              ui->activeId == 15u && value == 25,
          "visible slider area may acquire capture");
    ui->mouseX = 32.0f;
    ui->mousePressed = false;
    CHECK(UiSliderInt(ui, 15u, 0.0f, 0.0f, 32.0f, 0, 100, &value) &&
              value == 100,
          "an already captured drag continues past the clip");
    UiClearClip(ui);
    ui->activeId = 0u;
    ui->mouseDown = false;
    ui->mousePressed = true;
    ui->mouseX = 25.0f;
    CHECK(UiButton(ui, 16u, 0.0f, 0.0f, 32.0f, 16.0f, L""),
          "clearing clip restores ordinary hit testing");
}

static void TestSliderFullRange(UiContext *ui)
{
    UiClearClip(ui);
    ui->scale = 1.0f;
    ui->mouseY = 10.0f;
    ui->mouseDown = true;
    ui->mousePressed = false;
    ui->activeId = 50u;
    int32_t value = 17;

    const float mouseX[] = {-4.0f, 0.0f, 32.0f, 64.0f, 96.0f, 128.0f, 132.0f};
    const int32_t expected[] = {INT32_MIN, INT32_MIN, -1073741824, 0,
                               1073741823, INT32_MAX, INT32_MAX};
    for (uint32_t index = 0u; index < sizeof(mouseX) / sizeof(mouseX[0]); ++index)
    {
        const int32_t previous = value;
        ui->mouseX = mouseX[index];
        ui->quadCount = 0u;
        const bool changed = UiSliderInt(ui, 50u, 0.0f, 0.0f, 128.0f,
                                         INT32_MIN, INT32_MAX, &value);
        CHECK(value == expected[index] && changed == (previous != expected[index]),
              "full int32 slider range maps correctly across its track");
    }

    // Compare every integer position of the track against exact rational
    // rounding, including narrow ranges adjacent to either int32 limit.
    const int32_t ranges[][2] = {{0, 100}, {-50, 50}, {INT32_MIN, INT32_MAX},
                                  {0, INT32_MAX}, {INT32_MIN, INT32_MIN + 17},
                                  {INT32_MAX - 17, INT32_MAX}};
    bool allPositions = true;
    for (uint32_t range = 0u; range < sizeof(ranges) / sizeof(ranges[0]); ++range)
    {
        const int32_t low = ranges[range][0];
        const int32_t high = ranges[range][1];
        const int64_t span = (int64_t)high - low;
        value = high;
        for (int32_t position = -1; position <= 129; ++position)
        {
            const int32_t bounded = position < 0 ? 0 : (position > 128 ? 128 : position);
            const int32_t reference = (int32_t)((int64_t)low +
                (span * bounded * 2 + 128) / 256);
            const int32_t previous = value;
            ui->mouseX = (float)position;
            ui->quadCount = 0u;
            const bool changed = UiSliderInt(ui, 50u, 0.0f, 0.0f, 128.0f,
                                             low, high, &value);
            if (value != reference || changed != (previous != reference))
                allPositions = false;
        }
    }
    CHECK(allPositions, "all 786 sampled slider positions match exact integer rounding");

    // Even a nonnegative range entirely inside int32 can round past the signed
    // maximum if the span is first converted to binary32.
    ui->mouseX = 128.0f;
    value = 0;
    CHECK(UiSliderInt(ui, 50u, 0.0f, 0.0f, 128.0f, 0, INT32_MAX, &value) &&
              value == INT32_MAX,
          "largest positive endpoint is represented exactly");
    ui->mouseX = 127.0f;
    value = 0;
    CHECK(UiSliderInt(ui, 50u, 0.0f, 0.0f, 128.0f, 0, INT32_MAX, &value) &&
              value == 2130706431,
          "wide positive range rounds to nearest without binary32 span rounding");

    // An externally provided value beyond a narrow valid range clamps only
    // its visual position, without modifying the value on an inactive frame.
    ui->activeId = 0u;
    ui->mouseDown = false;
    ui->quadCount = 0u;
    value = INT32_MAX;
    CHECK(!UiSliderInt(ui, 50u, 0.0f, 0.0f, 128.0f, INT32_MIN, INT32_MIN + 10, &value)
              && value == INT32_MAX && ui->quadCount == 3u && ui->quads[1].rect[2] == 128.0f,
          "external value above range draws a fully filled track without overflow");
    ui->quadCount = 0u;
    value = INT32_MIN;
    CHECK(!UiSliderInt(ui, 50u, 0.0f, 0.0f, 128.0f, INT32_MAX - 10, INT32_MAX, &value)
              && value == INT32_MIN && ui->quadCount == 2u,
          "external value below range draws an empty track without overflow");

    // A collapsed slider cannot capture or divide by a zero track width.
    ui->mouseX = 0.0f;
    ui->mouseDown = true;
    ui->mousePressed = true;
    ui->activeId = 0u;
    ui->quadCount = 0u;
    value = 25;
    CHECK(!UiSliderInt(ui, 50u, 0.0f, 0.0f, 0.0f, 0, 100, &value) &&
              value == 25 && ui->activeId == 0u && ui->quadCount == 0u,
          "zero-width slider does not capture or change its value");
    ui->activeId = 50u;
    CHECK(!UiSliderInt(ui, 50u, 0.0f, 0.0f, -1.0f, 0, 100, &value) &&
              value == 25 && ui->activeId == 0u,
          "a collapsed active slider releases its own capture");
    ui->mouseDown = false;
    ui->mousePressed = false;
}

static void TestFrameStateAndScale(UiContext* ui)
{
    const struct { int32_t width, height; float scale; } viewports[] = {
        {400,1000,0.65f}, {640,440,1.0f}, {960,1000,1.5f},
        {1920,660,1.5f}, {2560,1760,4.0f}, {5120,3520,4.0f},
        {INT32_MAX,440,1.0f}, {640,INT32_MAX,1.0f},
    };
    for (uint32_t i = 0u; i < sizeof(viewports) / sizeof(viewports[0]); ++i)
    {
        const bool begun = UiBegin(ui, viewports[i].width, viewports[i].height,
            2.0f, 3.0f, false, false, 0.0f, 0.0f);
        // Release compilers may use a reciprocal, differing by one float ulp.
        const float delta = ui->scale - viewports[i].scale;
        const float scaledDelta = UiScaled(ui, 8.0f) - 8.0f * viewports[i].scale;
        CHECK(begun && delta >= -1e-6f && delta <= 1e-6f &&
              scaledDelta >= -8e-6f && scaledDelta <= 8e-6f,
              "frame scale follows limiting dimension and clamp");
    }
    CHECK(UiBegin(ui, 640, 440, 0, 0, false, false, 0, 0), "standard frame begins");
    ui->fontDirty = false;
    ui->quadCount = 1u;
    ui->activeId = 123u;
    UiSetClip(ui, 1, 2, 3, 4);
    CHECK(!UiBegin(ui, 0, 440, 99, 99, false, false, 0, 0) &&
          !UiBegin(ui, 640, -1, 99, 99, false, false, 0, 0) &&
          !UiBegin(NULL, 640, 440, 0, 0, false, false, 0, 0),
          "invalid viewport or context rejects frame");
    CHECK(ui->quadCount == 1u && ui->clipEnabled && ui->activeId == 123u &&
          ui->mouseX == 0.0f && ui->mouseY == 0.0f && !ui->fontDirty,
          "rejected frame preserves existing state");
    CHECK(UiBegin(ui, 640, 440, 5, 7, true, true, 2, 0.25f) &&
          ui->quadCount == 0u && !ui->clipEnabled && ui->activeId == 123u &&
          ui->mouseX == 5.0f && ui->mouseY == 7.0f && ui->mouseDown && ui->mousePressed &&
          ui->wheelSteps == 2.0f && ui->deltaSeconds == 0.25f && !ui->fontDirty,
          "held valid frame resets draw state but preserves capture and baked font");
    CHECK(UiBegin(ui, 640, 440, 0, 0, false, false, 0, 0) && ui->activeId == 0u,
          "released frame clears capture");
}

static void TestSegmentedSelectionOrder(UiContext* ui)
{
    const wchar_t* labels[] = {L"", L""};
    const uint32_t id = 100u;
    ui->scale = 1.0f;
    ui->activeId = 0u;
    ui->animationCount = 0u;
    ui->clipEnabled = false;
    ui->deltaSeconds = 1.0f;
    int32_t selected = 0;
    ui->mouseX = -1.0f;
    ui->mouseY = 10.0f;
    ui->mousePressed = false;
    ui->quadCount = 0u;
    CHECK(!UiSegmented(ui, id, 0, 0, 100, 30, labels, 2, &selected) &&
          selected == 0 && ui->quadCount == 2u,
          "initial segmented selection is drawn once");

    for (int32_t target = 1; target >= 0; --target)
    {
        ui->mouseX = target == 0 ? 25.0f : 75.0f;
        ui->mousePressed = true;
        ui->quadCount = 0u;
        CHECK(UiSegmented(ui, id, 0, 0, 100, 30, labels, 2, &selected) &&
              selected == target && ui->quadCount == 2u,
              "both directions resolve selection before drawing");
        for (uint32_t i = 0; i < ui->animationCount; ++i)
        {
            if (ui->animations[i].id == id ||
                ui->animations[i].id == id + 1u)
                CHECK(ui->animations[i].value ==
                          (ui->animations[i].id == id + (uint32_t)target ? 1.0f : 0.0f),
                      "old and new selection advance in the same frame");
        }
    }
}

static void TestSegmentedSeam(UiContext* ui)
{
    const wchar_t* labels[] = {L"", L"", L"", L"", L"", L""};
    const uint32_t id = 200u;
    ui->scale = 1.0f;
    ui->activeId = 0u;
    ui->clipEnabled = false;
    ui->deltaSeconds = 1.0f;
    ui->mouseY = 10.0f;
    for (int32_t previous = 2; previous <= 3; ++previous)
    {
        int32_t selected = previous;
        ui->animationCount = 0u;
        ui->mouseX = -1.0f;
        ui->mousePressed = false;
        ui->quadCount = 0u;
        CHECK(!UiSegmented(ui, id, 0, 0, 100, 30, labels, 6, &selected) &&
              selected == previous, "initial six-tab selection is preserved");

        // For six segments the adjacent binary32 bounds may overlap at x=50.
        // The last matching segment keeps priority, but a transient earlier
        // match must not report a change when the final selection is unchanged.
        ui->mouseX = 50.0f;
        ui->mousePressed = true;
        ui->quadCount = 0u;
        CHECK(UiSegmented(ui, id, 0, 0, 100, 30, labels, 6, &selected) ==
                  (previous != 3) && selected == 3,
              "seam click reports only the final selection change");

        ui->mouseX = 10.0f;
        ui->activeId = 1u;
        ui->quadCount = 0u;
        CHECK(!UiSegmented(ui, id, 0, 0, 100, 30, labels, 6, &selected) &&
              selected == 3, "another active widget blocks segment selection");
        ui->activeId = 0u;
        UiSetClip(ui, 0, 0, 5, 5);
        ui->quadCount = 0u;
        CHECK(!UiSegmented(ui, id, 0, 0, 100, 30, labels, 6, &selected) &&
              selected == 3, "clip blocks segment selection at an excluded point");
        UiClearClip(ui);
    }
    ui->mousePressed = false;
}

static void TestAnimationLookup(UiContext* ui)
{
    const float deltas[] = {0.0f, 0.0625f, 0.125f, 1.0f, -1.0f};
    bool identical = true;
    uint32_t cases = 0u;
    for (uint32_t count = 0u; count <= UI_MAX_ANIMATIONS; ++count)
        for (uint32_t target = 0u; target <= count; ++target)
            for (uint32_t duplicates = 0u; duplicates < 2u; ++duplicates)
                for (uint32_t toward = 0u; toward < 2u; ++toward)
                    for (uint32_t delta = 0u; delta < 5u; ++delta)
                    {
                        const uint32_t id = target + 100u;
                        UiAnimation expected[UI_MAX_ANIMATIONS];
                        ui->animationCount = count;
                        ui->deltaSeconds = deltas[delta];
                        for (uint32_t i = 0u; i < UI_MAX_ANIMATIONS; ++i)
                        {
                            const uint32_t key = duplicates && i > target && (i & 1u)
                                ? id : i + 100u;
                            const float value = (float)(i % 17u) / 16.0f;
                            ui->animations[i] = (UiAnimation){key, value};
                            expected[i] = ui->animations[i];
                        }
                        uint32_t found = count;
                        for (uint32_t i = 0u; i < count; ++i)
                            if (expected[i].id == id) { found = i; break; }
                        uint32_t expectedCount = count;
                        float expectedValue = toward ? 1.0f : 0.0f;
                        if (found < count)
                        {
                            double step = 12.0 * (double)deltas[delta];
                            if (step < 0.0) step = 0.0;
                            if (step > 1.0) step = 1.0;
                            expectedValue = (float)((double)expected[found].value +
                                (expectedValue - expected[found].value) * step);
                            expected[found].value = expectedValue;
                        }
                        else if (count < UI_MAX_ANIMATIONS)
                        {
                            expected[count] = (UiAnimation){id, expectedValue};
                            ++expectedCount;
                        }
                        const float actual = UiAnimate(ui, id, toward != 0u);
                        if (actual != expectedValue || ui->animationCount != expectedCount)
                            identical = false;
                        for (uint32_t i = 0u; i < UI_MAX_ANIMATIONS; ++i)
                            if (ui->animations[i].id != expected[i].id ||
                                ui->animations[i].value != expected[i].value)
                                identical = false;
                        ++cases;
                    }
    CHECK(identical && cases == 24500u, "animation lookup preserves all 24500 state cases");
    ui->animationCount = 0u;
}

/* Independent integer rational color oracle for endpoint and quarter
 * animation values; checked through the public toggle draw path. */
static uint32_t ReferenceColorFraction(uint32_t from, uint32_t to,
    uint32_t numerator, uint32_t denominator)
{
    uint32_t result = 0u;
    for (uint32_t shift = 0u; shift < 32u; shift += 8u)
    {
        const uint32_t a = (from >> shift) & 255u;
        const uint32_t b = (to >> shift) & 255u;
        const uint32_t channel = (a * (denominator - numerator) +
            b * numerator + denominator / 2u) / denominator;
        result |= channel << shift;
    }
    return result;
}

static void TestSettledToggleColors(UiContext *ui)
{
    const uint32_t id = 253u;
    UiClearClip(ui);
    ui->scale = 1.0f;
    ui->activeId = 0u;
    ui->mouseX = 100.0f;
    ui->mouseY = 10.0f;
    ui->mousePressed = false;
    ui->mouseDown = false;
    ui->deltaSeconds = 0.0f;
    for (uint32_t state = 0u; state <= 4u; ++state)
        for (uint32_t hover = 0u; hover <= 1u; ++hover)
        {
            ui->animationCount = 2u;
            ui->animations[0] = (UiAnimation){id, (float)state / 4.0f};
            ui->animations[1] = (UiAnimation){id ^ 0x40000000u, (float)hover};
            ui->quadCount = 0u;
            bool value = false;
            const uint32_t off = ReferenceColorFraction(UI_COLOR_TRACK,
                UI_COLOR_BUTTON_HOT, hover * 3u, 5u);
            const uint32_t expected = ReferenceColorFraction(off,
                UI_COLOR_ACCENT, state, 4u);
            CHECK(!UiToggle(ui, id, 0.0f, 0.0f, &value) && !value &&
                ui->quadCount == 2u && ui->quads[0].colorRGBA == expected &&
                ui->quads[1].colorRGBA == UI_COLOR_KNOB,
                "toggle endpoint and transition colors match integer oracle");
        }
    ui->animationCount = 0u;
}

LAIUE_TEST_ENTRY(UiTestEntryPoint)
{
    UiContext* ui = (UiContext*)PlatformAllocate(sizeof(UiContext), true);
    if (ui == NULL)
    {
        WriteText("UiContext allocation failed\n");
        LaiueTestRuntimeExit(1);
    }

    if (!UiBegin(ui, 1280, 720, 0.0f, 0.0f, false, false, 0.0f, 0.0f))
    {
        WriteText("font bake failed\n");
        LaiueTestRuntimeExit(1);
    }

    TestFontLookup(ui);
    TestFontLookupLayout(ui);
    TestMeasure(ui);
    TestBuilderAndFormat();
    TestBoundedBuilderAppend();
    TestUnsignedBuilderBoundaries();
    TestClockBoundaries();
    TestQuads(ui);
    TestEmptyRectangles(ui);
    TestTextPixelPlacement(ui);
    TestClippedImagesAndInteraction(ui);
    TestSliderFullRange(ui);
    TestFrameStateAndScale(ui);
    TestSegmentedSelectionOrder(ui);
    TestSegmentedSeam(ui);
    TestAnimationLookup(ui);
    TestSettledToggleColors(ui);

    WriteText("checks=");
    WriteUnsigned(gChecks);
    WriteText(" failures=");
    WriteUnsigned(gFailures);
    WriteText("\n");

    UiRelease(ui);
    PlatformFree(ui);

    if (gFailures != 0u)
    {
        LaiueTestRuntimeExit(1);
    }
    WriteText("LAIUE_TEST_SUCCESS\n");
    LAIUE_TEST_SUCCESS();
}
