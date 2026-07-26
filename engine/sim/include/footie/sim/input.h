#pragma once

// Device-agnostic player input (DESIGN.md 3.6).
//
// By the time input reaches the simulation it is already processed: dead zones
// applied, bindings resolved, stick response curved. The simulation cannot tell
// a gamepad from a keyboard from an AI brain from a replay — which is exactly
// why recorded inputs replay identically and why AI and humans obey the same
// rules.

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
};

constexpr std::uint32_t bit(Button b) { return static_cast<std::uint32_t>(b); }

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

// Rolling buffer of recent intent so a press during a locked state (recovery,
// get-up) still fires on the first legal tick. Six ticks is a large fraction of
// how responsive the game feels (DESIGN.md 4.2).
class InputBuffer {
public:
    static constexpr TickCount kBufferTicks = 6;

    void push(const InputFrame& frame) {
        frames_[head_] = frame;
        head_ = (head_ + 1u) % kBufferTicks;
        if (count_ < kBufferTicks) ++count_;
    }

    // True if the button was pressed within the buffer window and has not been
    // consumed. State machines consume a buffered press when they act on it so
    // one press never triggers two actions.
    bool hasBufferedPress(Button b) const {
        return (bufferedMask_ & bit(b)) != 0;
    }

    void consume(Button b) { bufferedMask_ &= ~bit(b); }

    void update(const InputFrame& frame) {
        push(frame);
        bufferedMask_ |= frame.pressed;
        // Expire: a press older than the window stops counting.
        if (++sinceExpiry_ >= kBufferTicks) {
            sinceExpiry_ = 0;
            std::uint32_t recent = 0;
            for (std::uint32_t i = 0; i < count_; ++i) recent |= frames_[i].pressed;
            bufferedMask_ &= recent;
        }
    }

    void clear() {
        head_ = 0;
        count_ = 0;
        bufferedMask_ = 0;
        sinceExpiry_ = 0;
        for (auto& f : frames_) f = InputFrame{};
    }

private:
    InputFrame frames_[kBufferTicks]{};
    std::uint32_t head_ = 0;
    std::uint32_t count_ = 0;
    std::uint32_t bufferedMask_ = 0;
    std::uint32_t sinceExpiry_ = 0;
};

static_assert(std::is_trivially_copyable_v<InputBuffer>);

}  // namespace fb
