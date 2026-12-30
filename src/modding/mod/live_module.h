#pragma once

#include "mod/module_host.h"

/* Opt-in SDK helper for trusted, independent native logic. Put this header
 * first in the service table. Each build has an immutable artifact and a
 * strictly increasing generation. accept may run again on retry. It only
 * inspects the application's state, never changes it or retains a pointer. */
typedef struct LaiueLiveServiceV1
{
    uint32_t structSize;
    uint32_t abiVersion;
    uint64_t generation;
    uint32_t(LAIUE_MODULE_CALL *accept)(uint32_t stateVersion, const void *state, uint64_t size);
} LaiueLiveServiceV1;

/* Use one immutable spec object for the lifetime of a series of builds. */
typedef struct LaiueLiveSpecV1
{
    const char *moduleId;
    const char *serviceName;
    uint32_t abiVersion;
    uint32_t minimumSize;
} LaiueLiveSpecV1;

/* Zero-initialize each slot. Single owner, no copies or concurrent access.
 * Borrow service until the next successful commit or close. Use owner for
 * leases only. Any calls/jobs using the table must finish before teardown. */
typedef struct LaiueLiveModuleV1
{
    LaiueModuleHost *owner;
    const void *service;
    const LaiueLiveSpecV1 *spec;
    uint64_t generation;
    uint32_t busy;
} LaiueLiveModuleV1;

/* Also cancels a prepared replacement. A busy or leased slot stays intact. */
static inline LaiueModuleStatus LaiueLiveCloseV1(LaiueLiveModuleV1 *slot)
{
    if (!slot)
        return LAIUE_MODULE_INVALID_ARGUMENT;
    if (slot->busy)
        return LAIUE_MODULE_BUSY;
    if (!slot->owner)
        return LAIUE_MODULE_OK;
    slot->busy = 1u;
    const LaiueModuleStatus status = LaiueModuleHostTryDestroyV1(slot->owner);
    slot->busy = 0u;
    if (status == LAIUE_MODULE_OK)
        *slot = (LaiueLiveModuleV1){0};
    return status;
}

/* Can run off the tick thread with a private empty slot. The module must
 * support independent instances and avoid external effects in lifecycle
 * callbacks. A host per build keeps the current registrations untouched. */
static inline LaiueModuleStatus LaiueLivePrepareV1(LaiueLiveModuleV1 *slot,
                                                   const LaiueLiveSpecV1 *spec,
                                                   const wchar_t *directory, const char *artifact,
                                                   uint64_t generation,
                                                   LaiueModuleDiagnostic *diagnostic)
{
    LaiueModuleDiagnostic local = {0};
    if (!diagnostic)
        diagnostic = &local;
    if (!slot || !spec || !spec->moduleId || !*spec->moduleId ||
        spec->minimumSize < sizeof(LaiueLiveServiceV1) || !generation)
    {
        *diagnostic = (LaiueModuleDiagnostic){LAIUE_MODULE_INVALID_ARGUMENT,
                                              "invalid live module specification or generation"};
        return diagnostic->status;
    }
    if (slot->owner || slot->busy)
    {
        *diagnostic = (LaiueModuleDiagnostic){LAIUE_MODULE_BUSY, "live module slot is occupied"};
        return diagnostic->status;
    }
    slot->busy = 1u;
    LaiueModuleHost *owner = NULL;
    const LaiueLiveServiceV1 *service =
        LaiueModuleOpenServiceAtV1(directory, artifact, spec->serviceName, spec->abiVersion,
                                   spec->minimumSize, &owner, diagnostic);
    if (!service)
    {
        slot->busy = 0u;
        return diagnostic->status;
    }
    if (!LaiueModuleHostIsLoaded(owner, spec->moduleId) || !service->accept ||
        service->generation != generation)
    {
        LaiueModuleHostDestroy(owner);
        slot->busy = 0u;
        *diagnostic = (LaiueModuleDiagnostic){LAIUE_MODULE_SERVICE_INVALID,
                                              "unexpected live module, generation or callback"};
        return diagnostic->status;
    }
    *slot = (LaiueLiveModuleV1){owner, service, spec, generation, 0u};
    return LAIUE_MODULE_OK;
}

/* Between ticks, after handing the candidate to the application thread.
 * Validate the latest state here, even if preparation started much earlier.
 * On failure both slots stay owned by the caller. On success only active
 * remains populated. State must outlive the old module and its resources. */
static inline LaiueModuleStatus LaiueLiveCommitV1(LaiueLiveModuleV1 *active,
                                                  LaiueLiveModuleV1 *candidate,
                                                  uint32_t stateVersion, const void *state,
                                                  uint64_t size)
{
    if (!active || !candidate || active == candidate || (!state && size))
        return LAIUE_MODULE_INVALID_ARGUMENT;
    if (active->busy || candidate->busy)
        return LAIUE_MODULE_BUSY;
    if (!candidate->owner || candidate->generation <= active->generation ||
        (active->owner && active->spec != candidate->spec))
        return LAIUE_MODULE_INVALID_ARGUMENT;

    active->busy = candidate->busy = 1u;
    const LaiueLiveServiceV1 *service = candidate->service;
    LaiueModuleStatus status = LAIUE_MODULE_SERVICE_INVALID;
    if (service->accept(stateVersion, state, size))
        status = active->owner ? LaiueModuleHostTryDestroyV1(active->owner) : LAIUE_MODULE_OK;
    active->busy = candidate->busy = 0u;
    if (status == LAIUE_MODULE_OK)
    {
        *active = *candidate;
        *candidate = (LaiueLiveModuleV1){0};
    }
    return status;
}
