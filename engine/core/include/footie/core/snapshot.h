#pragma once

// The simulation → presentation handoff (DESIGN.md 3.2).
//
// Presentation never holds a reference to the registry. Once per tick the
// simulation writes a flat snapshot of everything drawable; the renderer
// interpolates between the two most recent snapshots using the frame's alpha.
// This header is the entire narrow interface between the two layers, which is
// what lets engine/sim build with no raylib linked at all.

#include <cstdint>
#include <vector>

#include "footie/core/event_catalog.h"
#include "footie/core/math.h"
#include "footie/core/time.h"

namespace fb {

// What the renderer should draw for an entity. Kept as a coarse tag in Phase 1;
// Phase 5 replaces it with a content-driven model/skeleton reference.
enum class RenderKind : std::uint8_t {
    None = 0,
    DebugCapsule,
    Ball,
    Character,
    ItemPickup,
    Hazard,
    Marker,    // a mod-placed location made visible: traps, ping spots
};

// Per-entity presentation hints. These are things the renderer must know but
// which are not position or orientation; carried as a bitmask so the snapshot
// stays a flat, trivially copyable row and presentation still needs no sim
// headers.
enum class SnapshotFlag : std::uint8_t {
    Captain = 1u << 0,
    HoldingItem = 1u << 1,
};

struct EntitySnapshot {
    EntityId id = kNoEntity;
    Vec3 pos{};
    Quat rot{};
    RenderKind kind = RenderKind::None;
    TeamId team = kTeamNone;
    // Character state as an integer so this header does not need the sim's FSM
    // enum; presentation maps it to animation states (DESIGN.md 5.3).
    std::uint8_t charState = 0;
    // How long they have been in it, saturating. Poses that are progressions
    // rather than positions — getting up, swinging a leg — need to know where they
    // are in the state, and deriving it presentation-side by watching for changes
    // would drift the moment rollback re-simulates a tick.
    std::uint8_t charStateTicks = 0;
    std::uint8_t flags = 0;
    // Packed 0xRRGGBB, 0 = none. For characters: the colour of an active status
    // aura, declared by the content that applied the status. For markers: the
    // marker's own colour. One field for both keeps the row flat.
    std::uint32_t auraColor = 0;

    bool has(SnapshotFlag flag) const {
        return (flags & static_cast<std::uint8_t>(flag)) != 0;
    }
    void set(SnapshotFlag flag) { flags |= static_cast<std::uint8_t>(flag); }
};

static_assert(std::is_trivially_copyable_v<EntitySnapshot>);

struct SimSnapshot {
    Tick tick = 0;
    std::vector<EntitySnapshot> entities;

    void clear() {
        tick = 0;
        entities.clear();
    }
};

// Double-buffered snapshots plus the interpolation helper. The simulation calls
// push() at the end of every tick; the renderer calls interpolate() per frame.
class SnapshotBuffer {
public:
    SimSnapshot& writeTarget() {
        writeIndex_ = 1 - writeIndex_;
        SimSnapshot& target = buffers_[writeIndex_];
        target.clear();
        return target;
    }

    void commit() { ++committed_; }

    const SimSnapshot& current() const { return buffers_[writeIndex_]; }
    const SimSnapshot& previous() const { return buffers_[1 - writeIndex_]; }

    // True once two snapshots exist; before that the renderer draws current()
    // directly rather than interpolating from an empty buffer.
    bool canInterpolate() const { return committed_ >= 2; }

    // Writes the interpolated pose of every entity present in BOTH snapshots
    // into `out`. Entities that appeared this tick are emitted at their current
    // pose (no pop-in from interpolating out of a stale origin); entities that
    // vanished are dropped.
    void interpolate(float alpha, std::vector<EntitySnapshot>& out) const;

private:
    SimSnapshot buffers_[2];
    int writeIndex_ = 0;
    std::uint64_t committed_ = 0;
};

}  // namespace fb
