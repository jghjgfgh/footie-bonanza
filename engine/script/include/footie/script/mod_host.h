#pragma once

// The mod host (DESIGN.md 6.2, 6.6, 6.7).
//
// Owns every loaded mod: its VM, its manifest, and the ledger of everything it has
// registered. The ledger is the whole trick behind clean disable and hot reload —
// unloading a mod is walking its ledger backwards, so there is exactly one place
// to update when the API grows something new that a mod can register.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "footie/core/event_catalog.h"
#include "footie/core/time.h"
#include "footie/script/lua_vm.h"
#include "footie/script/mod_manifest.h"
#include "footie/sim/mod_host.h"

namespace fb {

class World;

struct ModHostOptions {
    std::string modsDirectory = "mods";
    VmLimits limits{};

    // Seed for per-mod RNG substreams. Derived from the match seed by the caller so
    // two peers running the same match give their mods the same numbers.
    std::uint64_t seed = 0;

    // How long a mod sits out after an overrun, and how many strikes inside the
    // window before it stops coming back on its own (DESIGN.md 6.6).
    TickCount suspensionTicks = 60;
    int strikesBeforeDisable = 3;
    TickCount strikeWindowTicks = 600;
};

// What the host knows about one mod, for logs and the debug overlay.
struct ModStatus {
    std::string id;
    std::string name;
    std::string version;
    bool loaded = false;
    // The scripts as they were actually run, not the version string. Two players
    // can both have "crazy-bombs 1.2.0" and one of them can have edited it, which
    // is a difference the online parity diff has to be able to name.
    std::uint64_t sourceHash = 0;
    bool disabled = false;      // stopped until someone re-enables it
    bool suspended = false;     // sitting out an overrun
    int strikes = 0;
    std::size_t memoryBytes = 0;
    std::string lastError;
};

class ModHost final : public IModHost {
public:
    ModHost();
    ~ModHost() override;

    ModHost(const ModHost&) = delete;
    ModHost& operator=(const ModHost&) = delete;

    // Binds the host to a world and subscribes to the simulation event lane. The
    // world keeps a non-owning pointer back, so the host must outlive it.
    void attach(World& world);
    void detach();

    // Discovers, orders and runs every mod under the options' directory. Returns
    // how many loaded; failures are recorded per mod rather than aborting the set.
    int loadAll(const ModHostOptions& options);

    // Tears every mod down, walking each ledger. Safe to call mid-match.
    void unloadAll();

    // Reloads one mod in place: teardown, then load again from disk. Anything it
    // kept in Lua locals is gone; anything in `strikers.state` survives, which is
    // the same rule the rollback contract asks for (DESIGN.md 6.7, 6.10).
    bool reload(const std::string& id);

    // Re-runs any mod whose scripts changed on disk. Cheap enough to call a few
    // times a second; returns true if anything reloaded.
    bool pollForChanges();

    // IModHost.
    void tick(World& world) override;
    float itemUtility(World& world, EntityId user, ContentId item) override;

    // Every loaded mod's `strikers.state`, as one bounded blob, in load order and
    // with each table's keys in a canonical order — Lua's own iteration order is a
    // hash order and would put a different sequence of bytes in the snapshot on
    // each run for the same state.
    void saveModState(std::vector<std::uint8_t>& out) const override;
    bool restoreModState(std::span<const std::uint8_t> bytes) override;
    std::uint64_t modStateHash() const override;

    // Fire-and-forget presentation commands a mod asked for during the tick. The
    // simulation never reads them back, so nothing here can change a match; the
    // app drains them once per frame. Phase 8 dedupes by tick when rollback
    // re-simulates, which is why the tick travels with each one.
    struct FxCommand {
        std::string path;
        Tick tick = 0;
        float volume = 1.0f;
        float pitch = 1.0f;
        bool isAudio = true;
        Vec3 pos{};
        bool hasPos = false;
    };
    const std::vector<FxCommand>& drainCommands();

    std::vector<ModStatus> status() const;

    // Identity of the loaded content, for the online parity handshake
    // (DESIGN.md 3.7). Covers every loaded mod's id, version, script source and
    // whether it is disabled — everything that would make two peers simulate
    // differently. A mismatch refuses the session with a readable diff instead of
    // letting it become a desync twenty minutes later.
    std::uint64_t contentHash() const;

    // Reads a number out of a mod's `strikers.state`. That store is the only legal
    // home for match-affecting mod state (DESIGN.md 6.10), which makes it the only
    // thing worth inspecting from outside — for the debug overlay now, and for the
    // rollback snapshot in Phase 8.
    bool stateNumber(const std::string& modId, const std::string& key, double& out) const;
    const std::vector<std::string>& loadErrors() const { return loadErrors_; }
    int loadedCount() const;

    // Resolves an interned content id back to "mod-id/name", for logs and for
    // event payloads handed to mods.
    static std::string contentName(ContentId id);

    // The same lookup without a copy, for the display hook on World. Points into
    // the intern table, which only grows, so it stays valid for the process.
    static const char* contentNameCStr(ContentId id);

    // The human name a registration carried — "The Reds", not "reds" — or null
    // when the content never gave one. Registered content records it; screens
    // read it through World::displayName and fall back to the id's tail.
    static void internDisplayName(ContentId id, const std::string& name);
    static const char* contentDisplayNameCStr(ContentId id);
    static ContentId internContent(const std::string& name);

private:
    struct Impl;

    std::unique_ptr<Impl> impl_;
    std::vector<std::string> loadErrors_;
};

}  // namespace fb
