#pragma once

#include "graphics/graphics_device_v2.h"
#include "mod/module_host.h"
#include "ui/ui_service.h"

#include <stdbool.h>

enum
{
    CaptionQuick,
    CaptionShortest,
    CaptionCorners,
    CaptionReset,
    CaptionNone
};

typedef struct Caption
{
    const LaiueUiServiceV1 *ui;
    void *context;
    const uint8_t *atlas;
    LaiueGraphicsDeviceV2 *device;
    int32_t width, height;
    uint32_t pathCount, smoothCount, count;
    uint32_t modes, mode;
    LaiueUiQuadV1 quads[104]; /* Up to 96 characters and five rectangles. */
} Caption;

/* Anchor the mode strip at Reset so older modules keep their button positions. */
static float CaptionBoundary(float width, uint32_t remaining)
{
    return width * (float)(80u - 15u * remaining) / 100.0f;
}

static uint32_t CaptionButton(const Caption *c, int32_t width, int32_t height, int32_t x, int32_t y)
{
    if (!c->count || c->width != width || c->height != height || x < 0 || x >= width ||
        (float)y <= 0.86f * (float)height || y >= height)
        return CaptionNone;
    for (uint32_t i = 0u; i <= c->modes; ++i)
        if ((float)x >= CaptionBoundary((float)width, i))
            return i ? c->modes - i : CaptionReset;
    return CaptionNone;
}

static void CaptionOpen(Caption *c, LaiueModuleHost *host)
{
    c->context = NULL;
    c->atlas = NULL;
    c->device = NULL;
    c->count = 0u;
    uint32_t bytes = 0u;
    const LaiueUiServiceV1 *ui =
        LaiueModuleHostQueryService(host, LAIUE_UI_SERVICE_NAME, LAIUE_UI_SERVICE_ABI_VERSION_1,
                                    LAIUE_UI_SERVICE_V1_LEGACY_SIZE, NULL, &bytes);
    c->ui = ui;
    if (!ui || !ui->contextDestroy || !ui->begin || !ui->getFontAtlas || !ui->textWidthUtf8 ||
        !ui->textUtf8 || !ui->rect || !ui->copyDrawList)
        return;
    const uint32_t size = LAIUE_UI_SERVICE_V1_CONTEXT_SIZE;
    const uint32_t made = bytes >= size && ui->structSize >= size && ui->contextCreateWithContext
                              ? ui->contextCreateWithContext(ui->context, &c->context)
                              : ui->contextCreate && ui->contextCreate(&c->context);
    if (!made)
        c->context = NULL;
}

static void CaptionClose(Caption *c)
{
    if (c->context)
        c->ui->contextDestroy(c->context);
    c->context = NULL;
    c->count = 0u;
}

static const char *CaptionLabel(char text[22], uint32_t value, const char *unit)
{
    char *end = text + 10;
    *end++ = ' ';
    while (*unit)
        *end++ = *unit++;
    if (value != 1u)
        *end++ = 's';
    *end = '\0';
    char *start = text + 10;
    do
    {
        *--start = (char)('0' + value % 10u);
        value /= 10u;
    } while (value);
    return start;
}

static void CaptionFrame(Caption *c, float x, float width, float h, float stroke)
{
    const float top = h * 0.895f, height = h * 0.07f, radius = h * 0.016f;
    c->ui->rect(c->context, x, top, width, height, radius, 0xffbc8150u);
    c->ui->rect(c->context, x + stroke, top + stroke, width - 2 * stroke, height - 2 * stroke,
                radius - stroke, 0xff472f19u);
}

static void CaptionCentered(Caption *c, float center, float y, float space, uint32_t color,
                            const char *label)
{
    const char initial[] = {label[0], '\0'};
    float width = c->ui->textWidthUtf8(c->context, label);
    if (width > space)
    {
        label = initial;
        width = c->ui->textWidthUtf8(c->context, label);
    }
    c->ui->textUtf8(c->context, center - width * 0.5f, y, color, label);
}

static void CaptionPrepare(Caption *c, LaiueGraphicsDeviceV2 *device, int32_t width, int32_t height,
                           uint32_t pathCount, uint32_t smoothCount, uint32_t modes, uint32_t mode)
{
    /* A moving marker doesn't change any of the text or the font atlas. */
    if (c->count && c->device == device && c->width == width && c->height == height &&
        c->pathCount == pathCount && c->smoothCount == smoothCount && c->modes == modes &&
        c->mode == mode)
        return;
    c->count = 0u;
    const LaiueUiServiceV1 *ui = c->ui;
    void *ctx = c->context;
    if (!ctx || !device || !device->setUiFontAtlas || !device->submitUi || height < 180 ||
        width < 240 || !ui->begin(ctx, width, height, 0, 0, 0, 0, 0, 0))
        return;
    const uint8_t *atlas = NULL;
    uint32_t aw, ah;
    if (!ui->getFontAtlas(ctx, &atlas, &aw, &ah))
        return;
    if ((c->atlas != atlas || c->device != device) &&
        !device->setUiFontAtlas(device, atlas, aw, ah))
        return;
    c->atlas = atlas;
    c->device = device;
    c->width = width;
    c->height = height;
    c->pathCount = pathCount;
    c->smoothCount = smoothCount;
    c->modes = modes;
    c->mode = mode;

    const float w = (float)width, h = (float)height, em = ui->textWidthUtf8(ctx, "M");
    const float left = w * 0.055f, right = w - left, top = h * 0.06f - em * 0.7f;
    const uint32_t white = 0xfffff7edu, blue = 0xffffd477u, gold = 0xff77daffu;
    char a[22], b[22];
    const char *cells = CaptionLabel(a, pathCount, "cell");
    const char *points = CaptionLabel(b, smoothCount, "waypoint");
    const float x2 = right - ui->textWidthUtf8(ctx, points);
    const float x1 = x2 - em * 1.6f - ui->textWidthUtf8(ctx, cells);
    if (x1 >= left)
    {
        ui->textUtf8(ctx, x1, top, blue, cells);
        ui->textUtf8(ctx, x2, top, gold, points);
    }
    const char *title = "laiue  /  Route";
    if (x1 < left || left + ui->textWidthUtf8(ctx, title) + em < x1)
        ui->textUtf8(ctx, left, top, white, title);

    const float y = h * 0.93f - em * 0.7f;
    const float start = CaptionBoundary(w, modes);
    const float space = start - left - em;
    const char *hint = "Tap the map to move the flag";
    if (ui->textWidthUtf8(ctx, hint) > space)
        hint = "Tap to move the flag";
    if (ui->textWidthUtf8(ctx, hint) <= space)
        ui->textUtf8(ctx, left, y, 0xffeadac1u, hint);

    const float stroke = 1.0f + h * 0.001f;
    if (modes)
    {
        static const char *const labels[] = {"Quick", "Shortest", "Corners"};
        const float segment = (CaptionBoundary(w, 0u) - start) / (float)modes;
        const float inset = 2.0f * stroke;
        const uint32_t ink = 0xff382111u;
        CaptionFrame(c, start, (float)modes * segment, h, stroke);
        ui->rect(ctx, CaptionBoundary(w, modes - mode) + inset, h * 0.895f + inset,
                 segment - 2 * inset, h * 0.07f - 2 * inset, h * 0.012f,
                 mode == CaptionQuick ? blue : gold);
        for (uint32_t i = 0u; i < modes; ++i)
            CaptionCentered(c, CaptionBoundary(w, modes - i) + segment * 0.5f, y,
                            segment - 3 * inset, mode == i ? ink : white, labels[i]);
    }
    const float reset = w * 0.11f;
    CaptionFrame(c, right - reset, reset, h, stroke);
    CaptionCentered(c, right - reset * 0.5f, y, reset - 4 * stroke, white, "Reset");
    if (!ui->copyDrawList(ctx, c->quads, sizeof(c->quads) / sizeof(c->quads[0]), &c->count))
        c->count = 0u;
}

static void CaptionDraw(Caption *c, LaiueGraphicsDeviceV2 *device)
{
    if (c->count && c->device == device)
        (void)device->submitUi(device, c->quads, c->count);
}
