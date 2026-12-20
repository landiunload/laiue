/* Time the simulation part of a headless UI frame. Both paths use the real
 * Walk fixed step and the same inputs. Only the stall case injects a delay.
 * frame_ns ends when UI work may resume; total_ns includes waiting for the
 * completed batch. Spin-polling here measures completion, not a game loop. */
#include "walk_simulation.h"
#include "walk_physics_binding.h"
#include "numeric/numeric_service.h"
#include "physics/numeric_provider.h"
#include "platform/system.h"
#include "test_runtime.h"

#include <string.h>

static bool delayNextStep;

static bool Step(VoxelRagdoll *ragdoll, const VoxelCollisionSource *collision,
                 const VoxelRigidStepSettings *rigid, const VoxelRagdollSettings *settings,
                 void *scratch, uint32_t bytes, const VoxelRigidStepOptions *options)
{
    if (delayNextStep)
    {
        delayNextStep = false;
        PlatformSleepMilliseconds(32u);
    }
    return VoxelRagdollStep(ragdoll, collision, rigid, settings, scratch, bytes, options);
}

static void Require(bool ok)
{
    if (!ok)
    {
        LaiueTestRuntimeWrite("Walk simulation benchmark failed\n");
        LaiueTestRuntimeExit(1);
    }
}

static void Number(uint64_t value)
{
    char text[22];
    uint32_t i = sizeof(text) - 1u;
    text[i] = '\0';
    do
    {
        text[--i] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value);
    text[--i] = ',';
    LaiueTestRuntimeWrite(text + i);
}

static uint64_t CheckPose(const WalkGameplay *game, uint64_t hash)
{
    for (uint32_t i = 0u; i < game->ragdoll.bodyCount; ++i)
    {
        const VoxelRigidBody *body = &game->ragdoll.bodies[i];
        double pose[7];
        Require(WalkBodyLocalPosition(&game->physicsContext, body, pose));
        memcpy(pose + 3, body->orientation, sizeof(body->orientation));
        const unsigned char *bytes = (const unsigned char *)pose;
        for (size_t j = 0u; j < sizeof(pose); ++j)
            hash = (hash ^ bytes[j]) * UINT64_C(1099511628211);
    }
    return hash;
}

static uint64_t Measure(bool background, uint32_t ticks, uint32_t rounds, bool stall)
{
    static WalkGameplay game;
    const WalkGameplayServices services = {.physics = &linkedWalkPhysicsService,
                                           .physicsSize = sizeof(linkedWalkPhysicsService)};
    WalkGameplayConfig config;
    WalkGameplayConfigDefault(&config);
    config.requiredCapabilities = WALK_GAMEPLAY_CAP_RAGDOLL;
    Require(WalkGameplayInit(&game, &services, &config) == WALK_GAMEPLAY_OK);
    WalkSimulation *worker = background ? WalkSimulationCreate(&game) : NULL;
    Require(!background || worker != NULL);
    uint64_t frameNs = 0u, totalNs = 0u, worstNs = 0u, checksum = 0u;
    for (uint32_t round = 0u; round <= rounds; ++round)
    {
        WalkGameplayInput input = {.forward = 1.0, .sprint = ticks > 1u};
        Require(WalkGameplaySubmitInput(&game, &input) == WALK_GAMEPLAY_OK);
        delayNextStep = stall;
        const uint64_t start = PlatformMonotonicNanoseconds();
        if (worker)
            Require(WalkSimulationStart(worker, ticks));
        else
            for (uint32_t tick = 0u; tick < ticks; ++tick)
            {
                WalkGameplayStepResult step;
                Require(WalkGameplayStep(&game, &step) == WALK_GAMEPLAY_OK);
            }
        const uint64_t frame = PlatformMonotonicNanoseconds() - start;
        uint64_t total = frame;
        if (worker)
        {
            bool changed, failed;
            while (!WalkSimulationPoll(worker, &changed, &failed))
                PlatformCpuRelax();
            total = PlatformMonotonicNanoseconds() - start;
            Require(!failed && !changed);
        }
        Require(!delayNextStep && game.tick == ((uint64_t)round + 1u) * ticks);
        checksum = CheckPose(&game, checksum);
        if (round == 0u)
            continue; /* Warm up the worker and both physics paths. */
        frameNs += frame;
        totalNs += total;
        if (frame > worstNs)
            worstNs = frame;
    }
    WalkSimulationDestroy(worker);
    WalkGameplayRelease(&game);
    LaiueTestRuntimeWrite(background ? "walk_simulation,async" : "walk_simulation,sync");
    Number(ticks);
    Number(stall ? 32u : 0u);
    Number(rounds);
    Number(frameNs);
    Number(worstNs);
    Number(totalNs);
    Number(checksum);
    LaiueTestRuntimeWrite("\n");
    return checksum;
}

static void Compare(uint32_t ticks, uint32_t rounds, bool stall)
{
    const uint64_t expected = Measure(false, ticks, rounds, stall);
    Require(Measure(true, ticks, rounds, stall) == expected);
}

LAIUE_TEST_ENTRY(WalkSimulationBenchmarkEntryPoint)
{
    PhysicsSetNumericService(LaiueNumericGetStaticServiceV1());
    Require(BindLinkedWalkPhysics());
    linkedWalkPhysicsService.ragdollStep = Step;
    LaiueTestRuntimeWrite(
        "benchmark,mode,ticks,stall_ms,rounds,frame_ns,worst_frame_ns,total_ns,checksum\n");
    Compare(1u, 64u, false);
    Compare(8u, 16u, false);
    Compare(1u, 3u, true);
    LAIUE_TEST_SUCCESS();
}
