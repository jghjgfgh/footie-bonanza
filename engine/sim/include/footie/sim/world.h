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
#include "footie/sim/mod_host.h"
#include "footie/sim/rules.h"

namespace fb {

// Automatic control handover (DESIGN.md 3.6). Per human, because in couch play
// one person may want it and another may not.
enum class AutoSwitchMode : std::uint8_t {
    Off,      // manual switch button only
    OnPass,   // control follows a pass to its intended receiver
    Full,     // also switches to the best defender when possession is lost
};

// A team's power-up pocket (DESIGN.md 4.6). Items used to live on the character
// who walked over them, which read as "no powerups anywhere" in real play: the
// AI vacuumed the pickups into pockets the HUD never showed, and full
// auto-switch moved the player off whichever character had just collected one.
// The original keeps items at the team level, and so does this.
struct ItemPocket {
    static constexpr int kCapacity = 4;

    std::array<ContentId, kCapacity> items{kNoContent, kNoContent, kNoContent, kNoContent};
    std::uint8_t count = 0;
    std::uint8_t active = 0;

    ContentId activeItem() const {
        return count == 0 ? kNoContent : items[active];
    }

    bool add(ContentId item) {
        if (count >= kCapacity) return false;
        items[count++] = item;
        return true;
    }

    // Removes the active item and closes the gap, keeping pickup order. The
    // active slot stays put — after using the second of three, you are looking
    // at what was third — except when that would point past the end.
    ContentId useActive() {
        if (count == 0) return kNoContent;
        const ContentId used = items[active];
        for (int i = active; i + 1 < count; ++i) {
            items[static_cast<std::size_t>(i)] = items[static_cast<std::size_t>(i) + 1];
        }
        --count;
        items[count] = kNoContent;
        if (active >= count) active = 0;
        return used;
    }

    void cycle() {
        if (count > 1) active = static_cast<std::uint8_t>((active + 1) % count);
    }
};

static_assert(std::is_trivially_copyable_v<ItemPocket>);

// Per-human-slot state the switching system owns.
struct HumanSlotState {
    // Full by default, per playtest: with only passes followed, losing the ball
    // left you steering a spectator. F4 cycles it live for anyone who disagrees.
    AutoSwitchMode mode = AutoSwitchMode::Full;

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

    // Goal geometry. The single source of truth: collision, goal detection and
    // rendering all read these, so a goal cannot be drawn somewhere other than
    // where it can be scored.
    float goalHalfWidth = 4.0f;
    float goalHeight = 3.0f;
    // Depth of the recess behind the line. The ball has to be able to travel
    // past the line to score, so the end wall has an opening and this box is
    // what stops the ball leaving the world through it.
    float goalDepth = 2.5f;

    // True if the position is somewhere the ball is allowed to be: on the pitch,
    // or inside one of the goal recesses.
    bool contains(Vec3 p, float margin = 0.0f) const {
        const bool onPitch = std::abs(p.x) <= halfExtents.x + margin &&
                             std::abs(p.z) <= halfExtents.z + margin;
        if (onPitch) return true;

        const bool inMouth = std::abs(p.z) <= goalHalfWidth + margin &&
                             p.y <= goalHeight + margin &&
                             std::abs(p.x) <= halfExtents.x + goalDepth + margin;
        return inMouth;
    }

    // Nearest point that is definitely legal. Used to recover a ball that has
    // escaped: losing the ball is unrecoverable, so a cheap safety net is worth
    // having even once the causes are fixed.
    Vec3 clampInside(Vec3 p, float radius) const {
        return Vec3{clampf(p.x, -halfExtents.x + radius, halfExtents.x - radius),
                    clampf(p.y, radius, halfExtents.y),
                    clampf(p.z, -halfExtents.z + radius, halfExtents.z - radius)};
    }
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

    // The modding layer, if one is running. Non-owning and usually null: the
    // simulation is complete without it, and every test that does not care about
    // mods pays nothing for them (DESIGN.md 6.4).
    IModHost* mods = nullptr;

    // Resolves an interned content id to its "mod-id/name" string. Installed by the
    // mod host when one attaches; without mods there is no content to name.
    const char* (*contentNameFn)(ContentId) = nullptr;

    const char* contentName(ContentId id) const {
        if (!contentNameFn || id == kNoContent) return "?";
        return contentNameFn(id);
    }

    // The name a registration meant for people, or null when there is none —
    // callers fall back to contentName's id. Same lifetime rules as above.
    const char* (*displayNameFn)(ContentId) = nullptr;

    const char* displayName(ContentId id) const {
        if (!displayNameFn || id == kNoContent) return nullptr;
        return displayNameFn(id);
    }

    // Tuning is an input to the simulation, not part of its state: the host
    // copies the loaded tables in, and Phase 8's parity handshake makes sure
    // both peers are running the same ones.
    TuningTables tuning;

    // The ball. Cached because nearly every system needs it and it is unique.
    entt::entity ball = entt::null;

    // Where the ball was at the end of the previous tick. Goal detection tests a
    // line crossing between the two, because a hard shot covers half a metre per
    // tick and containment testing would miss it entirely.
    Vec3 ballPreviousPos{};

    MatchState match;

    // Plumbing, not simulation state: the rules layer's OnGoal subscription.
    // Subscriptions live in the bus and are not snapshotted, so this is not part
    // of the rollback payload.
    SubscriptionId goalSubscription = kInvalidSubscription;

    // Items each team has earned but not yet been handed, per DESIGN.md 4.3.1.
    // A team pool rather than a grant to the fouled player: item pacing stays
    // owned by the item system (Phase 6), which draws from here, and the reward
    // reaches someone able to use it rather than a player lying on the floor.
    std::array<std::uint8_t, 2> pendingItemAwards{};
    std::array<ItemPocket, 2> teamItems{};

    // Saturating: a team cannot bank an unbounded stack of items from being
    // repeatedly fouled or from threading pass after pass.
    void awardItem(TeamId team) {
        if (team < 2 && pendingItemAwards[team] < 9) ++pendingItemAwards[team];
    }

    // Ticks before each team's next pickup may appear, so a run of off-ball fouls
    // pays out as a stream rather than a pile.
    std::array<TickCount, 2> itemSpawnCooldown{};

    // The registered item table, mirrored out of the mod layer into plain data the
    // tick can read. Fixed capacity because it is snapshotted with everything else,
    // and because a match with more than 32 item kinds is not the problem to solve.
    struct ItemTable {
        static constexpr int kMaxItems = 32;
        int count = 0;
        std::array<ContentId, kMaxItems> ids{};
        std::array<std::uint32_t, kMaxItems> weights{};

        void clear() { *this = ItemTable{}; }
        bool add(ContentId id, std::uint32_t weight) {
            for (int i = 0; i < count; ++i) {
                if (ids[i] == id) {   // re-registering replaces, per the override rules
                    weights[i] = weight;
                    return true;
                }
            }
            if (count >= kMaxItems) return false;
            ids[count] = id;
            weights[count] = weight;
            ++count;
            return true;
        }
        void remove(ContentId id) {
            for (int i = 0; i < count; ++i) {
                if (ids[i] != id) continue;
                for (int j = i; j + 1 < count; ++j) {
                    ids[j] = ids[j + 1];
                    weights[j] = weights[j + 1];
                }
                --count;
                return;
            }
        }
    };
    ItemTable itemTable;

    // --- roster (DESIGN.md 6.5, Phase 7) ------------------------------------
    // Characters and team presets, mirrored out of the mod layer into plain data
    // the tick can read. Fixed capacity for the same reason the item table is:
    // this is simulation state, so it is snapshotted with everything else, and a
    // roster that could allocate would have to be serialised rather than copied.
    struct CharacterDef {
        ContentId id = kNoContent;
        CStats stats;
        bool isCaptain = false;
        bool canKeep = false;   // eligible to be a goalkeeper
    };

    struct TeamPreset {
        static constexpr int kMaxMembers = 8;
        ContentId id = kNoContent;
        int count = 0;
        std::array<ContentId, kMaxMembers> members{};  // in squad order: keeper first
    };

    struct Roster {
        static constexpr int kMaxCharacters = 64;
        static constexpr int kMaxPresets = 16;

        int characterCount = 0;
        std::array<CharacterDef, kMaxCharacters> characters{};

        int presetCount = 0;
        std::array<TeamPreset, kMaxPresets> presets{};

        // Which preset each team is using. kNoContent means "whatever is
        // registered", which is what an unconfigured match gets.
        std::array<ContentId, 2> chosen{};

        void clear() { *this = Roster{}; }

        const CharacterDef* character(ContentId id) const {
            for (int i = 0; i < characterCount; ++i) {
                if (characters[static_cast<std::size_t>(i)].id == id) {
                    return &characters[static_cast<std::size_t>(i)];
                }
            }
            return nullptr;
        }

        const TeamPreset* preset(ContentId id) const {
            for (int i = 0; i < presetCount; ++i) {
                if (presets[static_cast<std::size_t>(i)].id == id) {
                    return &presets[static_cast<std::size_t>(i)];
                }
            }
            return nullptr;
        }

        bool addCharacter(const CharacterDef& definition) {
            for (int i = 0; i < characterCount; ++i) {
                if (characters[static_cast<std::size_t>(i)].id != definition.id) continue;
                characters[static_cast<std::size_t>(i)] = definition;  // re-registering replaces
                return true;
            }
            if (characterCount >= kMaxCharacters) return false;
            characters[static_cast<std::size_t>(characterCount++)] = definition;
            return true;
        }

        bool addPreset(const TeamPreset& preset) {
            for (int i = 0; i < presetCount; ++i) {
                if (presets[static_cast<std::size_t>(i)].id != preset.id) continue;
                presets[static_cast<std::size_t>(i)] = preset;
                return true;
            }
            if (presetCount >= kMaxPresets) return false;
            presets[static_cast<std::size_t>(presetCount++)] = preset;
            return true;
        }
    };
    Roster roster;

    // --- arenas (DESIGN.md 6.5) ---------------------------------------------
    // An arena is geometry plus the hazards it declares. The engine owns the
    // geometry, because collision and goal detection read it; the hazards are only
    // *named* here, and what one does stays with the mod that registered it.
    struct ArenaDef {
        static constexpr int kMaxHazards = 4;
        ContentId id = kNoContent;
        ArenaDesc desc;
        int hazardCount = 0;
        std::array<ContentId, kMaxHazards> hazards{};

        bool declares(ContentId hazard) const {
            for (int i = 0; i < hazardCount; ++i) {
                if (hazards[static_cast<std::size_t>(i)] == hazard) return true;
            }
            return false;
        }
    };

    struct ArenaTable {
        static constexpr int kMaxArenas = 16;
        int count = 0;
        std::array<ArenaDef, kMaxArenas> arenas{};
        ContentId chosen = kNoContent;

        void clear() { *this = ArenaTable{}; }

        const ArenaDef* find(ContentId id) const {
            for (int i = 0; i < count; ++i) {
                if (arenas[static_cast<std::size_t>(i)].id == id) {
                    return &arenas[static_cast<std::size_t>(i)];
                }
            }
            return nullptr;
        }

        bool add(const ArenaDef& arena) {
            for (int i = 0; i < count; ++i) {
                if (arenas[static_cast<std::size_t>(i)].id != arena.id) continue;
                arenas[static_cast<std::size_t>(i)] = arena;
                return true;
            }
            if (count >= kMaxArenas) return false;
            arenas[static_cast<std::size_t>(count++)] = arena;
            return true;
        }

        void remove(ContentId id) {
            for (int i = 0; i < count; ++i) {
                if (arenas[static_cast<std::size_t>(i)].id != id) continue;
                arenas[static_cast<std::size_t>(i)] = arenas[static_cast<std::size_t>(--count)];
                if (chosen == id) chosen = kNoContent;
                return;
            }
        }
    };
    ArenaTable arenaTable;

    // True when the active arena declares this hazard. Content asks this before
    // acting, so the same hazard mod can be installed and simply not fire in an
    // arena that never asked for it.
    bool arenaHasHazard(ContentId hazard) const {
        const ArenaDef* active = arenaTable.find(arenaTable.chosen);
        return active ? active->declares(hazard) : false;
    }

    // Which difficulty level from tuning/difficulty.lua the AI plays at. Match
    // setup rather than tuning, so changing it mid-session survives a tuning
    // reload. Starts deliberately past the end: reads clamp, so the default is
    // whatever level the Lua file defines last however many it defines.
    int aiDifficulty = DifficultyTuning::kMaxLevels - 1;

    const AIDifficulty& difficulty() const { return tuning.difficulty.level(aiDifficulty); }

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

// Whether an actual person is playing this team right now. The team pocket's
// buttons answer to it: AI teammates collect for a human but never spend for
// one. aiDriven humans (a dropped online peer) do not count.
bool teamHasHuman(const World& w, TeamId team);

}  // namespace fb
