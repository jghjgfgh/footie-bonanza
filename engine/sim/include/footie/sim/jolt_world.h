#pragma once

// Jolt Physics integration (DESIGN.md 4.1, 4.2).
//
// Jolt's role is deliberately narrow. It owns:
//   - the free ball, as a dynamic body (bounces, rolls, deflections)
//   - arena collision geometry
//   - collide-and-slide for kinematic character controllers
//   - shape casts used by ball capture and interception
//
// It does NOT drive characters (they are CharacterVirtual, moved by explicit
// code) and it does not integrate the ball while a pass, lob or shot is in
// flight — those follow analytically solved trajectories. Physics is the
// fallback state, not the authority.
//
// Determinism: the world steps exactly one collision step of TICK_DT, uses a
// single-threaded job system, and creates bodies in a fixed order. Jolt is
// compiled with CROSS_PLATFORM_DETERMINISTIC (see FootieDependencies.cmake).

#include <cstdint>
#include <memory>
#include <vector>

#include "footie/core/math.h"
#include "footie/core/time.h"

namespace JPH {
class PhysicsSystem;
class TempAllocator;
class JobSystem;
class BodyInterface;
class CharacterVirtual;
class Shape;
}  // namespace JPH

namespace fb {

struct ArenaDesc;

// Object layers. Kept tiny: this game has walls, a ball, and characters.
namespace Layers {
inline constexpr std::uint16_t kStatic = 0;
inline constexpr std::uint16_t kMoving = 1;
inline constexpr std::uint16_t kCount = 2;
}  // namespace Layers

// Opaque handle so sim code never includes Jolt headers.
using BodyHandle = std::uint32_t;
inline constexpr BodyHandle kNoBody = 0xFFFFFFFFu;

struct ShapeCastHit {
    bool hit = false;
    float fraction = 1.0f;   // along the sweep, 0..1
    Vec3 position{};
    Vec3 normal{};
    BodyHandle body = kNoBody;
};

// Owns the Jolt world for one match. Constructed with the arena, destroyed with
// the match; Jolt's global registration is refcounted internally so several
// worlds (as tests create) coexist safely.
class JoltWorld {
public:
    JoltWorld();
    ~JoltWorld();

    JoltWorld(const JoltWorld&) = delete;
    JoltWorld& operator=(const JoltWorld&) = delete;

    // Builds static arena collision: floor plus four fence walls.
    void buildArena(const ArenaDesc& arena);

    // Steps exactly one tick. One collision step, fixed dt — never a frame
    // delta (DESIGN.md 3.5 rule 1).
    void step();

    // --- ball body ---------------------------------------------------------
    BodyHandle createBall(Vec3 position, float radius, float restitution, float friction);

    // The ball leaves Jolt's control while a trajectory is scripted, and
    // rejoins it on deflection or when a shot goes loose. Handing control back
    // always sets an explicit velocity derived from the trajectory's derivative
    // so there is no visible hitch at the transition (DESIGN.md 4.1).
    void setBallSimulated(BodyHandle body, bool simulated);
    void teleportBody(BodyHandle body, Vec3 position, Vec3 linearVelocity);

    Vec3 bodyPosition(BodyHandle body) const;
    Vec3 bodyVelocity(BodyHandle body) const;

    // Puts the ball body's motion type back in step with what the simulation
    // believes, without disturbing it when it already agrees. Used after a
    // restore: Jolt's SaveState covers only "properties that can change at
    // runtime", and motion type is not one of them, so a rollback across a pickup
    // or a release leaves a body that the simulation thinks is loose but that Jolt
    // will not integrate — or the reverse.
    void syncBallMotion(BodyHandle body, bool simulated);
    void setGravity(float gravityY);

    // --- character controllers ---------------------------------------------
    BodyHandle createCharacter(Vec3 position, float radius, float height);
    void destroyCharacter(BodyHandle character);

    // Moves a controller by an explicit velocity for one tick, sliding along
    // walls and other characters. Returns true if movement was blocked, which
    // is how a knockback into the fence becomes a fence slam in Phase 3.
    bool moveCharacter(BodyHandle character, Vec3 velocity, bool& hitWall);

    Vec3 characterPosition(BodyHandle character) const;
    void setCharacterPosition(BodyHandle character, Vec3 position);

    // --- queries -------------------------------------------------------------
    // Swept sphere, used by ball flight to find interceptors and walls
    // (DESIGN.md 4.1). Ignores `ignoreBody` so the ball never hits its own
    // carrier on release.
    ShapeCastHit sweepSphere(Vec3 from, Vec3 to, float radius,
                             BodyHandle ignoreBody = kNoBody) const;

    // --- save / restore (DESIGN.md 3.7) --------------------------------------
    // Captures the physics world and every character controller. Jolt provides
    // this for exactly this purpose; rollback would be impossible without it,
    // since body state lives inside Jolt and not in our components.
    void saveState(std::vector<std::uint8_t>& out) const;
    bool restoreState(const std::vector<std::uint8_t>& in);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace fb
