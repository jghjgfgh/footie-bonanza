#pragma once

// Host-internal view of a loaded mod. Not part of the public header, because
// nothing outside engine/script should be able to reach into a mod's VM.

#include <sol/sol.hpp>

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "footie/core/event_catalog.h"
#include "footie/core/rng.h"
#include "footie/core/time.h"
#include "footie/script/lua_vm.h"
#include "footie/script/mod_manifest.h"

namespace fb {

class World;

// Everything a mod has registered, so unloading it is walking one list rather
// than remembering every subsystem it might have touched (DESIGN.md 6.7).
struct ModLedger {
    // Event subscriptions, bucketed by catalog index and kept in registration
    // order — the order handlers run in has to be decidable, not hash-ordered.
    struct Subscription {
        std::uint64_t id = 0;
        std::size_t eventIndex = 0;
        sol::protected_function handler;
    };
    std::vector<Subscription> subscriptions;

    struct Timer {
        std::uint64_t id = 0;
        Tick dueTick = 0;
        TickCount interval = 0;  // 0 = one-shot
        sol::protected_function handler;
    };
    std::vector<Timer> timers;

    // Handlers kept alive by timer id, so a rollback can put a timer back.
    //
    // A snapshot cannot hold a Lua function, and it does not need to: what has to
    // rewind is the *schedule* — which timers are live and when they are next due —
    // and the functions are still sitting in the VM either way. Entries outlive
    // their timers by a wide margin because a rollback restores a moment when the
    // timer existed, and are pruned well past any possible rollback window so a mod
    // that arms a timer every tick cannot grow this without bound.
    struct RetainedHandler {
        sol::protected_function handler;
        Tick retiredAt = 0;      // 0 while the timer is still live
    };
    std::map<std::uint64_t, RetainedHandler> timerHandlers;

    // Entities this mod spawned. Despawned on unload, which is what makes a mod
    // deletable mid-match without leaving props on the pitch.
    std::vector<EntityId> entities;

    // Content ids registered by this mod, in registration order.
    std::vector<ContentId> content;

    void clear() {
        subscriptions.clear();
        timers.clear();
        // Along with the timers, and for a reason worth stating: these hold Lua
        // references, and a reference released after its state is closed is a
        // segfault at teardown rather than an error anywhere near the cause.
        timerHandlers.clear();
        entities.clear();
        content.clear();
    }
};

// An item as content sees it: the engine knows an id and a weight, the mod knows
// what using it does.
struct ModItem {
    ContentId id = kNoContent;
    std::string name;
    std::uint32_t spawnWeight = 10;
    sol::protected_function onUse;
    sol::protected_function aiUtility;
};

struct Mod {
    ModManifest manifest;
    LuaVm vm;
    ModLedger ledger;

    // Per-mod RNG substream. Seeded from the match seed and the mod id, so adding
    // or removing a mod cannot shift the numbers any other mod sees.
    Pcg32 rng;

    // Suspension and strikes (DESIGN.md 6.6).
    bool disabled = false;         // stopped until someone re-enables it
    Tick suspendedUntil = 0;
    int strikes = 0;
    Tick firstStrikeTick = 0;
    std::string lastError;

    // Content this mod defined, and the Lua side of entities it spawned. Both are
    // held host-side because the simulation must never hold a Lua function.
    std::map<ContentId, ModItem> items;

    struct ProjectileCallbacks {
        sol::protected_function onHitPlayer;
        sol::protected_function onHitGround;
        // The tick this projectile was first noticed to be gone, or 0 while it is
        // still alive. Entries are swept on a delay rather than dropped the moment
        // the projectile lands, because "it landed" is a fact a rollback can undo:
        // see sweepDeadSpawns.
        Tick goneSince = 0;
    };
    std::map<EntityId, ProjectileCallbacks> projectileCallbacks;

    // Script mtimes, for hot reload.
    std::map<std::string, std::int64_t> scriptTimes;

    // Hash of the script source as it was actually run. Not the mtime and not the
    // version string: two players can both have "crazy-bombs 1.2.0" and one of them
    // can have edited it, and the parity handshake has to catch that before kickoff
    // rather than let it surface as a desync in the second half.
    std::uint64_t sourceHash = 0;

    bool runnable(Tick tick) const { return !disabled && tick >= suspendedUntil; }
};

}  // namespace fb
