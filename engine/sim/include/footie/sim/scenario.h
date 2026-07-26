#pragma once

// Scenario setup helpers.
//
// Phase 1 has no match rules, roster or ball yet, so these build the debug
// scenes that the client renders and the determinism tests replay. Phase 4
// replaces them with real match setup driven by the rules layer; Phase 7 sources
// rosters and arenas from mods.

#include <cstdint>

#include <entt/entt.hpp>

#include "footie/core/event_catalog.h"
#include "footie/sim/world.h"

namespace fb {

// One controllable capsule per local human slot, plus a few AI-less drifting
// capsules so interpolation and the snapshot merge have something to chew on.
// Returns the entity for human slot 0 (the client follows it with the camera).
entt::entity spawnDebugScene(World& w, int humanSlots, int driftingCapsules = 4);

// A capsule that walks a fixed, input-free path. Used by determinism tests: it
// exercises movement, snapshotting and hashing with no input source at all.
entt::entity spawnDriftCapsule(World& w, Vec3 pos, Vec3 velocity);

// A capsule bound to a local human slot.
entt::entity spawnPlayerCapsule(World& w, int humanSlot, Vec3 pos, TeamId team);

}  // namespace fb
