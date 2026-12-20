#pragma once

#include "walk_gameplay.h"

/* A single producer transfers exclusive access to a stable-address game for
 * one batch of fixed ticks. Only the producer calls these functions. */
typedef struct WalkSimulation WalkSimulation;

WalkSimulation *WalkSimulationCreate(WalkGameplay *game);
/* Never touch game after a successful Start until Poll returns true. */
bool WalkSimulationStart(WalkSimulation *simulation, uint32_t ticks);
/* Returns immediately. An idle or absent worker reports no changes.
 * A completed batch is consumed exactly once, including failures. */
bool WalkSimulationPoll(WalkSimulation *simulation, bool *frameChanged, bool *failed);
/* Joins the worker before returning ownership. May wait for a provider. */
void WalkSimulationDestroy(WalkSimulation *simulation);
