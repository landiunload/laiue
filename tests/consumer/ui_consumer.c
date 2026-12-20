#include "mod/module_host.h"
#include "ui/ui_service.h"

#include <stdio.h>

/* The only staged provider is UI. No display, device or application window. */
int main(void)
{
    LaiueModuleHost *owner = NULL;
    LaiueModuleDiagnostic diagnostic;
    const LaiueUiServiceV1 *ui =
        LaiueModuleOpenServiceV1("ui", LAIUE_UI_SERVICE_NAME, LAIUE_UI_SERVICE_ABI_VERSION_1,
                                 sizeof(*ui), &owner, &diagnostic);
    if (!ui)
    {
        fprintf(stderr, "%s\n", diagnostic.message);
        return 1;
    }

    int result = 2;
    void *context = NULL;
    if (LaiueModuleHostLoadedCount(owner) == 1u &&
        ui->contextCreateWithContext(ui->context, &context) && context)
    {
        if (ui->begin(context, 640, 440, 0, 0, 0u, 0u, 0, 0))
        {
            LaiueUiQuadV1 quad;
            uint32_t count = 0u;
            ui->rect(context, 10, 20, 30, 40, 0, 0xff224466u);
            if (ui->copyDrawList(context, &quad, 1u, &count) && count == 1u && quad.rect[0] == 10 &&
                quad.rect[1] == 20 && quad.rect[2] == 40 && quad.rect[3] == 60 &&
                quad.colorRGBA == 0xff224466u)
                result = 0;
        }
        ui->contextDestroy(context);
    }
    LaiueModuleHostDestroy(owner);
    return result;
}
