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

#include <cstdint>
#include <span>
#include <vector>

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

    // --- rollback (DESIGN.md 3.7, 6.10) --------------------------------------
    // Mods hold simulation state, so a snapshot that skipped it would restore a
    // world where the fence remembers being shocked twelve times and the mod that
    // shocked it remembers eleven. The Lua VMs themselves are never snapshotted —
    // that is neither tractable nor necessary — only the host-owned
    // `strikers.state` table, which the API already restricts to plain data inside
    // a fixed budget precisely so that this is a bounded copy.
    virtual void saveModState(std::vector<std::uint8_t>& out) const = 0;
    virtual bool restoreModState(std::span<const std::uint8_t> bytes) = 0;

    // Mixed into the world's state hash, so a mod that diverges is caught by the
    // same tripwire as everything else rather than silently playing two matches.
    virtual std::uint64_t modStateHash() const = 0;
};

}  // namespace fb
