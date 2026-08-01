#pragma once

// Device-agnostic player input (DESIGN.md 3.6).
//
// By the time input reaches the simulation it is already processed: dead zones
// applied, bindings resolved, stick response curved. The simulation cannot tell
// a gamepad from a keyboard from an AI brain from a replay — which is exactly
// why recorded inputs replay identically and why AI and humans obey the same
// rules.

#include <array>
#include <cstdint>

#include "footie/core/math.h"
#include "footie/core/time.h"

namespace fb {

// Up to four humans locally; the remaining field slots are AI (DESIGN.md 3.6).
inline constexpr int kMaxHumanSlots = 4;
inline constexpr int kNoHumanSlot = -1;

enum class Button : std::uint32_t {
    Sprint     = 1u << 0,
    Pass       = 1u << 1,
    Lob        = 1u << 2,
    Shoot      = 1u << 3,
    Tackle     = 1u << 4,
    Dodge      = 1u << 5,
    UseItem    = 1u << 6,
    Switch     = 1u << 7,
    CallKeeper = 1u << 8,
    // Lofted shot at goal. A separate action rather than a chord on Lob: the
    // pass buttons must never shoot, and "hold shoot and press lob" was
    // undiscoverable. Charges exactly like Shoot, so the two shot types differ
    // only in trajectory.
    LobShot    = 1u << 9,
    // The light slide challenge, on its own button rather than sprint+Tackle.
    // The two challenges do different jobs — one takes the ball, one flattens the
    // player — so which you get cannot depend on whether you happened to be
    // sprinting.
    Slide      = 1u << 10,
    // Cycles which held power-up is active. Separate from UseItem for the same
    // reason the two tackles are separate buttons: choosing and committing are
    // different decisions.
    SwitchItem = 1u << 11,
};

inline constexpr int kButtonCount = 12;

constexpr std::uint32_t bit(Button b) { return static_cast<std::uint32_t>(b); }

// Bit position, for indexing per-button arrays.
constexpr int buttonIndex(Button b) {
    const auto mask = static_cast<std::uint32_t>(b);
    int index = 0;
    for (std::uint32_t probe = 1u; probe != mask; probe <<= 1u) ++index;
    return index;
}

// One tick of intent. Trivially copyable so it can be recorded into replays and
// (Phase 8) shipped over the wire and snapshotted for rollback.
struct InputFrame {
    Vec2 move{};              // already dead-zoned and curved, magnitude <= 1
    std::uint32_t held = 0;
    std::uint32_t pressed = 0;   // edge: not held last tick, held this tick
    std::uint32_t released = 0;  // edge: held last tick, not held this tick

    constexpr bool isHeld(Button b) const { return (held & bit(b)) != 0; }
    constexpr bool wasPressed(Button b) const { return (pressed & bit(b)) != 0; }
    constexpr bool wasReleased(Button b) const { return (released & bit(b)) != 0; }

    constexpr bool operator==(const InputFrame&) const = default;

    // Derives the edge masks from the previous tick's held mask. Called by the
    // input layer (and by the AI, which sets `held` directly) so that every
    // producer of input gets consistent edge semantics.
    constexpr void deriveEdges(std::uint32_t previousHeld) {
        pressed = held & ~previousHeld;
        released = previousHeld & ~held;
    }
};

static_assert(std::is_trivially_copyable_v<InputFrame>);

// Converts stick space into world space.
//
// The camera is fixed (DESIGN.md 5.1), so this mapping is a constant of the
// game rather than something the renderer decides per frame. It sits on the +Z
// side of the pitch looking toward -Z, which makes:
//
//     screen right  =  +X        screen "up"/away  =  -Z
//
// Hence the negated Z: pushing the stick away from you moves the character away
// from the camera. Everything that turns input into a direction — locomotion,
// facing, dodges, pass aim — must go through here, so the convention is defined
// in exactly one place and cannot drift between systems.
constexpr Vec3 stickToWorld(Vec2 stick) { return Vec3{stick.x, 0.0f, -stick.y}; }

// Rolling buffer of recent intent so a press during a locked state (recovery,
// get-up) still fires on the first legal tick. Six ticks is a large fraction of
// how responsive the game feels (DESIGN.md 4.2), so the window is tracked
// exactly: each button records how many ticks ago it was last pressed rather
// than being expired in batches, which would let a press live for anywhere
// between 6 and 12 ticks depending on when it arrived.
class InputBuffer {
public:
    static constexpr std::uint8_t kBufferTicks = 6;

    void update(const InputFrame& frame) {
        for (std::size_t i = 0; i < static_cast<std::size_t>(kButtonCount); ++i) {
            const bool pressedNow = (frame.pressed & (1u << i)) != 0u;
            if (pressedNow) {
                age_[i] = 0;
            } else if (age_[i] < kExpired) {
                ++age_[i];
            }
        }
    }

    // True if the button was pressed within the window and has not been
    // consumed. State machines consume a buffered press when they act on it so
    // one press never triggers two actions.
    bool hasBufferedPress(Button b) const {
        return age_[static_cast<std::size_t>(buttonIndex(b))] < kBufferTicks;
    }

    void consume(Button b) { age_[static_cast<std::size_t>(buttonIndex(b))] = kExpired; }

    void clear() {
        for (auto& a : age_) a = kExpired;
    }

    // Clears every buffered press except the given buttons. The rules layer uses
    // this to freeze play without also swallowing the switch button: choosing
    // who you control is not a gameplay action and should stay available while
    // the whistle has not gone.
    void clearExcept(std::uint32_t keepMask) {
        for (std::size_t i = 0; i < static_cast<std::size_t>(kButtonCount); ++i) {
            if ((keepMask & (1u << i)) == 0u) age_[i] = kExpired;
        }
    }

private:
    static constexpr std::uint8_t kExpired = 0xFF;

    // Filled programmatically rather than with a brace list. A hand-written list
    // that falls short of kButtonCount leaves the trailing buttons at 0, which
    // reads as "pressed this very tick" — a phantom press on every fresh
    // character for whichever action was added last.
    static constexpr std::array<std::uint8_t, kButtonCount> allExpired() {
        std::array<std::uint8_t, kButtonCount> ages{};
        for (auto& age : ages) age = kExpired;
        return ages;
    }

    std::array<std::uint8_t, kButtonCount> age_ = allExpired();
};

static_assert(std::is_trivially_copyable_v<InputBuffer>);

}  // namespace fb
