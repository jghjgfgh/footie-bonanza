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
};

}  // namespace fb
