#pragma once

#include "graphics/graphics_device_v2.h"
#include "mod/module_host.h"
#include "ui/ui_service.h"

typedef struct Caption
{
    const LaiueUiServiceV1 *ui;
    void *context;
    const uint8_t *atlas;
    LaiueGraphicsDeviceV2 *device;
    int32_t width, height;
    uint32_t pathCount, smoothCount, count;
    LaiueUiQuadV1 quads[80];
} Caption;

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

static void CaptionPrepare(Caption *c, LaiueGraphicsDeviceV2 *device, int32_t width, int32_t height,
                           uint32_t pathCount, uint32_t smoothCount)
{
    /* A moving marker doesn't change any of the text or the font atlas. */
    if (c->count && c->device == device && c->width == width && c->height == height &&
        c->pathCount == pathCount && c->smoothCount == smoothCount)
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

    const float w = (float)width, h = (float)height, em = ui->textWidthUtf8(ctx, "M");
    const float left = w * 0.055f, right = w - left, top = h * 0.06f - em * 0.7f;
    const uint32_t white = 0xfffff7edu;
    char a[22], b[22];
    const char *cells = CaptionLabel(a, pathCount, "cell");
    const char *points = CaptionLabel(b, smoothCount, "waypoint");
    const float x2 = right - ui->textWidthUtf8(ctx, points);
    const float x1 = x2 - em * 1.6f - ui->textWidthUtf8(ctx, cells);
    if (x1 >= left)
    {
        ui->textUtf8(ctx, x1, top, 0xffffd477u, cells);
        ui->textUtf8(ctx, x2, top, 0xff77daffu, points);
    }
    const char *title = "laiue  /  Route";
    if (x1 < left || left + ui->textWidthUtf8(ctx, title) + em < x1)
        ui->textUtf8(ctx, left, top, white, title);

    const float bottom = h * 0.93f, y = bottom - em * 0.7f;
    const char *hint = "Tap the map to move the flag";
    if (left + ui->textWidthUtf8(ctx, hint) + em < w * 0.80f)
        ui->textUtf8(ctx, left, y, 0xffeadac1u, hint);
    const float reset = ui->textWidthUtf8(ctx, "Reset");
    const float half = reset + em > w * 0.11f ? (reset + em) * 0.5f : w * 0.055f;
    const float center = right - half, radius = h * 0.016f;
    const float stroke = 1.0f + h * 0.001f;
    ui->rect(ctx, center - half, bottom - h * 0.035f, 2 * half, h * 0.07f, radius, 0xffbc8150u);
    ui->rect(ctx, center - half + stroke, bottom - h * 0.035f + stroke, 2 * (half - stroke),
             h * 0.07f - 2 * stroke, radius - stroke, 0xff472f19u);
    ui->textUtf8(ctx, center - reset * 0.5f, y, white, "Reset");
    if (!ui->copyDrawList(ctx, c->quads, sizeof(c->quads) / sizeof(c->quads[0]), &c->count))
        c->count = 0u;
}

static void CaptionDraw(Caption *c, LaiueGraphicsDeviceV2 *device)
{
    if (c->count && c->device == device)
        (void)device->submitUi(device, c->quads, c->count);
}
