#pragma once

// Simulation math types.
//
// The simulation cannot use raylib's or Jolt's vector types: raylib is not linked
// into sim builds at all (DESIGN.md 7.2) and Jolt's types carry SIMD alignment we
// do not want in components that get memcpy-snapshotted (DESIGN.md 3.7).
// These are plain, trivially-copyable structs; conversion helpers to the library
// types live in the layers that own those libraries.

#include <cmath>

#include "footie/core/det_math.h"
#include <type_traits>

namespace fb {

struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;

    constexpr Vec2() = default;
    constexpr Vec2(float x_, float y_) : x(x_), y(y_) {}

    constexpr Vec2 operator+(Vec2 o) const { return {x + o.x, y + o.y}; }
    constexpr Vec2 operator-(Vec2 o) const { return {x - o.x, y - o.y}; }
    constexpr Vec2 operator*(float s) const { return {x * s, y * s}; }
    constexpr Vec2 operator/(float s) const { return {x / s, y / s}; }
    constexpr Vec2 operator-() const { return {-x, -y}; }
    constexpr Vec2& operator+=(Vec2 o) { x += o.x; y += o.y; return *this; }
    constexpr Vec2& operator-=(Vec2 o) { x -= o.x; y -= o.y; return *this; }
    constexpr Vec2& operator*=(float s) { x *= s; y *= s; return *this; }
    constexpr bool operator==(const Vec2&) const = default;
};

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    constexpr Vec3() = default;
    constexpr Vec3(float x_, float y_, float z_) : x(x_), y(y_), z(z_) {}

    constexpr Vec3 operator+(Vec3 o) const { return {x + o.x, y + o.y, z + o.z}; }
    constexpr Vec3 operator-(Vec3 o) const { return {x - o.x, y - o.y, z - o.z}; }
    constexpr Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
    constexpr Vec3 operator/(float s) const { return {x / s, y / s, z / s}; }
    constexpr Vec3 operator-() const { return {-x, -y, -z}; }
    constexpr Vec3& operator+=(Vec3 o) { x += o.x; y += o.y; z += o.z; return *this; }
    constexpr Vec3& operator-=(Vec3 o) { x -= o.x; y -= o.y; z -= o.z; return *this; }
    constexpr Vec3& operator*=(float s) { x *= s; y *= s; z *= s; return *this; }
    constexpr bool operator==(const Vec3&) const = default;

    // The pitch lies in XZ with Y up, so this projection comes up constantly.
    constexpr Vec2 xz() const { return {x, z}; }
};

struct Quat {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 1.0f;

    constexpr Quat() = default;
    constexpr Quat(float x_, float y_, float z_, float w_) : x(x_), y(y_), z(z_), w(w_) {}
    constexpr bool operator==(const Quat&) const = default;
};

// --- scalar helpers -----------------------------------------------------------

constexpr float kPi = 3.14159265358979323846f;

constexpr float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

constexpr float lerpf(float a, float b, float t) { return a + (b - a) * t; }

// --- vector helpers -----------------------------------------------------------

constexpr float dot(Vec2 a, Vec2 b) { return a.x * b.x + a.y * b.y; }
constexpr float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

constexpr Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

constexpr float lengthSq(Vec2 v) { return dot(v, v); }
constexpr float lengthSq(Vec3 v) { return dot(v, v); }

inline float length(Vec2 v) { return std::sqrt(lengthSq(v)); }
inline float length(Vec3 v) { return std::sqrt(lengthSq(v)); }

inline float distance(Vec3 a, Vec3 b) { return length(b - a); }
inline float distance(Vec2 a, Vec2 b) { return length(b - a); }

// Returns the zero vector for inputs at or near zero length rather than NaN;
// sim code relies on this (a NaN transform trips the debug NaN guard).
inline Vec2 normalized(Vec2 v) {
    const float len = length(v);
    return len > 1e-6f ? v / len : Vec2{};
}

inline Vec3 normalized(Vec3 v) {
    const float len = length(v);
    return len > 1e-6f ? v / len : Vec3{};
}

constexpr Vec2 lerp(Vec2 a, Vec2 b, float t) { return a + (b - a) * t; }
constexpr Vec3 lerp(Vec3 a, Vec3 b, float t) { return a + (b - a) * t; }

// Shortest-arc spherical interpolation, used for presentation interpolation of
// tick transforms (DESIGN.md 3.1).
inline Quat slerp(Quat a, Quat b, float t) {
    float cosTheta = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (cosTheta < 0.0f) {
        b = Quat{-b.x, -b.y, -b.z, -b.w};
        cosTheta = -cosTheta;
    }
    if (cosTheta > 0.9995f) {
        return Quat{lerpf(a.x, b.x, t), lerpf(a.y, b.y, t),
                    lerpf(a.z, b.z, t), lerpf(a.w, b.w, t)};
    }
    const float theta = detAcos(cosTheta);
    const float sinTheta = detSin(theta);
    const float wa = detSin((1.0f - t) * theta) / sinTheta;
    const float wb = detSin(t * theta) / sinTheta;
    return Quat{a.x * wa + b.x * wb, a.y * wa + b.y * wb,
                a.z * wa + b.z * wb, a.w * wa + b.w * wb};
}

inline Quat quatFromAxisAngle(Vec3 axis, float radians) {
    const Vec3 n = normalized(axis);
    const float h = radians * 0.5f;
    float s = 0.0f;
    float c = 0.0f;
    detSinCos(h, s, c);
    return Quat{n.x * s, n.y * s, n.z * s, c};
}

// Yaw about +Y. Characters are upright capsules, so this is the only rotation
// the simulation ever produces.
inline Quat quatFromYaw(float radians) { return quatFromAxisAngle({0.0f, 1.0f, 0.0f}, radians); }

inline float yawFromDirection(Vec3 dir) { return detAtan2(dir.x, dir.z); }

// Signed shortest angular difference in (-pi, pi].
inline float angleDelta(float from, float to) {
    float d = std::fmod(to - from + kPi, 2.0f * kPi);
    if (d < 0.0f) d += 2.0f * kPi;
    return d - kPi;
}

// --- axis-aligned box ---------------------------------------------------------

struct Aabb {
    Vec3 min{};
    Vec3 max{};

    constexpr bool contains(Vec3 p) const {
        return p.x >= min.x && p.x <= max.x &&
               p.y >= min.y && p.y <= max.y &&
               p.z >= min.z && p.z <= max.z;
    }

    constexpr Vec3 center() const { return (min + max) * 0.5f; }

    constexpr Vec3 clampPoint(Vec3 p) const {
        return {clampf(p.x, min.x, max.x),
                clampf(p.y, min.y, max.y),
                clampf(p.z, min.z, max.z)};
    }
};

static_assert(sizeof(Vec3) == 12, "Vec3 must stay tightly packed for snapshot memcpy");
static_assert(std::is_trivially_copyable_v<Vec3>);
static_assert(std::is_trivially_copyable_v<Quat>);
static_assert(std::is_trivially_copyable_v<Aabb>);

}  // namespace fb
