// Deterministic transcendentals (DESIGN.md 3.5 rule 4).
//
// These exist because the C library's are not the same everywhere. Between glibc
// 2.39 and 2.43, atan2f disagrees with itself on 16.5% of inputs and acosf on 6%,
// by one bit — enough that two machines running the same binary desynced on the
// first tick of a match.
//
// So there are two things to test. That these agree with the C library closely
// enough that nothing about the game changes, and that the simulation does not
// call the C library's versions at all — the second is checked by a separate test
// that reads the linked symbols, because a rule enforced by review is a rule that
// comes back.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <cstdint>
#include <cstring>

#include "footie/core/det_math.h"
#include "footie/core/math.h"

using namespace fb;

namespace {

// How far apart two floats are in representable steps. A far better measure than
// a relative epsilon near zero, and it is the unit the problem is stated in.
int ulpsApart(float a, float b) {
    if (a == b) return 0;
    std::int32_t ia = 0;
    std::int32_t ib = 0;
    std::memcpy(&ia, &a, sizeof(ia));
    std::memcpy(&ib, &b, sizeof(ib));
    if ((ia < 0) != (ib < 0)) return 1 << 30;   // straddling zero; only equality matters
    const std::int32_t diff = ia > ib ? ia - ib : ib - ia;
    return static_cast<int>(diff);
}

}  // namespace

TEST_CASE("sine and cosine track the library across the range a match uses") {
    int worst = 0;
    for (int i = -100000; i <= 100000; ++i) {
        const float x = static_cast<float>(i) * 0.001f;   // ±100 radians
        worst = std::max(worst, ulpsApart(detSin(x), std::sin(x)));
        worst = std::max(worst, ulpsApart(detCos(x), std::cos(x)));
    }
    CAPTURE(worst);
    CHECK(worst <= 2);
}

TEST_CASE("atan2 matches the library, including the quadrants and the axes") {
    int worst = 0;
    for (int i = -200; i <= 200; ++i) {
        for (int j = -200; j <= 200; ++j) {
            const float y = static_cast<float>(i) * 0.031f;
            const float x = static_cast<float>(j) * 0.017f;
            worst = std::max(worst, ulpsApart(detAtan2(y, x), std::atan2(y, x)));
        }
    }
    CAPTURE(worst);
    CHECK(worst <= 2);

    // The axes and the origin, where the sign conventions live. A yaw taken from a
    // velocity of exactly zero happens on the first tick of every match.
    CHECK(detAtan2(0.0f, 0.0f) == 0.0f);
    CHECK(detAtan2(1.0f, 0.0f) == doctest::Approx(kPi * 0.5f));
    CHECK(detAtan2(-1.0f, 0.0f) == doctest::Approx(-kPi * 0.5f));
    CHECK(detAtan2(0.0f, -1.0f) == doctest::Approx(kPi));
    CHECK(detAtan2(0.0f, 1.0f) == 0.0f);
}

TEST_CASE("acos and asin match the library, including the ends") {
    int worst = 0;
    for (int i = -10000; i <= 10000; ++i) {
        const float x = static_cast<float>(i) * 0.0001f;
        worst = std::max(worst, ulpsApart(detAcos(x), std::acos(x)));
        worst = std::max(worst, ulpsApart(detAsin(x), std::asin(x)));
    }
    CAPTURE(worst);
    CHECK(worst <= 4);

    CHECK(detAcos(1.0f) == 0.0f);
    CHECK(detAcos(-1.0f) == doctest::Approx(kPi));
    CHECK(detAcos(2.0f) == 0.0f);        // clamped rather than NaN
    CHECK(detAsin(1.0f) == doctest::Approx(kPi * 0.5f));
}

TEST_CASE("pow matches the library over the easing curves the ball uses") {
    int worst = 0;
    for (int i = 0; i <= 10000; ++i) {
        const float t = static_cast<float>(i) * 0.0001f;   // 0..1
        for (const float exponent : {1.15f, 1.5f, 2.0f, 2.5f, 3.0f}) {
            if (t <= 0.0f) continue;
            worst = std::max(worst, ulpsApart(detPow(t, exponent), std::pow(t, exponent)));
        }
    }
    CAPTURE(worst);
    CHECK(worst <= 4);

    CHECK(detPow(1.0f, 7.0f) == 1.0f);
    CHECK(detPow(0.0f, 2.0f) == 0.0f);
    CHECK(detPow(4.0f, 0.0f) == 1.0f);
    // A negative base is not a case the simulation has, and a NaN would spread to
    // every peer at once rather than being one wrong number.
    CHECK(detPow(-2.0f, 0.5f) == 0.0f);
}

TEST_CASE("the same input always gives the same bits") {
    // Trivially true in one process, but it is the property the whole file exists
    // for, and it costs nothing to state: no internal caching, no state, no
    // dependence on what was computed before.
    for (int i = 0; i < 1000; ++i) {
        const float x = static_cast<float>(i) * 0.017f;
        CHECK(ulpsApart(detSin(x), detSin(x)) == 0);
        CHECK(ulpsApart(detAtan2(x, 1.0f - x), detAtan2(x, 1.0f - x)) == 0);
    }
}

TEST_CASE("a yaw taken from a direction is stable through the quaternion") {
    // The exact path that desynced: velocity to yaw to quaternion. Round-tripping
    // it should come back to the same direction.
    for (int i = -180; i < 180; i += 3) {
        const float radians = static_cast<float>(i) * (kPi / 180.0f);
        const Vec3 dir{detSin(radians), 0.0f, detCos(radians)};
        const float yaw = yawFromDirection(dir);
        CHECK(std::abs(angleDelta(yaw, radians)) < 1e-4f);
    }
}
