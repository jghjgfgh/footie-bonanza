#include <doctest/doctest.h>

#include <cmath>

#include "footie/sim/ball_trajectory.h"

using namespace fb;

namespace {
constexpr float kRadius = 0.22f;
}

TEST_CASE("a ground pass starts at the passer and arrives at the target") {
    // The core promise of scripted trajectories: a pass goes where it was
    // aimed. Everything in the possession game depends on this being exact.
    const Vec3 start{0.0f, 0.0f, 0.0f};
    const Vec3 target{10.0f, 0.0f, 5.0f};
    const TrajectoryDef def = solveGroundPass(start, target, 18.0f, kRadius);

    const Vec3 atStart = evaluateTrajectory(def, 0);
    CHECK(atStart.x == doctest::Approx(0.0f));
    CHECK(atStart.z == doctest::Approx(0.0f));

    const Vec3 atEnd = evaluateTrajectory(def, def.flightTicks);
    CHECK(atEnd.x == doctest::Approx(10.0f));
    CHECK(atEnd.z == doctest::Approx(5.0f));
}

TEST_CASE("a ground pass stays at rolling height throughout") {
    const TrajectoryDef def =
        solveGroundPass(Vec3{0.0f, 1.4f, 0.0f}, Vec3{12.0f, 0.0f, 0.0f}, 18.0f, kRadius);

    for (TickCount t = 0; t <= def.flightTicks; ++t) {
        CAPTURE(t);
        CHECK(evaluateTrajectory(def, t).y == doctest::Approx(kRadius));
    }
}

TEST_CASE("a longer pass takes longer at the same speed") {
    const TrajectoryDef shortPass =
        solveGroundPass(Vec3{}, Vec3{5.0f, 0.0f, 0.0f}, 18.0f, kRadius);
    const TrajectoryDef longPass =
        solveGroundPass(Vec3{}, Vec3{25.0f, 0.0f, 0.0f}, 18.0f, kRadius);

    CHECK(longPass.flightTicks > shortPass.flightTicks);
}

TEST_CASE("a faster pass arrives sooner") {
    const TrajectoryDef slow = solveGroundPass(Vec3{}, Vec3{20.0f, 0.0f, 0.0f}, 10.0f, kRadius);
    const TrajectoryDef fast = solveGroundPass(Vec3{}, Vec3{20.0f, 0.0f, 0.0f}, 30.0f, kRadius);
    CHECK(fast.flightTicks < slow.flightTicks);
}

TEST_CASE("ground pass progress is monotonic") {
    // A pass that ever moves backwards would break interception sweeps, which
    // assume the ball advances along its path each tick.
    const TrajectoryDef def = solveGroundPass(Vec3{}, Vec3{20.0f, 0.0f, 0.0f}, 18.0f, kRadius);

    float previous = -1.0f;
    for (TickCount t = 0; t <= def.flightTicks; ++t) {
        const float x = evaluateTrajectory(def, t).x;
        CAPTURE(t);
        REQUIRE(x >= previous);
        previous = x;
    }
}

TEST_CASE("a lob peaks near its midpoint and lands on target") {
    const TrajectoryDef def =
        solveLob(Vec3{}, Vec3{15.0f, 0.0f, 0.0f}, 3.2f, 0.9f, kRadius);

    const Vec3 landing = evaluateTrajectory(def, def.flightTicks);
    CHECK(landing.x == doctest::Approx(15.0f));
    CHECK(landing.y == doctest::Approx(kRadius));

    // Highest point should be at the middle of the flight.
    float best = -1.0f;
    TickCount bestTick = 0;
    for (TickCount t = 0; t <= def.flightTicks; ++t) {
        const float y = evaluateTrajectory(def, t).y;
        if (y > best) {
            best = y;
            bestTick = t;
        }
    }
    CHECK(best > 1.0f);
    CHECK(std::abs(static_cast<int>(bestTick) - static_cast<int>(def.flightTicks) / 2) <= 1);
}

TEST_CASE("a lob clears head height in the middle of its flight") {
    // The point of a lob is to go over a defender; if it does not clear a
    // standing character it is just a slow pass.
    const TrajectoryDef def =
        solveLob(Vec3{}, Vec3{15.0f, 0.0f, 0.0f}, 3.2f, 0.9f, kRadius);
    CHECK(evaluateTrajectory(def, def.flightTicks / 2).y > 1.8f);
}

TEST_CASE("longer lobs hang longer and fly higher") {
    const TrajectoryDef dink = solveLob(Vec3{}, Vec3{5.0f, 0.0f, 0.0f}, 3.2f, 0.9f, kRadius);
    const TrajectoryDef cross = solveLob(Vec3{}, Vec3{30.0f, 0.0f, 0.0f}, 3.2f, 0.9f, kRadius);

    CHECK(cross.flightTicks > dink.flightTicks);
    CHECK(cross.apexHeight > dink.apexHeight);
}

TEST_CASE("an uncurved shot travels in a straight line") {
    const Vec3 start{0.0f, 0.0f, 0.0f};
    const Vec3 target{20.0f, 1.0f, 0.0f};
    const TrajectoryDef def = solveShot(start, target, 30.0f, 0.0f, kRadius);

    for (TickCount t = 0; t <= def.flightTicks; ++t) {
        const Vec3 pos = evaluateTrajectory(def, t);
        CAPTURE(t);
        // No sideways deviation without curve.
        CHECK(pos.z == doctest::Approx(0.0f).epsilon(0.001));
    }
    CHECK(evaluateTrajectory(def, def.flightTicks).x == doctest::Approx(20.0f));
}

TEST_CASE("a curved shot bends sideways but still hits the target") {
    const TrajectoryDef def =
        solveShot(Vec3{}, Vec3{20.0f, 1.0f, 0.0f}, 30.0f, 1.0f, kRadius);

    const Vec3 middle = evaluateTrajectory(def, def.flightTicks / 2);
    CHECK(std::abs(middle.z) > 1.0f);  // genuinely bent

    const Vec3 landing = evaluateTrajectory(def, def.flightTicks);
    CHECK(landing.x == doctest::Approx(20.0f));
    CHECK(landing.z == doctest::Approx(0.0f).epsilon(0.001));
}

TEST_CASE("curve direction follows the sign") {
    const TrajectoryDef left = solveShot(Vec3{}, Vec3{20.0f, 1.0f, 0.0f}, 30.0f, 1.0f, kRadius);
    const TrajectoryDef right = solveShot(Vec3{}, Vec3{20.0f, 1.0f, 0.0f}, 30.0f, -1.0f, kRadius);

    const float leftZ = evaluateTrajectory(left, left.flightTicks / 2).z;
    const float rightZ = evaluateTrajectory(right, right.flightTicks / 2).z;
    CHECK(leftZ * rightZ < 0.0f);
}

TEST_CASE("velocity is continuous with position") {
    // This is the property the Jolt handoff relies on: when a trajectory is
    // interrupted, the body inherits the curve's own derivative and the ball
    // does not visibly stutter. Compare the analytic derivative against a
    // finite difference of the evaluated positions.
    const TrajectoryDef defs[] = {
        solveGroundPass(Vec3{}, Vec3{18.0f, 0.0f, 4.0f}, 18.0f, kRadius),
        solveLob(Vec3{}, Vec3{15.0f, 0.0f, -6.0f}, 3.2f, 0.9f, kRadius),
        solveShot(Vec3{}, Vec3{22.0f, 1.2f, 3.0f}, 30.0f, 0.6f, kRadius),
    };

    for (const TrajectoryDef& def : defs) {
        for (TickCount t = 1; t + 1 < def.flightTicks; ++t) {
            const Vec3 before = evaluateTrajectory(def, t - 1);
            const Vec3 after = evaluateTrajectory(def, t + 1);
            const Vec3 finiteDiff = (after - before) * (static_cast<float>(kTicksPerSecond) / 2.0f);
            const Vec3 analytic = trajectoryVelocity(def, t);

            CAPTURE(static_cast<int>(def.kind));
            CAPTURE(t);
            // Loose tolerance: the finite difference is itself approximate.
            CHECK(length(finiteDiff - analytic) < 0.06f * std::max(1.0f, length(analytic)));
        }
    }
}

TEST_CASE("velocity points along the direction of travel") {
    const TrajectoryDef def = solveGroundPass(Vec3{}, Vec3{20.0f, 0.0f, 0.0f}, 18.0f, kRadius);
    const Vec3 velocity = trajectoryVelocity(def, 0);
    CHECK(velocity.x > 0.0f);
    CHECK(length(velocity) > 1.0f);
}

TEST_CASE("a lob's vertical velocity flips sign over the apex") {
    const TrajectoryDef def = solveLob(Vec3{}, Vec3{15.0f, 0.0f, 0.0f}, 3.2f, 0.9f, kRadius);
    CHECK(trajectoryVelocity(def, 0).y > 0.0f);
    CHECK(trajectoryVelocity(def, def.flightTicks).y < 0.0f);
}

TEST_CASE("evaluation past the end clamps to the target") {
    // Flight can overrun by a tick when a trap resolves late; the ball must sit
    // on the target rather than shooting past it.
    const TrajectoryDef def = solveGroundPass(Vec3{}, Vec3{10.0f, 0.0f, 0.0f}, 18.0f, kRadius);
    const Vec3 wayPast = evaluateTrajectory(def, def.flightTicks + 500);
    CHECK(wayPast.x == doctest::Approx(10.0f));
    CHECK(def.complete(def.flightTicks));
}

TEST_CASE("degenerate inputs do not produce NaN or a zero-tick flight") {
    // A pass to your own feet is a real input; it must not divide by zero.
    const TrajectoryDef samePoint = solveGroundPass(Vec3{}, Vec3{}, 18.0f, kRadius);
    CHECK(samePoint.flightTicks >= 1u);
    CHECK(std::isfinite(evaluateTrajectory(samePoint, 0).x));
    CHECK(std::isfinite(trajectoryVelocity(samePoint, 0).x));

    const TrajectoryDef zeroSpeed = solveGroundPass(Vec3{}, Vec3{10.0f, 0.0f, 0.0f}, 0.0f, kRadius);
    CHECK(zeroSpeed.flightTicks >= 1u);
    CHECK(std::isfinite(evaluateTrajectory(zeroSpeed, 0).x));
}

TEST_CASE("trajectories are reproducible") {
    // Solved once and evaluated per tick, so identical inputs must give an
    // identical curve — a replay re-solves the same pass.
    const TrajectoryDef a = solveShot(Vec3{1.0f, 0.0f, 2.0f}, Vec3{20.0f, 1.0f, -3.0f}, 28.0f, 0.4f, kRadius);
    const TrajectoryDef b = solveShot(Vec3{1.0f, 0.0f, 2.0f}, Vec3{20.0f, 1.0f, -3.0f}, 28.0f, 0.4f, kRadius);

    CHECK(a.flightTicks == b.flightTicks);
    for (TickCount t = 0; t <= a.flightTicks; ++t) {
        CHECK(evaluateTrajectory(a, t) == evaluateTrajectory(b, t));
    }
}
