#pragma once

// The simulation's view of the modding layer (DESIGN.md 6.4).
//
// An interface, and a deliberately tiny one, because the dependency has to point
// the other way: engine/script knows all about the simulation, and the simulation
// knows only that something may want a call once per tick. Anything else a mod
// does reaches the world through the event bus or through the API's own access to
// the registry — neither of which the tick needs to know about.
//
// Non-owning: the application owns the host and outlives the world.

#include "footie/core/time.h"

namespace fb {

class World;

class IModHost {
public:
    virtual ~IModHost() = default;

    // Called from sysScriptTick, at a fixed point in the tick order, so mod
    // timers and per-tick callbacks land in the same place every run.
    virtual void tick(World& world) = 0;

    // How much the AI should want to use the item it is holding, 0..1, as judged
    // by whichever mod defined that item. Returns a negative number when no mod
    // has an opinion, which is the signal to fall back to the engine's own guess —
    // an item without an ai_utility hook should still get used, just less cleverly.
    virtual float itemUtility(World& world, EntityId user, ContentId item) = 0;
};

}  // namespace fb
