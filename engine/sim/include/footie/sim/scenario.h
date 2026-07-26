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

// The Phase 2 practice pitch: physics world, a ball, and one controllable
// character per human slot plus a couple of stationary teammates to pass to.
// This is the scene the go/no-go milestone is judged on.
struct BallScene {
    entt::entity ball = entt::null;
    entt::entity player = entt::null;
};

BallScene spawnBallScene(World& w, int humanSlots);

// The Phase 3 practice pitch: the ball scene plus opponents that chase and
// challenge, so tackling, knockback and fence slams have something to happen
// against before the real AI arrives in Phase 4.
BallScene spawnContactScene(World& w, int humanSlots, int opponents = 2);

// A full 5v5 match: four field players and a keeper per side, AI on every slot a
// human is not using, rules running. This is the Phase 4 milestone scene.
BallScene spawnMatchScene(World& w, int humanSlots);

// Puts the ball back on the centre spot, loose and stationary, without touching
// anything else. The practice affordance: recovering from a ball that has ended
// up somewhere useless should not mean restarting the game.
void resetBallToCentre(World& w);

// The ball. Created as a Jolt dynamic body; its control mode decides whether
// Jolt or a trajectory actually drives it.
entt::entity spawnBall(World& w, Vec3 pos);

// A character with the full gameplay component set (controller, possession,
// charge, perfect-pass window). `humanSlot` may be kNoHumanSlot for an
// AI-or-idle character.
entt::entity spawnCharacter(World& w, int humanSlot, Vec3 pos, TeamId team, Role role);

}  // namespace fb
