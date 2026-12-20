#include "mod/service.h"
#include "numeric/decimal_service.h"
#include <string.h>

static uint32_t Parse(const void *table, uint32_t attempt, uint8_t *bytes, uint32_t *size)
{
    (void)attempt;
    const LaiueDecimalServiceV1 *decimal = table;
    int64_t value;
    if (!decimal->tryParseI64((const char *)bytes, *size, 2u, &value))
        return 1u;
    memcpy(bytes, &value, sizeof(value));
    *size = sizeof(value);
    return 0u;
}

const LaiueServiceSpecV1 amounts = {.moduleName = "numeric",
                                    .serviceName = LAIUE_DECIMAL_SERVICE_NAME,
                                    .abiVersion = LAIUE_DECIMAL_SERVICE_ABI_VERSION_1,
                                    .minimumSize = sizeof(LaiueDecimalServiceV1),
                                    .handle = Parse};
