#include "ui/ui.h"
#include "ui/ui_font_internal.h"
#include "math/scalar.h"

#include <float.h>
#include <string.h>

#define UI_HOVER_SPEED 12.0f

bool UiBegin(UiContext* ui, int32_t width, int32_t height,
    float mouseX, float mouseY, bool mouseDown, bool mousePressed,
    float wheelSteps, float deltaSeconds)
{
    if (ui == NULL || width <= 0 || height <= 0)
    {
        return false;
    }

    // Масштаб ограничен обеими сторонами окна: меню больше не вылезает
    // за края в узких или почти квадратных окнах.
    float widthScale = (float)width / 640.0f;
    float heightScale = (float)height / 440.0f;
    float responsiveScale = widthScale < heightScale
        ? widthScale : heightScale;
    ui->scale = ScalarClamp(responsiveScale, 0.65f, 4.0f);

    int32_t pixelSize = (int32_t)(15.0f * ui->scale + 0.5f);
    if (pixelSize != ui->bakedPixelSize)
    {
        if (UiFontBake(&ui->font, pixelSize))
        {
            ui->bakedPixelSize = pixelSize;
            ui->fontDirty = true;
        }
        else if (ui->bakedPixelSize == 0)
        {
            return false;
        }
    }

    ui->mouseX = mouseX;
    ui->mouseY = mouseY;
    ui->mouseDown = mouseDown;
    ui->mousePressed = mousePressed;
    ui->wheelSteps = wheelSteps;
    ui->clipEnabled = false;
    ui->deltaSeconds = deltaSeconds;
    ui->quadCount = 0;
    if (!mouseDown)
    {
        ui->activeId = 0;
    }
    return true;
}

void UiRelease(UiContext* ui)
{
    if (ui == NULL)
    {
        return;
    }

    UiFontRelease(&ui->font);
    ui->bakedPixelSize = 0;
    ui->fontDirty = false;
    ui->activeId = 0;
    ui->animationCount = 0;
    ui->quadCount = 0;
}

static uint32_t LerpColor(uint32_t from, uint32_t to, float t)
{
#if FLT_RADIX == 2 && FLT_MANT_DIG == 24 && FLT_MAX_EXP == 128 && \
    (defined(_M_X64) || defined(__x86_64__) || defined(_M_ARM64) || \
     (defined(__aarch64__) && !defined(__AARCH64EB__)))
    // The strictly interior positive binary32 interval has contiguous bits.
    // One range test handles both settled animation endpoints.
    _Static_assert(sizeof(float) == sizeof(uint32_t), "binary32 color fraction");
    uint32_t bits;
    memcpy(&bits, &t, sizeof(bits));
    if (bits - 1u >= UINT32_C(0x3f7fffff))
        return t <= 0.0f ? from : to;
#else
    t = ScalarClamp(t, 0.0f, 1.0f);
#endif
    uint32_t result = 0;
    for (uint32_t shift = 0; shift < 32; shift += 8)
    {
        float a = (float)((from >> shift) & 255u);
        float b = (float)((to >> shift) & 255u);
        uint32_t channel = (uint32_t)(a + (b - a) * t + 0.5f);
        result |= (channel & 255u) << shift;
    }
    return result;
}

void UiSetClip(UiContext* ui, float x, float y, float width, float height)
{
    ui->clipEnabled = true;
    ui->clipRect[0] = x;
    ui->clipRect[1] = y;
    ui->clipRect[2] = x + width;
    ui->clipRect[3] = y + height;
}

void UiClearClip(UiContext* ui)
{
    ui->clipEnabled = false;
}

// Подрезает готовый квад по прямоугольнику клипа; UV пересчитываются
// пропорционально срезанным сторонам. false — квад целиком за пределами.
static bool ClipQuad(const UiContext* ui, LaiueGraphicsUiQuadV1* quad)
{
    if (!ui->clipEnabled)
    {
        return true;
    }

    float x0 = quad->rect[0];
    float y0 = quad->rect[1];
    float x1 = quad->rect[2];
    float y1 = quad->rect[3];
    float clippedX0 = x0 > ui->clipRect[0] ? x0 : ui->clipRect[0];
    float clippedY0 = y0 > ui->clipRect[1] ? y0 : ui->clipRect[1];
    float clippedX1 = x1 < ui->clipRect[2] ? x1 : ui->clipRect[2];
    float clippedY1 = y1 < ui->clipRect[3] ? y1 : ui->clipRect[3];
    if (clippedX0 >= clippedX1 || clippedY0 >= clippedY1)
    {
        return false;
    }

    float width = x1 - x0;
    float height = y1 - y0;
    if (width > 0.0f && height > 0.0f)
    {
        float u0 = quad->uv[0];
        float v0 = quad->uv[1];
        float uSpan = quad->uv[2] - u0;
        float vSpan = quad->uv[3] - v0;
        // Preserve the original UV exactly on edges that were not clipped.
        if (clippedX0 != x0) quad->uv[0] = u0 + uSpan * ((clippedX0 - x0) / width);
        if (clippedY0 != y0) quad->uv[1] = v0 + vSpan * ((clippedY0 - y0) / height);
        if (clippedX1 != x1) quad->uv[2] = u0 + uSpan * ((clippedX1 - x0) / width);
        if (clippedY1 != y1) quad->uv[3] = v0 + vSpan * ((clippedY1 - y0) / height);
    }

    quad->rect[0] = clippedX0;
    quad->rect[1] = clippedY0;
    quad->rect[2] = clippedX1;
    quad->rect[3] = clippedY1;
    return true;
}

static LaiueGraphicsUiQuadV1* PushQuad(UiContext* ui)
{
    if (ui->quadCount == UI_MAX_DRAW_QUADS)
    {
        return NULL;
    }
    LaiueGraphicsUiQuadV1* quad = &ui->quads[ui->quadCount++];
    quad->uv[0] = quad->uv[1] = quad->uv[2] = quad->uv[3] = 0.0f;
    quad->cornerRadius = 0.0f;
    quad->flags = 0;
    quad->reserved = 0;
    return quad;
}

void UiRect(UiContext* ui, float x, float y, float width, float height,
    float cornerRadius, uint32_t color)
{
    // Zero-area solid rectangles are not visible and must not consume draw slots.
    if (width == 0.0f || height == 0.0f) return;
    LaiueGraphicsUiQuadV1* quad = PushQuad(ui);
    if (quad == NULL)
    {
        return;
    }
    quad->rect[0] = x;
    quad->rect[1] = y;
    quad->rect[2] = x + width;
    quad->rect[3] = y + height;
    quad->cornerRadius = cornerRadius;
    quad->colorRGBA = color;
    if (!ClipQuad(ui, quad))
    {
        --ui->quadCount;
    }
}

void UiImage(UiContext* ui, float x, float y, float width, float height,
    float u0, float v0, float u1, float v1, uint32_t color)
{
    // Пустой прямоугольник не занимает слот квада: иначе PushQuad увеличил
    // бы quadCount, а вернувшийся квад с нулевыми полями остался бы в списке.
    if (width <= 0.0f || height <= 0.0f) return;
    LaiueGraphicsUiQuadV1* quad = PushQuad(ui);
    if (quad == NULL) return;
    quad->rect[0] = x;
    quad->rect[1] = y;
    quad->rect[2] = x + width;
    quad->rect[3] = y + height;
    quad->uv[0] = u0;
    quad->uv[1] = v0;
    quad->uv[2] = u1;
    quad->uv[3] = v1;
    quad->colorRGBA = color;
    quad->cornerRadius = 0.0f;
    quad->flags = LAIUE_GRAPHICS_UI_QUAD_IMAGE;
    quad->reserved = 0;
    if (!ClipQuad(ui, quad))
    {
        --ui->quadCount;
    }
}

void UiPanel(UiContext* ui, float x, float y, float width, float height)
{
    float shadow = UiScaled(ui, 7.0f);
    UiRect(ui, x - shadow, y - shadow + UiScaled(ui, 3.0f),
        width + shadow * 2.0f, height + shadow * 2.0f,
        UiScaled(ui, 20.0f), UiColor(0, 0, 0, 90));
    UiRect(ui, x, y, width, height,
        UiScaled(ui, 14.0f), UI_COLOR_PANEL);
}

// Округление к ближайшему пикселю; середина идёт к +бесконечности.
// За 2^23 float уже целый. Проверка также исключает преобразование NaN
// и бесконечности в int32_t.
static float TextPixel(float value)
{
    if (!(value > -8388608.0f && value < 8388608.0f))
    {
        return value;
    }
    int32_t pixel = (int32_t)value;
    float fraction = value - (float)pixel;
    if (fraction >= 0.5f)
    {
        ++pixel;
    }
    else if (fraction < -0.5f)
    {
        --pixel;
    }
    return (float)pixel;
}

void UiText(UiContext* ui, float x, float lineTopY, uint32_t color,
    const wchar_t* text)
{
    const UiFont *font = &ui->font;
    float penX = x;
    float baseline = lineTopY + font->ascent;
    // Раскладка постоянна для шрифта: проверяется один раз на строку, а не
    // на каждый символ в UiFontFindGlyph.
    bool hasBakedShape = UiFontHasBakedGlyphShape(font);
    for (const wchar_t* character = text; *character != L'\0'; ++character)
    {
        const UiGlyph *glyph = UiFontLookupGlyph(font, *character, hasBakedShape);
        if (glyph == NULL)
        {
            continue;
        }
        if (glyph->width != 0 && glyph->height != 0)
        {
            LaiueGraphicsUiQuadV1* quad = PushQuad(ui);
            if (quad == NULL)
            {
                return;
            }
            float glyphX = TextPixel(penX + (float)glyph->offsetX);
            float glyphY = TextPixel(baseline - (float)glyph->offsetY);
            quad->rect[0] = glyphX;
            quad->rect[1] = glyphY;
            quad->rect[2] = glyphX + (float)glyph->width;
            quad->rect[3] = glyphY + (float)glyph->height;
            quad->uv[0] = glyph->u0;
            quad->uv[1] = glyph->v0;
            quad->uv[2] = glyph->u1;
            quad->uv[3] = glyph->v1;
            quad->colorRGBA = color;
            quad->flags = LAIUE_GRAPHICS_UI_QUAD_TEXT;
            if (!ClipQuad(ui, quad))
            {
                --ui->quadCount;
            }
        }
        penX += glyph->advance;
    }
}

void UiTextCentered(UiContext* ui, float centerX, float lineTopY,
    uint32_t color, const wchar_t* text)
{
    float width = UiFontMeasure(&ui->font, text);
    UiText(ui, centerX - width * 0.5f, lineTopY, color, text);
}

float UiTextWidth(const UiContext* ui, const wchar_t* text)
{
    return UiFontMeasure(&ui->font, text);
}

float UiLabelValueRow(UiContext* ui, float x, float width, float y,
    const wchar_t* label, const wchar_t* value, float bottomGap)
{
    UiText(ui, x, y, UI_COLOR_TEXT_DIM, label);
    float valueX = x + width - UiTextWidth(ui, value);
    UiText(ui, valueX, y, UI_COLOR_ACCENT, value);
    return y + ui->font.lineHeight + bottomGap;
}

float UiAnimate(UiContext* ui, uint32_t id, bool towardOne)
{
    UiAnimation* animation = NULL;
    uint32_t i = 0;
    // Scan four adjacent slots at a time, retaining first-match priority.
    for (; i + 3u < ui->animationCount; i += 4u)
    {
        const UiAnimation* group = &ui->animations[i];
        if (group[0].id == id) { animation = &ui->animations[i]; break; }
        if (group[1].id == id) { animation = &ui->animations[i + 1u]; break; }
        if (group[2].id == id) { animation = &ui->animations[i + 2u]; break; }
        if (group[3].id == id) { animation = &ui->animations[i + 3u]; break; }
    }
    if (animation == NULL)
        for (; i < ui->animationCount; ++i)
            if (ui->animations[i].id == id) { animation = &ui->animations[i]; break; }
    if (animation == NULL)
    {
        if (ui->animationCount == UI_MAX_ANIMATIONS)
        {
            return towardOne ? 1.0f : 0.0f;
        }
        animation = &ui->animations[ui->animationCount++];
        animation->id = id;
        animation->value = towardOne ? 1.0f : 0.0f;
        return animation->value;
    }

    float target = towardOne ? 1.0f : 0.0f;
    float step = ScalarClamp(ui->deltaSeconds * UI_HOVER_SPEED, 0.0f, 1.0f);
    animation->value += (target - animation->value) * step;
    animation->value = ScalarClamp(animation->value, 0.0f, 1.0f);
    return animation->value;
}

static bool MouseInside(const UiContext* ui, float x, float y,
    float width, float height)
{
    return ui->mouseX >= x && ui->mouseX < x + width
        && ui->mouseY >= y && ui->mouseY < y + height
        && (!ui->clipEnabled || (ui->mouseX >= ui->clipRect[0] &&
            ui->mouseX < ui->clipRect[2] && ui->mouseY >= ui->clipRect[1] &&
            ui->mouseY < ui->clipRect[3]));
}

bool UiButton(UiContext* ui, uint32_t id, float x, float y,
    float width, float height, const wchar_t* label)
{
    bool hovered = ui->activeId == 0 && MouseInside(ui, x, y, width, height);
    float hover = UiAnimate(ui, id, hovered);

    uint32_t background = LerpColor(UI_COLOR_BUTTON, UI_COLOR_BUTTON_HOT, hover);
    if (hovered && ui->mouseDown)
    {
        background = UI_COLOR_BUTTON_HELD;
    }

    UiRect(ui, x, y, width, height, UiScaled(ui, 8.0f), background);
    float textTop = y + (height - ui->font.lineHeight) * 0.5f;
    UiTextCentered(ui, x + width * 0.5f, textTop, UI_COLOR_TEXT, label);

    return hovered && ui->mousePressed;
}

bool UiSliderInt(UiContext* ui, uint32_t id, float x, float y,
    float width, int32_t minimum, int32_t maximum, int32_t* value)
{
    if (!(width > 0.0f))
    {
        if (ui->activeId == id)
            ui->activeId = 0u;
        return false;
    }

    // The difference between int32 endpoints may require 33 signed bits.
    const int64_t span = (int64_t)maximum - (int64_t)minimum;
    float height = UiScaled(ui, 20.0f);
    float trackHeight = UiScaled(ui, 5.0f);
    float knobRadius = UiScaled(ui, 8.0f);

    bool hovered = ui->activeId == 0
        && MouseInside(ui, x - knobRadius, y, width + knobRadius * 2.0f, height);
    if (hovered && ui->mousePressed)
    {
        ui->activeId = id;
    }
    bool active = ui->activeId == id;

    bool changed = false;
    if (active && ui->mouseDown && span > 0)
    {
        const double fraction = ((double)ui->mouseX - (double)x) / (double)width;
        int32_t next;
        if (!(fraction > 0.0))
            next = minimum;
        else if (fraction >= 1.0)
            next = maximum;
        else
            next = (int32_t)((int64_t)minimum + (int64_t)(fraction * (double)span + 0.5));
        if (next != *value)
        {
            *value = next;
            changed = true;
        }
    }

    float t = span > 0
        ? (float)((double)((int64_t)*value - minimum) / (double)span) : 0.0f;
    t = ScalarClamp(t, 0.0f, 1.0f);

    float trackY = y + (height - trackHeight) * 0.5f;
    float knobX = x + width * t;

    UiRect(ui, x, trackY, width, trackHeight,
        trackHeight * 0.5f, UI_COLOR_TRACK);
    if (t > 0.0f)
    {
        UiRect(ui, x, trackY, width * t, trackHeight,
            trackHeight * 0.5f, UI_COLOR_ACCENT);
    }

    float hover = UiAnimate(ui, id, hovered || active);
    float radius = knobRadius * (1.0f + 0.18f * hover);
    UiRect(ui, knobX - radius, y + height * 0.5f - radius,
        radius * 2.0f, radius * 2.0f, radius,
        LerpColor(UI_COLOR_KNOB, UiColor(255, 255, 255, 255), hover));

    return changed;
}

bool UiToggle(UiContext* ui, uint32_t id, float x, float y, bool* value)
{
    float width = UiScaled(ui, 40.0f);
    float height = UiScaled(ui, 22.0f);
    float knobRadius = height * 0.5f - UiScaled(ui, 3.0f);

    bool hovered = ui->activeId == 0 && MouseInside(ui, x, y, width, height);
    bool changed = hovered && ui->mousePressed;
    if (changed)
    {
        *value = !*value;
    }

    float state = UiAnimate(ui, id, *value);
    float hover = UiAnimate(ui, id ^ 0x40000000u, hovered);

    uint32_t off = LerpColor(UI_COLOR_TRACK, UI_COLOR_BUTTON_HOT, hover * 0.6f);
    UiRect(ui, x, y, width, height, height * 0.5f,
        LerpColor(off, UI_COLOR_ACCENT, state));

    float knobTravel = width - height;
    float knobX = x + height * 0.5f + knobTravel * state;
    UiRect(ui, knobX - knobRadius, y + height * 0.5f - knobRadius,
        knobRadius * 2.0f, knobRadius * 2.0f, knobRadius, UI_COLOR_KNOB);

    return changed;
}

bool UiSegmented(UiContext* ui, uint32_t id, float x, float y,
    float width, float height, const wchar_t* const* labels,
    int32_t count, int32_t* activeIndex)
{
    if (count <= 0)
    {
        return false;
    }

    float radius = UiScaled(ui, 8.0f);
    UiRect(ui, x, y, width, height, radius, UI_COLOR_TRACK);

    float inset = UiScaled(ui, 3.0f);
    float segmentWidth = (width - inset * 2.0f) / (float)count;
    const int32_t previousIndex = *activeIndex;
    const float segmentY = y + inset;
    const float segmentHeight = height - inset * 2.0f;

    // Resolve the click before updating any segment animations so either
    // direction starts its deselection and selection in the same frame.
    if (ui->activeId == 0 && ui->mousePressed)
    {
        for (int32_t index = 0; index < count; ++index)
        {
            const float segmentX = x + inset + segmentWidth * (float)index;
            if (MouseInside(ui, segmentX, segmentY, segmentWidth, segmentHeight))
                *activeIndex = index;
        }
    }

    for (int32_t index = 0; index < count; ++index)
    {
        float segmentX = x + inset + segmentWidth * (float)index;
        const bool active = *activeIndex == index;
        bool hovered = ui->activeId == 0
            && MouseInside(ui, segmentX, segmentY, segmentWidth, segmentHeight);
        float selection = UiAnimate(ui, id + (uint32_t)index, active);
        float hover = UiAnimate(ui, (id + (uint32_t)index) ^ 0x10000000u,
            hovered && !active);

        if (selection > 0.01f || hover > 0.01f)
        {
            uint32_t background = LerpColor(
                UiColor(58, 68, 88, 0), UiColor(58, 68, 88, 200), hover);
            background = LerpColor(background,
                UiColor(74, 96, 150, 255), selection);
            UiRect(ui, segmentX, segmentY, segmentWidth, segmentHeight,
                radius - inset > 0.0f ? radius - inset : 0.0f, background);
        }

        float textTop = segmentY + (segmentHeight - ui->font.lineHeight) * 0.5f;
        UiTextCentered(ui, segmentX + segmentWidth * 0.5f, textTop,
            LerpColor(UI_COLOR_TEXT_DIM, UI_COLOR_TEXT, selection),
            labels[index]);
    }

    return *activeIndex != previousIndex;
}

bool UiRadioRow(UiContext* ui, uint32_t id, float x, float y,
    float width, float height, const wchar_t* label, bool selected)
{
    bool hovered = ui->activeId == 0 && MouseInside(ui, x, y, width, height);
    float hover = UiAnimate(ui, id, hovered);
    float state = UiAnimate(ui, id ^ 0x20000000u, selected);

    uint32_t background = LerpColor(
        UiColor(42, 48, 62, 0), UiColor(58, 68, 88, 255), hover * 0.6f);
    if (selected)
    {
        background = LerpColor(background, UiColor(50, 62, 92, 255), 0.75f);
    }
    UiRect(ui, x, y, width, height, UiScaled(ui, 7.0f), background);

    // Радио-точка: кольцо и заполнение при выборе.
    float dotRadius = UiScaled(ui, 7.0f);
    float dotX = x + UiScaled(ui, 14.0f);
    float dotY = y + height * 0.5f;
    UiRect(ui, dotX - dotRadius, dotY - dotRadius,
        dotRadius * 2.0f, dotRadius * 2.0f, dotRadius,
        LerpColor(UI_COLOR_TRACK, UI_COLOR_ACCENT, state));
    float holeRadius = dotRadius - UiScaled(ui, 2.0f) * (1.0f + state);
    if (holeRadius > 0.0f && state < 0.999f)
    {
        UiRect(ui, dotX - holeRadius, dotY - holeRadius,
            holeRadius * 2.0f, holeRadius * 2.0f, holeRadius,
            LerpColor(UiColor(22, 26, 34, 255), UI_COLOR_ACCENT, state));
    }

    float textTop = y + (height - ui->font.lineHeight) * 0.5f;
    UiText(ui, x + UiScaled(ui, 28.0f), textTop,
        selected ? UI_COLOR_TEXT : UI_COLOR_TEXT_DIM, label);

    return hovered && ui->mousePressed;
}
