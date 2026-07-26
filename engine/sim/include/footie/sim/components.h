#pragma once

// Simulation components (DESIGN.md 3.3).
//
// HARD CONSTRAINT: every component here must be trivially copyable, with no
// heap indirection and no pointers. Registry snapshots are a memcpy per pool
// (DESIGN.md 3.7), which is what makes per-tick rollback affordable in Phase 8;
// a std::vector member in a component silently breaks that. The static_asserts
// at the bottom of this file enforce it at compile time — do not weaken them.
//
// Presentation-only state (models, skeletons, particle emitters) does NOT live
// here. It belongs in the presentation layer keyed by entity id, so that
// engine/sim links no rendering code at all.

#include <cstdint>

#include "footie/core/event_catalog.h"
#include "footie/core/math.h"
#include "footie/core/snapshot.h"
#include "footie/core/time.h"
#include "footie/sim/input.h"

namespace fb {

// --- identity & spatial ---------------------------------------------------------

struct CTransform {
    Vec3 pos{};
    Quat rot{};
};

struct CVelocity {
    Vec3 linear{};
};

// Tags the entity for the renderer. Data, not behaviour: SysSnapshot copies it
// into the frame snapshot and the presentation layer decides what that means.
struct CRenderable {
    RenderKind kind = RenderKind::DebugCapsule;
    float radius = 0.5f;
    float height = 1.8f;
};

// --- team & character -------------------------------------------------------------

enum class Role : std::uint8_t { Keeper, Defender, Mid, Striker };

struct CTeam {
    TeamId team = kTeamNone;
    Role role = Role::Mid;
    std::uint8_t rosterSlot = 0;
};

// Character stats on a 0..10 designer scale, resolved from content definitions
// (which in Phase 7 come from mods). Systems convert to physical units through
// tuning curves rather than using these raw.
struct CStats {
    float speed = 5.0f;
    float power = 5.0f;
    float defense = 5.0f;
    float chargeRate = 5.0f;
    float mass = 5.0f;
};

// Character state machine (DESIGN.md 4.2). Declared in full now so the snapshot
// format and animation mapping are stable from Phase 1; states not yet reachable
// are implemented in Phases 2-5.
enum class CharState : std::uint8_t {
    Idle = 0,
    Run,
    Sprint,
    Dodge,
    TackleLunge,
    SlideTackle,
    Trapping,
    Pass,
    Lob,
    Charge,
    Shoot,
    SuperWindup,
    SuperMeter,
    Recover,
    Stunned,
    KnockedDown,
    FenceSlammed,
    GetUp,
    Celebrate,
    Count,
};

const char* charStateName(CharState state);

struct CCharState {
    CharState state = CharState::Idle;
    TickCount ticksInState = 0;
    std::uint32_t stateArg = 0;  // meaning is per-state (e.g. tackle direction index)
};

// Written by the input layer for human slots and by the AI for everyone else;
// nothing downstream can tell which (DESIGN.md 3.6).
struct CPlayerInput {
    InputFrame frame{};
    InputBuffer buffer{};
    TickCount chargeHeldTicks = 0;
};

// Present only on characters a local human currently controls.
struct CHumanControlled {
    std::int8_t slot = kNoHumanSlot;
};

// --- lifetime ----------------------------------------------------------------------

struct CLifetime {
    Tick despawnTick = 0;
};

// Everything a mod spawns is tagged, so disabling or hot-reloading a mod can
// remove exactly its entities and nothing else (DESIGN.md 6.7).
struct CModOwned {
    ContentId modId = kNoContent;
};

// --- compile-time guarantees ---------------------------------------------------------
// These are the Phase 8 rollback prerequisite, enforced from Phase 1 because
// retrofitting copyability onto a grown component set is brutal.

#define FOOTIE_ASSERT_COMPONENT(T)                                               \
    static_assert(std::is_trivially_copyable_v<T>,                               \
                  #T " must be trivially copyable: sim components are snapshotted " \
                     "by memcpy for rollback (DESIGN.md 3.7)");                  \
    static_assert(std::is_default_constructible_v<T>, #T " must be default constructible")

FOOTIE_ASSERT_COMPONENT(CTransform);
FOOTIE_ASSERT_COMPONENT(CVelocity);
FOOTIE_ASSERT_COMPONENT(CRenderable);
FOOTIE_ASSERT_COMPONENT(CTeam);
FOOTIE_ASSERT_COMPONENT(CStats);
FOOTIE_ASSERT_COMPONENT(CCharState);
FOOTIE_ASSERT_COMPONENT(CPlayerInput);
FOOTIE_ASSERT_COMPONENT(CHumanControlled);
FOOTIE_ASSERT_COMPONENT(CLifetime);
FOOTIE_ASSERT_COMPONENT(CModOwned);

}  // namespace fb
