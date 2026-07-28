#pragma once

// The input history every peer keeps (DESIGN.md 3.7).
//
// Rollback is built on one idea: only inputs cross the wire, and each peer runs
// the same simulation over them. That makes this the most important data structure
// in the netcode — it is the difference between "we both know what happened" and a
// desync — and it is deliberately a fixed ring of plain frames, because it is
// consulted on every tick of every rollback.
//
// A slot's input for a tick is in one of three states: known (it arrived, or it is
// ours), predicted (we guessed by repeating the last one we had), or absent
// (before anything arrived at all). Predicted frames are what rollback later has
// to correct, so the ring remembers which is which rather than only the values.

#include <array>
#include <cstdint>

#include "footie/core/time.h"
#include "footie/sim/input.h"

namespace fb {

class InputRing {
public:
    // Two seconds of history. The rollback window is eight ticks; the rest is slack
    // for late packets and for the rejoin catch-up, which resimulates from further
    // back than a normal correction ever would.
    static constexpr int kCapacity = 128;

    // Records a frame that is definitely correct: our own local input, or one that
    // arrived from the peer who owns that slot.
    //
    // Returns true when this contradicts what we had predicted, which is precisely
    // the condition that requires a rollback — the caller does not have to work it
    // out by comparing anything itself.
    bool submit(Tick tick, const InputFrame& frame);

    // What to simulate this tick with. Known frames come back as they were; unknown
    // ones repeat the last known frame, which is the prediction that is right most
    // of the time because players hold buttons for longer than a sixtieth of a
    // second.
    InputFrame at(Tick tick) const;

    // The same, but *records* the prediction. This is the half that makes rollback
    // possible: a frame arriving later can only be found to contradict us if we
    // remembered what we guessed. Reading without recording — which is what this
    // did at first — produces a driver that predicts constantly and never once
    // discovers it was wrong.
    InputFrame predictFor(Tick tick);

    bool isKnown(Tick tick) const;

    // The last tick for which every frame up to and including it is known. Nothing
    // before this can ever need rolling back, so it is also what bounds how far
    // back snapshots must be kept.
    Tick confirmedTick() const { return confirmed_; }

    // Declares every tick before `tick` settled, without having the frames.
    //
    // For a peer that has just been handed somebody else's world: everything before
    // the snapshot's tick is baked into it and can never be re-simulated, so the
    // absence of those frames must not hold confirmation at zero. Without this a
    // rejoining peer adopts a world at tick 406, decides it is 406 ticks ahead of
    // what it has confirmed, and stalls forever on input from before it arrived.
    void assumeConfirmedThrough(Tick tick);

    void reset();

private:
    struct Slot {
        InputFrame frame{};
        Tick tick = 0;
        bool known = false;
        bool used = false;   // distinguishes "never written" from "tick 0"
    };

    const Slot& slotFor(Tick tick) const {
        return slots_[static_cast<std::size_t>(tick % kCapacity)];
    }
    Slot& slotFor(Tick tick) { return slots_[static_cast<std::size_t>(tick % kCapacity)]; }

    void advanceConfirmed();

    std::array<Slot, kCapacity> slots_{};
    InputFrame lastKnown_{};
    Tick confirmed_ = 0;
    bool anyKnown_ = false;
};

}  // namespace fb
