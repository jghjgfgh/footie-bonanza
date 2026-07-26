#pragma once

// The simulation world: everything a tick may read or write.
//
// If it is not reachable from here it is not part of the simulation, and if it
// IS reachable from here it must be deterministic and snapshottable. That rule
// is what makes the determinism charter (DESIGN.md 3.5) checkable rather than
// aspirational.

#include <array>
#include <cstdint>

// entt/entt.hpp rather than a modular include: it is the one path that resolves
// identically against the vcpkg package and the single-header distribution.
#include <entt/entt.hpp>

#include <memory>

#include "footie/core/event_bus.h"
#include "footie/core/rng.h"
#include "footie/core/snapshot.h"
#include "footie/core/time.h"
#include "footie/core/tuning.h"
#include "footie/sim/components.h"
#include "footie/sim/input.h"
#include "footie/sim/jolt_world.h"

namespace fb {

// Automatic control handover (DESIGN.md 3.6). Per human, because in couch play
// one person may want it and another may not.
enum class AutoSwitchMode : std::uint8_t {
    Off,      // manual switch button only
    OnPass,   // control follows a pass to its intended receiver
    Full,     // also switches to the best defender when possession is lost
};

// Per-human-slot state the switching system owns.
struct HumanSlotState {
    AutoSwitchMode mode = AutoSwitchMode::OnPass;

    // Where to hand control back if the pass this slot followed gets cut out.
    // Snapshotted, because a rollback that forgot it would leave the player
    // controlling someone they had already been switched away from.
    EntityId returnTo = kNoEntity;
};

static_assert(std::is_trivially_copyable_v<HumanSlotState>);

// Arena description the simulation needs. Geometry and visuals live in content;
// this is only what the tick reasons about. Phase 4 grows it with goal mouths,
// formations and hazard slots; Phase 7 sources it from arena mods.
struct ArenaDesc {
    Vec3 halfExtents{20.0f, 4.0f, 13.0f};  // pitch is 40m x 26m, fence 4m tall
    float fenceRestitution = 0.6f;
};

class World {
public:
    explicit World(std::uint64_t seed = 0x5052494b45525321ULL) : rng(seed) {}

    World(const World&) = delete;
    World& operator=(const World&) = delete;

    entt::registry registry;

    Tick tick = 0;
    RngSet rng;
    EventBus bus;
    ArenaDesc arena;
    SnapshotBuffer snapshots;

    // Physics. Created on demand so a test that only needs component logic does
    // not pay for a Jolt world.
    std::unique_ptr<JoltWorld> physics;

    // Tuning is an input to the simulation, not part of its state: the host
    // copies the loaded tables in, and Phase 8's parity handshake makes sure
    // both peers are running the same ones.
    TuningTables tuning;

    // The ball. Cached because nearly every system needs it and it is unique.
    entt::entity ball = entt::null;

    // Items each team has earned but not yet been handed, per DESIGN.md 4.3.1.
    // A team pool rather than a grant to the fouled player: item pacing stays
    // owned by the item system (Phase 6), which draws from here, and the reward
    // reaches someone able to use it rather than a player lying on the floor.
    std::array<std::uint8_t, 2> pendingItemAwards{};

    // Creates the physics world and arena collision. Call once per match,
    // before spawning anything.
    void initPhysics();

    // Processed input for local humans, latched once per tick by SysInputCollect.
    // AI slots never appear here — the AI writes CPlayerInput directly.
    std::array<InputFrame, kMaxHumanSlots> humanInput{};

    // Control-handover state, one entry per local human (DESIGN.md 3.6).
    std::array<HumanSlotState, kMaxHumanSlots> humanSlots{};

    // --- helpers ------------------------------------------------------------

    // EntityId is the wire/Lua-facing form of an entity: a plain integer, so
    // neither the netcode nor the modding API needs to know about EnTT.
    static constexpr EntityId toId(entt::entity e) {
        return static_cast<EntityId>(entt::to_integral(e));
    }

    static constexpr entt::entity fromId(EntityId id) {
        return id == kNoEntity ? entt::null : static_cast<entt::entity>(id);
    }

    bool valid(EntityId id) const {
        return id != kNoEntity && registry.valid(fromId(id));
    }

    // Rolling state hash for determinism tests, replays and (Phase 8) desync
    // detection. Hashes only simulation state, in a fixed entity order.
    std::uint64_t stateHash() const;

    void reset(std::uint64_t seed);
};

}  // namespace fb
