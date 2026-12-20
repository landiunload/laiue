#include "walk_simulation.h"
#include "platform/system.h"

struct WalkSimulation
{
    WalkGameplay *game;
    PlatformThread thread;
    PlatformMutex mutex;
    PlatformConditionVariable work;
    uint32_t ticks;
    bool stopping;
    bool inFlight;
    volatile uint32_t ready;
    bool frameChanged;
    bool failed;
};

static uint32_t Simulate(void *data)
{
    WalkSimulation *sim = data;
    bool configured = false;
    for (;;)
    {
        PlatformMutexLock(&sim->mutex);
        while (!sim->ticks && !sim->stopping)
            PlatformConditionVariableWait(&sim->work, &sim->mutex);
        const uint32_t ticks = sim->ticks;
        sim->ticks = 0u;
        PlatformMutexUnlock(&sim->mutex);
        if (!ticks)
            return 0u;

        /* The physics environment is thread-local. Bind it under the same
         * ownership rules as the step, never during worker startup. */
        if (!configured)
        {
            const LaiuePhysicsServiceV1 *physics = sim->game->physicsContext.service;
            if (physics != NULL)
                physics->configureThread();
            configured = true;
        }
        sim->frameChanged = false;
        sim->failed = false;
        for (uint32_t i = 0; i < ticks; ++i)
        {
            WalkGameplayStepResult step;
            if (WalkGameplayStep(sim->game, &step) != WALK_GAMEPLAY_OK)
            {
                sim->failed = true;
                break;
            }
            for (unsigned axis = 0; axis < 3u; ++axis)
                sim->frameChanged |= step.rebase.providerFrameShift[axis] != 0;
        }
        PlatformAtomicStoreU32Release(&sim->ready, 1u);
    }
}

WalkSimulation *WalkSimulationCreate(WalkGameplay *game)
{
    if (!game)
        return NULL;
    WalkSimulation *sim = PlatformAllocate(sizeof(*sim), true);
    if (!sim)
        return NULL;
    sim->game = game;
    if (PlatformMutexInitialize(&sim->mutex))
    {
        if (PlatformConditionVariableInitialize(&sim->work))
        {
            if (PlatformThreadStart(&sim->thread, Simulate, sim))
                return sim;
            PlatformConditionVariableDestroy(&sim->work);
        }
        PlatformMutexDestroy(&sim->mutex);
    }
    PlatformFree(sim);
    return NULL;
}

bool WalkSimulationStart(WalkSimulation *sim, uint32_t ticks)
{
    if (!sim || sim->inFlight || ticks == 0u || ticks > 8u)
        return false;
    sim->inFlight = true;
    PlatformAtomicStoreU32Release(&sim->ready, 0u);
    PlatformMutexLock(&sim->mutex);
    sim->ticks = ticks;
    PlatformConditionVariableWakeOne(&sim->work);
    PlatformMutexUnlock(&sim->mutex);
    return true;
}

bool WalkSimulationPoll(WalkSimulation *sim, bool *frameChanged, bool *failed)
{
    if (!frameChanged || !failed)
        return false;
    *frameChanged = false;
    *failed = false;
    if (!sim || !sim->inFlight)
        return true;
    if (!PlatformAtomicLoadU32Acquire(&sim->ready))
        return false;
    sim->inFlight = false;
    *frameChanged = sim->frameChanged;
    *failed = sim->failed;
    return true;
}

void WalkSimulationDestroy(WalkSimulation *sim)
{
    if (!sim)
        return;
    PlatformMutexLock(&sim->mutex);
    sim->stopping = true;
    PlatformConditionVariableWakeOne(&sim->work);
    PlatformMutexUnlock(&sim->mutex);
    PlatformThreadJoin(&sim->thread);
    PlatformConditionVariableDestroy(&sim->work);
    PlatformMutexDestroy(&sim->mutex);
    PlatformFree(sim);
}
