#include "footie/core/det_math.h"
#include "footie/sim/ball_trajectory.h"

#include <algorithm>

namespace fb {
namespace {

// Ground passes ease out slightly over their flight. A perfectly constant-speed
// pass reads as mechanical; a small decay suggests the ball losing pace to the
// turf without making arrival time hard to judge.
constexpr float kGroundPassEase = 1.15f;

float easeOut(float t, float exponent) {
    return 1.0f - detPow(1.0f - t, exponent);
}

float easeOutDerivative(float t, float exponent) {
    return exponent * detPow(1.0f - t, exponent - 1.0f);
}

TickCount ticksForDistance(float distance, float speed) {
    if (speed <= 0.01f) return 1;
    const float seconds = distance / speed;
    const TickCount ticks = secondsToTicks(static_cast<double>(seconds));
    return std::max<TickCount>(ticks, 1u);
}

}  // namespace

Vec3 evaluateTrajectory(const TrajectoryDef& def, TickCount elapsed) {
    const float t = def.progress(elapsed);

    switch (def.kind) {
        case TrajectoryKind::GroundPass: {
            const float eased = easeOut(t, kGroundPassEase);
            return lerp(def.start, def.end, eased);
        }

        case TrajectoryKind::Lob: {
            // Horizontal motion is linear; height is a parabola peaking at the
            // midpoint. 4*h*t*(1-t) is zero at both ends and h at t = 0.5.
            Vec3 pos = lerp(def.start, def.end, t);
            pos.y += 4.0f * def.apexHeight * t * (1.0f - t);
            return pos;
        }

        case TrajectoryKind::Shot: {
            // Quadratic Bezier. With control at the midpoint this is a straight
            // line, so the same code path serves curved and uncurved shots.
            const float inv = 1.0f - t;
            return def.start * (inv * inv) + def.control * (2.0f * inv * t) + def.end * (t * t);
        }
    }
    return def.end;
}

Vec3 trajectoryVelocity(const TrajectoryDef& def, TickCount elapsed) {
    const float t = def.progress(elapsed);
    // Converts d(position)/d(t) into metres per second.
    const float perSecond = static_cast<float>(kTicksPerSecond) /
                            static_cast<float>(std::max<TickCount>(def.flightTicks, 1u));

    switch (def.kind) {
        case TrajectoryKind::GroundPass: {
            const Vec3 delta = def.end - def.start;
            return delta * (easeOutDerivative(t, kGroundPassEase) * perSecond);
        }

        case TrajectoryKind::Lob: {
            Vec3 velocity = (def.end - def.start) * perSecond;
            // d/dt of 4*h*t*(1-t) is 4*h*(1-2t).
            velocity.y += 4.0f * def.apexHeight * (1.0f - 2.0f * t) * perSecond;
            return velocity;
        }

        case TrajectoryKind::Shot: {
            const float inv = 1.0f - t;
            const Vec3 derivative = (def.control - def.start) * (2.0f * inv) +
                                    (def.end - def.control) * (2.0f * t);
            return derivative * perSecond;
        }
    }
    return Vec3{};
}

TrajectoryDef solveGroundPass(Vec3 start, Vec3 target, float speed, float ballRadius) {
    TrajectoryDef def;
    def.kind = TrajectoryKind::GroundPass;
    // Both ends sit at rolling height, so a ground pass never dips into the
    // pitch or floats above it.
    def.start = Vec3{start.x, ballRadius, start.z};
    def.end = Vec3{target.x, ballRadius, target.z};
    def.flightTicks = ticksForDistance(distance(def.start, def.end), speed);
    def.control = (def.start + def.end) * 0.5f;
    return def;
}

TrajectoryDef solveLob(Vec3 start, Vec3 target, float apexHeight, float flightSeconds,
                       float ballRadius) {
    TrajectoryDef def;
    def.kind = TrajectoryKind::Lob;
    def.start = Vec3{start.x, std::max(start.y, ballRadius), start.z};
    def.end = Vec3{target.x, ballRadius, target.z};

    // Longer lobs get proportionally more hang time and height, so a short dink
    // and a cross-pitch ball do not share one flat arc.
    const float span = distance(def.start.xz(), def.end.xz());
    const float scale = clampf(span / 15.0f, 0.5f, 2.0f);
    def.apexHeight = apexHeight * scale;
    def.flightTicks = std::max<TickCount>(secondsToTicks(flightSeconds * scale), 1u);
    def.control = (def.start + def.end) * 0.5f;
    return def;
}

TrajectoryDef solveShot(Vec3 start, Vec3 target, float speed, float curve, float ballRadius) {
    TrajectoryDef def;
    def.kind = TrajectoryKind::Shot;
    def.start = Vec3{start.x, std::max(start.y, ballRadius), start.z};
    def.end = target;
    def.flightTicks = ticksForDistance(distance(def.start, def.end), speed);

    Vec3 midpoint = (def.start + def.end) * 0.5f;

    // Bend the control point perpendicular to the shot, in the horizontal
    // plane. Zero curve leaves it at the midpoint, which degenerates the Bezier
    // into a straight line.
    const Vec3 along = def.end - def.start;
    const Vec3 sideways = normalized(Vec3{-along.z, 0.0f, along.x});
    const float bend = curve * length(along) * 0.25f;
    midpoint += sideways * bend;

    def.control = midpoint;
    return def;
}

}  // namespace fb
