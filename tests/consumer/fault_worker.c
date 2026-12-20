#include "fault_service.h"
#include "mod/worker.h"
#include <string.h>

static uint32_t Handle(const void *service, uint32_t attempt, uint8_t *bytes, uint32_t *size)
{
    const CounterService *counter = service;
    if (*size != 1u)
        return 2u;
    const uint32_t value = counter->next(bytes[0] == '?' && attempt == 1u ? '!' : bytes[0]);
    memcpy(bytes, &value, sizeof(value));
    *size = sizeof(value);
    return 0u;
}

int main(int argc, char **argv)
{
    return LaiueWorkerServeServiceV1(argc, argv, "fault", FAULT_SERVICE, FAULT_ABI,
                                     sizeof(CounterService), Handle);
}
