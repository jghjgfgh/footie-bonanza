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
//   - every component pool named in SimComponents, as raw bytes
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
#include "footie/sim/components.h"

namespace fb {

class World;

template <typename... Ts>
struct ComponentList {};

// The components a snapshot carries, and therefore the components rollback can
// restore. A component missing from this list is simulation state that survives a
// rollback unchanged, which is a desync — and a quiet one, because the state hash
// agrees right up until the missing data changes an outcome. Five were missing
// when the netsim gate first ran, and the peers disagreed only once a pickup
// spawned inside a rolled-back tick.
//
// It lives here, beside nothing, on purpose: `every component is listed` is
// checked by a test against the live registry, so adding a component and
// forgetting this list fails CI rather than the netcode.
using SimComponents = ComponentList<
    CTransform, CVelocity, CRenderable, CTeam, CStats, CCharState, CPlayerInput,
    CHumanControlled, CLifetime, CModOwned, CCharController, CBall, CPossession,
    CChargeMeter, CPerfectWindow, CStun, CIFrames, CHitstop, CKnockback, CTackle,
    CChaseBrain, CKeeper, CAIBrain, CCaptain, CSuperMeter, CCharacterId, CItemHolder,
    CItemPickup, CModProjectile, CStatusEffects>;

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
