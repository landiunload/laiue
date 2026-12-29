#pragma once

#include <stdbool.h>

#define GUARD_ERROR 125
#define GUARD_FORCED 124

typedef struct GuardianMenu
{
    bool confirming;
    bool stopping;
    bool failed;
} GuardianMenu;

typedef enum GuardianCommand
{
    GUARD_WAIT,
    GUARD_EXIT,
    GUARD_CANCEL,
    GUARD_FORCE,
    GUARD_CLOSE
} GuardianCommand;

typedef enum GuardianAction
{
    GUARD_NONE,
    GUARD_MINIMIZE,
    GUARD_REDRAW,
    GUARD_TERMINATE
} GuardianAction;

/* Window close, Escape, repeated exit requests and stale button clicks
 * must never force a quit. Only the explicit second action may do so. */
static inline GuardianAction GuardianSelect(GuardianMenu *menu, GuardianCommand command)
{
    if (menu->stopping)
        return GUARD_NONE;
    if (command == GUARD_CLOSE)
        command = menu->confirming ? GUARD_CANCEL : GUARD_EXIT;

    if (!menu->confirming)
    {
        if (command == GUARD_WAIT)
            return GUARD_MINIMIZE;
        if (command != GUARD_EXIT)
            return GUARD_NONE;
        menu->confirming = true;
        menu->failed = false;
        return GUARD_REDRAW;
    }
    if (command == GUARD_CANCEL)
    {
        menu->confirming = false;
        return GUARD_REDRAW;
    }
    if (command != GUARD_FORCE)
        return GUARD_NONE;
    menu->confirming = false;
    menu->stopping = true;
    return GUARD_TERMINATE;
}

static inline void GuardianFailed(GuardianMenu *menu)
{
    menu->stopping = false;
    menu->confirming = false;
    menu->failed = true;
}
