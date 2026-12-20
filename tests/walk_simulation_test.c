#include "walk_simulation.h"
#include "platform/system.h"
#include "test_runtime.h"

/* A provider that cannot finish its first tick until the owner has handled
 * UI work. No dependency on how quickly the scheduler starts either thread. */
static WalkGameplay game;
static volatile uint32_t gate;
static uint32_t configurations;

static void Expect(bool ok, const char *message)
{
    if (!ok)
    {
        LaiueTestRuntimeWrite(message);
        LaiueTestRuntimeWrite("\n");
        LaiueTestRuntimeExit(1);
    }
}

static void Await(uint32_t value)
{
    const uint64_t deadline = PlatformMonotonicMilliseconds() + 5000u;
    while (PlatformAtomicLoadU32Acquire(&gate) != value)
    {
        Expect(PlatformMonotonicMilliseconds() < deadline, "provider barrier timed out");
        PlatformSleepMilliseconds(1u);
    }
}

static void Configure(void)
{
    ++configurations;
}

/* This target substitutes only the fixed step. The actual worker owns
 * dispatch, configuration, publication, failure handling and shutdown. */
WalkGameplayStatus WalkGameplayStep(WalkGameplay *session, WalkGameplayStepResult *out)
{
    Expect(session == &game && configurations == 1u, "configure before stepping the same game");
    ++session->tick;
    *out = (WalkGameplayStepResult){.tick = session->tick};
    switch (session->tick)
    {
    case 1u:
        PlatformAtomicStoreU32Release(&gate, 1u);
        Await(2u);
        break;
    case 2u:
        out->rebase.providerFrameShift[2] = -64;
        out->rebase.changed = true;
        break;
    case 8u:
        PlatformAtomicStoreU32Release(&gate, 3u);
        break;
    case 9u:
        out->rebase.localBlockShift[0] = 64;
        out->rebase.changed = true;
        break;
    case 12u:
        return WALK_GAMEPLAY_PROVIDER_FAILURE;
    }
    return WALK_GAMEPLAY_OK;
}

static void Finish(WalkSimulation *worker, uint64_t tick, bool expectedChange, bool expectedFailure)
{
    bool changed, failed;
    const uint64_t deadline = PlatformMonotonicMilliseconds() + 5000u;
    while (!WalkSimulationPoll(worker, &changed, &failed))
    {
        Expect(PlatformMonotonicMilliseconds() < deadline, "simulation batch timed out");
        PlatformSleepMilliseconds(1u);
    }
    Expect(game.tick == tick && changed == expectedChange && failed == expectedFailure,
           "poll must publish the exact committed ticks and batch result");
    Expect(WalkSimulationPoll(worker, &changed, &failed) && !changed && !failed,
           "an idle poll cannot replay a consumed result");
}

LAIUE_TEST_ENTRY(WalkSimulationTestEntryPoint)
{
    static const LaiuePhysicsServiceV1 physics = {.configureThread = Configure};
    game.physicsContext.service = &physics;
    bool changed = true, failed = true;
    Expect(!WalkSimulationCreate(NULL) && !WalkSimulationStart(NULL, 1u) &&
               WalkSimulationPoll(NULL, &changed, &failed) && !changed && !failed,
           "missing worker leaves the caller in control");
    WalkSimulationDestroy(NULL);

    WalkSimulation *worker = WalkSimulationCreate(&game);
    Expect(worker && !WalkSimulationStart(worker, 0u) && !WalkSimulationStart(worker, 9u),
           "reject empty and oversized batches");
    Expect(WalkSimulationStart(worker, 8u), "accept a full batch");
    Await(1u);
    for (unsigned i = 0u; i < 1000u; ++i)
        Expect(!WalkSimulationPoll(worker, &changed, &failed) && !WalkSimulationStart(worker, 1u),
               "UI can poll without waiting for the stalled step or queuing extra work");
    PlatformAtomicStoreU32Release(&gate, 2u);
    Await(3u);
    Expect(!WalkSimulationPoll(worker, NULL, &failed) && !WalkSimulationStart(worker, 1u),
           "only a valid poll can take ownership back");
    Finish(worker, 8u, true, false);
    Expect(WalkSimulationStart(worker, 1u), "accept a single tick");
    Finish(worker, 9u, false, false);
    Expect(WalkSimulationStart(worker, 8u), "dispatch a failing batch");
    Finish(worker, 12u, false, true);
    WalkSimulationDestroy(worker);

    game.physicsContext.service = NULL;
    worker = WalkSimulationCreate(&game);
    Expect(worker && WalkSimulationStart(worker, 8u), "dispatch without physics");
    WalkSimulationDestroy(worker);
    Expect(game.tick == 20u && configurations == 1u, "destroy joins outstanding work");
    LAIUE_TEST_SUCCESS();
}
