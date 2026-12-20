#include "fault_service.h"
#include "mod/service.h"
#include "mod/application.h"
#include <string.h>

static uint32_t Count(const void *table, uint32_t attempt, uint8_t *bytes, uint32_t *size)
{
    const CounterService *counter = table;
    if (attempt != 1u || *size != 1u)
        return 2u;
    if (bytes[0] == 'h')
        LaiueApplicationSleepMilliseconds(10000u);
    if (bytes[0] == '+')
    {
        *size = LAIUE_WORKER_CAPACITY + 1u;
        return 0u;
    }
    const uint32_t value = counter->next(bytes[0]);
    memcpy(bytes, &value, sizeof(value));
    *size = sizeof(value);
    return 0u;
}

const LaiueServiceSpecV1 counter = {.moduleName = "fault",
                                    .serviceName = FAULT_SERVICE,
                                    .abiVersion = 1u,
                                    .minimumSize = sizeof(CounterService),
                                    .handle = Count};
