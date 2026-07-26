#pragma once

// Simulation snapshot and restore (DESIGN.md 3.7).
//
// This exists in Phase 2, six phases before the netcode that needs it, for one
// reason: rollback requires that every component be trivially copyable and that
// all simulation state be reachable and restorable. Both are cheap to maintain
// from the start and brutal to retrofit onto a grown component set. Building it
// now also means the machinery is exercised by CI for the whole of development
// rather than being trusted on first use in Phase 8.
//
// It is useful before then too: the save/restore invariance test is a strong
// determinism check in its own right, since it catches state that lives
// somewhere the hash does not look.
//
// What is captured:
//   - every registered component pool, as raw bytes
//   - entity identity and validity, so handles survive a restore
//   - tick counter, RNG streams, ball handle
//   - the Jolt world, via its own SaveState/RestoreState
//
// What is deliberately NOT captured: the event bus (events are re-emitted by
// re-simulation), snapshots (presentation-only), and tuning (an input, not
// state).

#include <cstdint>
#include <memory>
#include <vector>

#include "footie/core/time.h"

namespace fb {

class World;

// An opaque saved state. Copyable and cheap to hold: rollback keeps one per
// confirmed tick.
struct SimSnapshotState {
    Tick tick = 0;
    std::vector<std::uint8_t> bytes;

    bool empty() const { return bytes.empty(); }
    std::size_t sizeBytes() const { return bytes.size(); }
};

// Captures the full simulation state. Must be callable every tick within the
// budget in DESIGN.md 3.7 (under 0.5 ms).
void saveSimState(const World& world, SimSnapshotState& out);

// Restores a previously captured state. The world must be the same one (or one
// with an identical component registration order) that produced it.
bool restoreSimState(World& world, const SimSnapshotState& state);

}  // namespace fb
