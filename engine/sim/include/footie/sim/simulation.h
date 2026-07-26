#pragma once

// Drives one simulation tick.
//
// Separated from World so that the tick order is owned in exactly one place and
// so tests can construct a World, run a precise number of ticks, and compare
// state hashes without any of the host application around it.

#include <cstdint>

#include "footie/core/time.h"
#include "footie/sim/world.h"

namespace fb {

class Simulation {
public:
    explicit Simulation(std::uint64_t seed) : world_(seed) {}

    // Advances exactly one 60 Hz tick. Takes no delta time by design: nothing
    // below this call may know how long the last frame took (DESIGN.md 3.5).
    void tick();

    void runTicks(TickCount count) {
        for (TickCount i = 0; i < count; ++i) tick();
    }

    World& world() { return world_; }
    const World& world() const { return world_; }

    Tick currentTick() const { return world_.tick; }

private:
    World world_;
};

}  // namespace fb
