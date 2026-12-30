#include "logic.h"

#include <stdio.h>

#define CHECK(test)                                                                                \
    do                                                                                             \
    {                                                                                              \
        if (!(test))                                                                               \
        {                                                                                          \
            fprintf(stderr, "live module line %d: %s\n", __LINE__, #test);                         \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

static const LaiueLiveSpecV1 spec = {"sample.logic", "sample.logic", 1u, sizeof(DemoLogic)};

static int TestRejectedBuilds(LaiueLiveModuleV1 *active, DemoState *state)
{
    static const LaiueLiveSpecV1 wrongId = {"other.logic", "sample.logic", 1u, sizeof(DemoLogic)};
    static const LaiueLiveSpecV1 absent = {"sample.logic", "other.service", 1u, sizeof(DemoLogic)};
    LaiueLiveModuleV1 pending = {0};
    LaiueModuleDiagnostic diagnostic = {0};
    CHECK(LaiueLivePrepareV1(&pending, &spec, NULL, "live_b", 0u, &diagnostic) ==
          LAIUE_MODULE_INVALID_ARGUMENT);
    CHECK(diagnostic.status == LAIUE_MODULE_INVALID_ARGUMENT);
    CHECK(LaiueLivePrepareV1(active, &spec, NULL, "live_b", 2u, &diagnostic) == LAIUE_MODULE_BUSY);
    CHECK(diagnostic.status == LAIUE_MODULE_BUSY);
    CHECK(LaiueLivePrepareV1(&pending, &spec, NULL, "live_missing", 2u, &diagnostic) !=
          LAIUE_MODULE_OK);
    CHECK(LaiueLivePrepareV1(&pending, &spec, NULL, "live_abi", 3u, &diagnostic) ==
          LAIUE_MODULE_ABI_MISMATCH);
    CHECK(LaiueLivePrepareV1(&pending, &wrongId, NULL, "live_b", 2u, &diagnostic) !=
          LAIUE_MODULE_OK);
    CHECK(LaiueLivePrepareV1(&pending, &absent, NULL, "live_b", 2u, &diagnostic) !=
          LAIUE_MODULE_OK);
    CHECK(LaiueLivePrepareV1(&pending, &spec, NULL, "live_b", 3u, &diagnostic) != LAIUE_MODULE_OK);
    CHECK(!pending.owner && !pending.service);

    CHECK(LaiueLivePrepareV1(&pending, &spec, NULL, "live_reject", 4u, &diagnostic) ==
          LAIUE_MODULE_OK);
    CHECK(LaiueLiveCommitV1(active, &pending, 1u, state, sizeof(*state)) ==
          LAIUE_MODULE_SERVICE_INVALID);
    CHECK(pending.owner && pending.generation == 4u);
    CHECK(LaiueLiveCloseV1(&pending) == LAIUE_MODULE_OK);

    /* A cancelled build must never become active. */
    CHECK(LaiueLivePrepareV1(&pending, &spec, NULL, "live_b", 2u, NULL) == LAIUE_MODULE_OK);
    CHECK(LaiueLiveCloseV1(&pending) == LAIUE_MODULE_OK);
    CHECK(!pending.owner && !pending.service && active->generation == 1u);
    return 0;
}

int main(void)
{
    DemoState state = {40u, -10};
    LaiueLiveModuleV1 active = {0}, pending = {0};
    for (uint32_t cycle = 0u; cycle < 16u; ++cycle)
    {
        const DemoState before = state;
        CHECK(LaiueLivePrepareV1(&pending, &spec, NULL, "live_a", 1u, NULL) == LAIUE_MODULE_OK);
        CHECK(LaiueLiveCommitV1(&active, &pending, 1u, &state, sizeof(state)) == LAIUE_MODULE_OK);
        CHECK(!pending.owner && !pending.service && active.generation == 1u);
        if (cycle == 0u)
            CHECK(TestRejectedBuilds(&active, &state) == 0);

        const DemoLogic *first = active.service;
        CHECK(first && first->tick);
        first->tick(&state);
        CHECK(state.ticks == before.ticks + 1u && state.position == before.position + 1);
        CHECK(LaiueLivePrepareV1(&pending, &spec, NULL, "live_b", 2u, NULL) == LAIUE_MODULE_OK);
        CHECK(LaiueLiveCommitV1(&active, &pending, 2u, &state, sizeof(state)) ==
              LAIUE_MODULE_SERVICE_INVALID);

        /* An outstanding job may finish against the old table before retrying. */
        LaiueModuleServiceLeaseV1 lease = {0};
        CHECK(LaiueModuleHostAcquireServiceV1(active.owner, "sample.logic", 1u, sizeof(DemoLogic),
                                              &lease) == LAIUE_MODULE_OK);
        CHECK(LaiueLiveCloseV1(&active) == LAIUE_MODULE_IN_USE);
        CHECK(LaiueLiveCommitV1(&active, &pending, 1u, &state, sizeof(state)) ==
              LAIUE_MODULE_IN_USE);
        CHECK(active.service == first && lease.table == first && pending.generation == 2u);
        first->tick(&state);
        CHECK(LaiueModuleHostReleaseServiceV1(active.owner, &lease) == LAIUE_MODULE_OK);
        CHECK(LaiueLiveCommitV1(&active, &pending, 1u, &state, sizeof(state)) == LAIUE_MODULE_OK);
        CHECK(!pending.owner && !pending.service && active.generation == 2u);
        CHECK(state.ticks == before.ticks + 2u && state.position == before.position + 2);

        /* A delayed completion from an older build cannot undo this update. */
        CHECK(LaiueLivePrepareV1(&pending, &spec, NULL, "live_a", 1u, NULL) == LAIUE_MODULE_OK);
        CHECK(LaiueLiveCommitV1(&active, &pending, 1u, &state, sizeof(state)) != LAIUE_MODULE_OK);
        CHECK(active.generation == 2u && pending.generation == 1u);
        CHECK(LaiueLiveCloseV1(&pending) == LAIUE_MODULE_OK);
        const DemoLogic *second = active.service;
        CHECK(second && second->tick);
        second->tick(&state);
        CHECK(state.ticks == before.ticks + 3u && state.position == before.position + 5);
        CHECK(LaiueLiveCloseV1(&active) == LAIUE_MODULE_OK);
        CHECK(!active.owner && !active.service);
    }
    return 0;
}
