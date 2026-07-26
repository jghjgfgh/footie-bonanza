#pragma once

// Analytic ball trajectories (DESIGN.md 4.1).
//
// Passes, lobs and shots do not run through the physics solver. They are solved
// once at release and then evaluated as a function of elapsed ticks. That is
// what makes them feel authored rather than incidental: a pass arrives where
// and when it was aimed, every time, which is the foundation the whole
// possession game and the Perfect Pass system sit on.
//
// Jolt takes over only when a trajectory is interrupted — a deflection, a
// bounce off the fence, a keeper parry. The handoff always uses
// trajectoryVelocity() so the ball's motion is continuous across the switch and
// the transition is invisible.
//
// Everything here is a pure function of its inputs, so it is exhaustively
// unit-testable without a World, a registry or a physics system.

#include <cstdint>

#include "footie/core/math.h"
#include "footie/core/time.h"

namespace fb {

enum class TrajectoryKind : std::uint8_t {
    GroundPass,  // straight, constant speed with a slight ease-out
    Lob,         // ballistic arc over a solved apex
    Shot,        // quadratic Bezier, optionally curved
};

struct TrajectoryDef {
    TrajectoryKind kind = TrajectoryKind::GroundPass;
    Vec3 start{};
    Vec3 end{};
    Vec3 control{};                 // Bezier control point; unused for lobs
    float apexHeight = 0.0f;        // lobs only
    TickCount flightTicks = 1;      // always >= 1

    // Elapsed progress in [0,1]. Integer ticks in, so two runs cannot disagree
    // about where the ball is partway through a pass.
    float progress(TickCount elapsed) const {
        if (flightTicks == 0) return 1.0f;
        const float t = static_cast<float>(elapsed) / static_cast<float>(flightTicks);
        return clampf(t, 0.0f, 1.0f);
    }

    bool complete(TickCount elapsed) const { return elapsed >= flightTicks; }
};

static_assert(std::is_trivially_copyable_v<TrajectoryDef>);

// Position at `elapsed` ticks after release.
Vec3 evaluateTrajectory(const TrajectoryDef& def, TickCount elapsed);

// Instantaneous velocity in metres per second. Used for the handoff back to
// Jolt: setting the body's velocity from the curve's own derivative is what
// keeps a deflection from visibly stuttering.
Vec3 trajectoryVelocity(const TrajectoryDef& def, TickCount elapsed);

// --- solvers -------------------------------------------------------------------

// Straight pass along the ground. Flight time follows from distance and speed,
// so a longer pass genuinely takes longer to arrive and can be read by a
// defender.
TrajectoryDef solveGroundPass(Vec3 start, Vec3 target, float speed, float ballRadius);

// Lob over a fixed apex, arriving in roughly `flightSeconds`. Height is solved
// rather than simulated so the arc clears defenders predictably.
TrajectoryDef solveLob(Vec3 start, Vec3 target, float apexHeight, float flightSeconds,
                       float ballRadius);

// Shot at a target point. `curve` in [-1,1] bends the path sideways; 0 is
// straight. Curve authority scales with charge at the call site.
TrajectoryDef solveShot(Vec3 start, Vec3 target, float speed, float curve, float ballRadius);

}  // namespace fb
