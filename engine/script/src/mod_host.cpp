#include "footie/script/mod_host.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>

#include <sol/sol.hpp>

#include "api_common.h"
#include "api_world.h"
#include "footie/core/hash.h"
#include "footie/core/log.h"
#include "footie/sim/world.h"
#include "mod_internal.h"

namespace fb {
namespace {

namespace fs = std::filesystem;

// Content ids are interned rather than hashed, so a collision is impossible and
// the reverse lookup an event payload needs is exact. Static because ids outlive
// any one host: a saved match referring to "base-items/bomb" must resolve the same
// way in the next session.
std::mutex& contentMutex() {
    static std::mutex mutex;
    return mutex;
}
std::vector<std::string>& contentNames() {
    static std::vector<std::string> names;
    return names;
}
std::map<std::string, ContentId>& contentIds() {
    static std::map<std::string, ContentId> ids;
    return ids;
}

std::int64_t fileWriteTime(const fs::path& path) {
    std::error_code ec;
    const auto time = fs::last_write_time(path, ec);
    if (ec) return 0;
    return time.time_since_epoch().count();
}

std::string readFile(const fs::path& path, bool& ok) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        ok = false;
        return {};
    }
    std::ostringstream buffer;
    buffer << file.rdbuf();
    ok = true;
    return buffer.str();
}

// FNV-1a over the mod id, mixed into the match seed. Any stable hash would do; the
// requirement is only that it does not depend on load order, so that installing an
// unrelated mod cannot change the numbers this one draws.
std::uint64_t seedForMod(std::uint64_t matchSeed, const std::string& id) {
    std::uint64_t hash = 1469598103934665603ull;
    for (const char c : id) {
        hash ^= static_cast<unsigned char>(c);
        hash *= 1099511628211ull;
    }
    return matchSeed ^ hash;
}

// Rejects anything that cannot be snapshotted. The rollback contract (DESIGN.md
// 6.10) says match-affecting state lives in `strikers.state` as plain data; this
// is where that stops being a documentation promise. Depth-limited, because a
// self-referential table would otherwise recurse forever.
bool isPlainData(const sol::object& value, int depth, std::string& why) {
    switch (value.get_type()) {
        case sol::type::number:
        case sol::type::string:
        case sol::type::boolean:
        case sol::type::lua_nil:
            return true;
        case sol::type::table: {
            if (depth > 8) {
                why = "nested deeper than 8 levels";
                return false;
            }
            for (const auto& [key, entry] : value.as<sol::table>()) {
                const sol::type keyType = key.get_type();
                if (keyType != sol::type::number && keyType != sol::type::string) {
                    why = "table keys must be numbers or strings";
                    return false;
                }
                if (!isPlainData(entry, depth + 1, why)) return false;
            }
            return true;
        }
        default:
            why = "only numbers, strings, booleans and tables of those may be stored";
            return false;
    }
}

// A rough serialized size, for the 64 KB budget. Rough is the point: an exact
// figure would cost more than it tells us, and the budget exists to catch a mod
// treating the store as a database, not to bill it to the byte.
std::size_t approximateSize(const sol::object& value, int depth = 0) {
    switch (value.get_type()) {
        case sol::type::number:  return 8;
        case sol::type::boolean: return 1;
        case sol::type::string:  return value.as<std::string>().size() + 2;
        case sol::type::table: {
            if (depth > 8) return 0;
            std::size_t total = 16;
            for (const auto& [key, entry] : value.as<sol::table>()) {
                total += approximateSize(key, depth + 1) + approximateSize(entry, depth + 1);
            }
            return total;
        }
        default: return 0;
    }
}

constexpr std::size_t kStateBudgetBytes = 64u * 1024u;

}  // namespace

std::string ModHost::contentName(ContentId id) {
    std::lock_guard<std::mutex> lock(contentMutex());
    const auto index = static_cast<std::size_t>(id);
    if (id == kNoContent || index > contentNames().size()) return {};
    return contentNames()[index - 1];
}

const char* ModHost::contentNameCStr(ContentId id) {
    std::lock_guard<std::mutex> lock(contentMutex());
    const auto index = static_cast<std::size_t>(id);
    if (id == kNoContent || index > contentNames().size()) return "?";
    return contentNames()[index - 1].c_str();
}

ContentId ModHost::internContent(const std::string& name) {
    if (name.empty()) return kNoContent;
    std::lock_guard<std::mutex> lock(contentMutex());
    auto found = contentIds().find(name);
    if (found != contentIds().end()) return found->second;

    contentNames().push_back(name);
    const auto id = static_cast<ContentId>(contentNames().size());
    contentIds().emplace(name, id);
    return id;
}

struct ModHost::Impl {
    std::vector<ModHost::FxCommand> commands;
    std::vector<ModHost::FxCommand> drained;

    // Held by address rather than by value in the bindings: the host outlives any
    // one match, and a lambda that captured a World& would dangle at the next one.
    World* world = nullptr;
    ModHostOptions options;
    std::vector<std::unique_ptr<Mod>> mods;   // load order
    SubscriptionId busSubscription = kInvalidSubscription;
    std::uint64_t nextHandleId = 1;

    // Guards against a mod being torn down while its own callback is running —
    // a reload triggered from inside a mod's event handler, for instance.
    bool dispatching = false;

    Mod* find(const std::string& id) {
        for (auto& mod : mods) {
            if (mod->manifest.id == id) return mod.get();
        }
        return nullptr;
    }

    Tick currentTick() const { return world ? world->tick : 0; }

    // One place where a failed callback becomes a consequence, so "your mod is
    // slow" and "your mod is broken" cannot drift apart (DESIGN.md 6.6).
    void recordFailure(Mod& mod, const VmResult& result) {
        mod.lastError = result.message;

        const Tick now = currentTick();
        if (mod.strikes == 0 || now - mod.firstStrikeTick > options.strikeWindowTicks) {
            mod.strikes = 0;
            mod.firstStrikeTick = now;
        }
        ++mod.strikes;

        if (result.error == VmError::BudgetExceeded) {
            mod.suspendedUntil = now + options.suspensionTicks;
            logWarn("mod '{}' overran its budget; suspended for {} ticks", mod.manifest.id,
                    options.suspensionTicks);
        } else {
            logError("mod '{}': {}", mod.manifest.id, result.message);
        }

        if (mod.strikes >= options.strikesBeforeDisable) {
            mod.disabled = true;
            logError("mod '{}' disabled after {} failures", mod.manifest.id, mod.strikes);
        }
    }

    void callHandler(Mod& mod, const sol::protected_function& handler, const sol::object& arg) {
        if (!mod.runnable(currentTick()) || !handler.valid()) return;

        const sol::protected_function_result result =
            arg.valid() ? handler(arg) : handler();
        if (result.valid()) return;

        // sol2 has already caught the error; ask the VM which kind it was so the
        // budget hook's error is not mistaken for a mod bug.
        const sol::error err = result;
        VmResult failure{VmError::Runtime, err.what()};
        if (std::string(err.what()).find("instruction budget exceeded") != std::string::npos) {
            failure.error = VmError::BudgetExceeded;
        }
        recordFailure(mod, failure);
    }

    // Items and projectiles hand control back to the mod that defined them. Routed
    // through the event stream like everything else rather than through a private
    // hook, so the same thing happens whether the engine or another mod caused it.
    void routeToOwner(const EventEnvelope& envelope) {
        if (const auto* used = std::get_if<OnItemUse>(&envelope.payload)) {
            for (auto& mod : mods) {
                if (!mod->runnable(currentTick())) continue;
                const auto item = mod->items.find(used->itemDefId);
                if (item == mod->items.end() || !item->second.onUse.valid()) continue;
                sol::state_view lua(mod->vm.state());
                callHandler(*mod, item->second.onUse,
                            sol::make_object(lua, static_cast<std::uint32_t>(used->player)));
            }
            return;
        }

        if (const auto* hit = std::get_if<OnHazardHit>(&envelope.payload)) {
            for (auto& mod : mods) {
                if (!mod->runnable(currentTick())) continue;
                const auto found = mod->projectileCallbacks.find(hit->hazardEntity);
                if (found == mod->projectileCallbacks.end()) continue;

                sol::state_view lua(mod->vm.state());
                if (hit->victim != kNoEntity && found->second.onHitPlayer.valid()) {
                    callHandler(*mod, found->second.onHitPlayer,
                                sol::make_object(lua, static_cast<std::uint32_t>(hit->victim)));
                } else if (hit->victim == kNoEntity && found->second.onHitGround.valid()) {
                    callHandler(*mod, found->second.onHitGround, sol::object{});
                }

                // The projectile is gone by the time this lands, so its ledger entry
                // and callbacks go with it.
                mod->projectileCallbacks.erase(found);
                std::erase(mod->ledger.entities, hit->hazardEntity);
            }
        }
    }

    void dispatch(const EventEnvelope& envelope) {
        if (!world) return;
        const std::size_t index = envelope.payload.index();

        routeToOwner(envelope);

        dispatching = true;
        // Load order, then registration order within a mod. Both are lists, never
        // maps: subscriber order is part of the deterministic contract.
        for (auto& mod : mods) {
            if (!mod->runnable(currentTick())) continue;

            sol::state_view lua(mod->vm.state());
            sol::object payload;  // built lazily, only for mods that want this event
            for (const ModLedger::Subscription& subscription : mod->ledger.subscriptions) {
                if (subscription.eventIndex != index) continue;
                if (!payload.valid()) payload = eventToTable(lua, envelope.payload);
                callHandler(*mod, subscription.handler, payload);
            }
        }
        dispatching = false;
    }

    void runTimers(Mod& mod) {
        const Tick now = currentTick();

        // Collected first: a timer callback may add or cancel timers, and mutating
        // the list mid-iteration is how that turns into a crash.
        std::vector<ModLedger::Timer*> due;
        for (ModLedger::Timer& timer : mod.ledger.timers) {
            if (timer.dueTick <= now) due.push_back(&timer);
        }
        if (due.empty()) return;

        std::vector<std::uint64_t> expired;
        std::vector<std::pair<std::uint64_t, sol::protected_function>> toRun;
        for (ModLedger::Timer* timer : due) {
            toRun.emplace_back(timer->id, timer->handler);
            if (timer->interval > 0) {
                timer->dueTick = now + timer->interval;
            } else {
                expired.push_back(timer->id);
            }
        }
        for (const std::uint64_t id : expired) {
            std::erase_if(mod.ledger.timers,
                          [id](const ModLedger::Timer& t) { return t.id == id; });
        }
        for (auto& [id, handler] : toRun) callHandler(mod, handler, sol::object{});
    }

    void installApi(Mod& mod);
    bool loadMod(const ModManifest& manifest, std::string& error);
    void unloadMod(Mod& mod);
};

// --- the API surface ------------------------------------------------------------
//
// Split by concern but installed in one pass, because the `strikers` table has to
// be complete before the entry point runs — a mod that finds half an API at load
// time gets errors that have nothing to do with its own code.
void ModHost::Impl::installApi(Mod& mod) {
    sol::state_view lua(mod.vm.state());
    sol::table strikers = lua.create_named_table("strikers");

    Mod* self = &mod;
    Impl* host = this;

    // --- identity -----------------------------------------------------------
    sol::table modTable = strikers.create_named("mod");
    modTable.set_function("id", [self]() { return self->manifest.id; });
    modTable.set_function("version", [self]() { return self->manifest.version; });
    modTable.set_function("api_version", []() { return kModApiVersion; });

    // --- logging ------------------------------------------------------------
    // Prefixed with the mod id, always. A log line whose origin is ambiguous is
    // worse than no log line when four mods are running.
    sol::table log = strikers.create_named("log");
    log.set_function("info", [self](const std::string& message) {
        logInfo("[{}] {}", self->manifest.id, message);
    });
    log.set_function("warn", [self](const std::string& message) {
        logWarn("[{}] {}", self->manifest.id, message);
    });
    log.set_function("error", [self](const std::string& message) {
        logError("[{}] {}", self->manifest.id, message);
    });

    // --- events -------------------------------------------------------------
    sol::table events = strikers.create_named("events");
    events.set_function(
        "subscribe", [self, host](const std::string& name, sol::protected_function handler) {
            const std::size_t index = eventIndexFromName(name);
            if (index >= kEventTypeCount) {
                throw sol::error("unknown event '" + name + "'");
            }
            if (!handler.valid()) throw sol::error("subscribe needs a function");

            const std::uint64_t id = host->nextHandleId++;
            self->ledger.subscriptions.push_back({id, index, std::move(handler)});
            return id;
        });
    events.set_function("unsubscribe", [self](std::uint64_t id) {
        const auto before = self->ledger.subscriptions.size();
        std::erase_if(self->ledger.subscriptions,
                      [id](const ModLedger::Subscription& s) { return s.id == id; });
        return self->ledger.subscriptions.size() != before;
    });

    // --- timers -------------------------------------------------------------
    // Tick-based, never wall-clock: a timer that fired on real time would put a
    // different number of callbacks into a slow-motion tick than a normal one.
    sol::table timer = strikers.create_named("timer");
    timer.set_function("after", [self, host](double ticks, sol::protected_function handler) {
        if (!handler.valid()) throw sol::error("timer.after needs a function");
        const auto delay = static_cast<TickCount>(std::max(0.0, ticks));
        const std::uint64_t id = host->nextHandleId++;
        self->ledger.timers.push_back({id, host->currentTick() + delay, 0, std::move(handler)});
        return id;
    });
    timer.set_function("every", [self, host](double ticks, sol::protected_function handler) {
        if (!handler.valid()) throw sol::error("timer.every needs a function");
        const auto interval = static_cast<TickCount>(std::max(1.0, ticks));
        const std::uint64_t id = host->nextHandleId++;
        self->ledger.timers.push_back(
            {id, host->currentTick() + interval, interval, std::move(handler)});
        return id;
    });
    timer.set_function("cancel", [self](std::uint64_t id) {
        const auto before = self->ledger.timers.size();
        std::erase_if(self->ledger.timers, [id](const ModLedger::Timer& t) { return t.id == id; });
        return self->ledger.timers.size() != before;
    });

    // --- rng ----------------------------------------------------------------
    // The only randomness a mod gets: math.random is removed, and this stream is
    // seeded per mod so its draws cannot be perturbed by another mod's.
    sol::table rng = strikers.create_named("rng");
    rng.set_function("random", [self]() { return self->rng.unitFloat(); });
    rng.set_function("range", [self](double lo, double hi) -> int {
        const auto low = static_cast<std::int32_t>(lo);
        const auto high = static_cast<std::int32_t>(hi);
        if (high < low) throw sol::error("rng.range needs lo <= hi");
        return self->rng.range(low, high);
    });

    // --- time ---------------------------------------------------------------
    sol::table time = strikers.create_named("time");
    time.set_function("tick", [host]() { return static_cast<double>(host->currentTick()); });
    time.set_function("seconds", [host]() {
        return static_cast<double>(host->currentTick()) / static_cast<double>(kTicksPerSecond);
    });

    // os.clock is the one member of `os` the sandbox keeps, shimmed to sim time so
    // that a mod timing its own work cannot observe wall clock and desync.
    sol::table os = lua.create_named_table("os");
    os.set_function("clock", [host]() {
        return static_cast<double>(host->currentTick()) / static_cast<double>(kTicksPerSecond);
    });

    // --- rollback-safe state (DESIGN.md 6.10) --------------------------------
    // Host-owned, and guarded by a proxy so the contract is enforced at the write
    // rather than discovered as a desync months later. The backing table is not
    // reachable from Lua: the proxy is what `strikers.state` refers to.
    sol::table backing = lua.create_table();
    lua.registry()["footie.state"] = backing;

    sol::table proxy = lua.create_table();
    sol::table meta = lua.create_table();
    meta[sol::meta_function::index] = [backing](sol::table, sol::object key) {
        return backing[key].get<sol::object>();
    };
    meta[sol::meta_function::new_index] = [backing](sol::table, sol::object key,
                                                    sol::object value) mutable {
        const sol::type keyType = key.get_type();
        if (keyType != sol::type::string && keyType != sol::type::number) {
            throw sol::error("strikers.state keys must be strings or numbers");
        }
        std::string why;
        if (!isPlainData(value, 0, why)) {
            throw sol::error("strikers.state holds plain data only: " + why);
        }
        const std::size_t projected = approximateSize(backing) + approximateSize(value);
        if (projected > kStateBudgetBytes) {
            throw sol::error("strikers.state exceeds its 64 KB budget");
        }
        backing[key] = value;
    };
    meta[sol::meta_function::length] = [backing]() { return backing.size(); };
    meta[sol::meta_function::pairs] = [backing](sol::this_state s) {
        sol::state_view view(s);
        return std::make_tuple(view["next"], backing, sol::lua_nil);
    };
    proxy[sol::metatable_key] = meta;
    strikers["state"] = proxy;

    // --- engine tuning (read-only) -------------------------------------------
    sol::table tuning = strikers.create_named("tuning");
    tuning.set_function("get", [host](const std::string& path) -> sol::optional<float> {
        if (!host->world) return sol::nullopt;
        const TuningTables& t = host->world->tuning;

        // A curated list rather than reflection over the structs. These names are
        // an API surface: they should change on purpose, with a note, and not
        // because someone renamed a C++ field.
        const std::map<std::string, float> values{
            {"movement.walk_speed", t.movement.walkSpeed},
            {"movement.sprint_speed", t.movement.sprintSpeed},
            {"movement.carrier_speed_scale", t.movement.carrierSpeedScale},
            {"movement.dodge_speed", t.movement.dodgeSpeed},
            {"ball.radius", t.ball.radius},
            {"ball.shot_speed_max", t.ball.shotSpeedMax},
            {"combat.heavy_reach", t.combat.heavyReach},
            {"combat.slide_reach", t.combat.slideReach},
            {"combat.knockback_hard", t.combat.knockbackHardSpeed},
            {"combat.knockback_soft", t.combat.knockbackSoftSpeed},
            {"combat.knockdown_ticks", static_cast<float>(t.combat.knockdownTicks)},
            {"combat.soft_stun_ticks", static_cast<float>(t.combat.softStunTicks)},
            {"keeper.smother_radius", t.keeper.smotherRadius},
            {"super.shot_speed", t.super.shotSpeed},
        };
        const auto found = values.find(path);
        if (found == values.end()) return sol::nullopt;
        return found->second;
    });
}

ModHost::ModHost() : impl_(std::make_unique<Impl>()) {}

ModHost::~ModHost() {
    unloadAll();
    detach();
}

void ModHost::attach(World& world) {
    detach();
    impl_->world = &world;
    world.mods = this;
    world.contentNameFn = &ModHost::contentNameCStr;

    // One subscription for the whole catalog, routed internally. Subscribing per
    // event type would make the bus's own subscriber order depend on which mods
    // happened to want which events.
    impl_->busSubscription = world.bus.subscribeSimAll(
        [this](const EventEnvelope& envelope) { impl_->dispatch(envelope); });
}

void ModHost::detach() {
    if (!impl_->world) return;
    if (impl_->busSubscription != kInvalidSubscription) {
        impl_->world->bus.unsubscribe(impl_->busSubscription);
        impl_->busSubscription = kInvalidSubscription;
    }
    if (impl_->world->mods == this) {
        impl_->world->mods = nullptr;
        impl_->world->contentNameFn = nullptr;
    }
    impl_->world = nullptr;
}

bool ModHost::Impl::loadMod(const ModManifest& manifest, std::string& error) {
    auto mod = std::make_unique<Mod>();
    mod->manifest = manifest;
    mod->rng = Pcg32(seedForMod(options.seed, manifest.id));

    if (!mod->vm.open(options.limits)) {
        error = manifest.id + ": could not create a Lua state";
        return false;
    }

    installApi(*mod);
    installWorldApi(*mod, WorldApiContext{&world, &commands});

    const fs::path entry = fs::path(manifest.directory) / manifest.entry;
    bool ok = false;
    const std::string source = readFile(entry, ok);
    if (!ok) {
        error = manifest.id + ": cannot read " + manifest.entry;
        return false;
    }
    mod->scriptTimes[entry.string()] = fileWriteTime(entry);
    mod->sourceHash = hashBytes(source.data(), source.size());

    const VmResult result = mod->vm.run(source, manifest.id + "/" + manifest.entry);
    if (!result) {
        error = manifest.id + ": " + result.message;
        return false;
    }

    mods.push_back(std::move(mod));
    return true;
}

void ModHost::Impl::unloadMod(Mod& mod) {
    // Entities first, while the world is still the one they were spawned into.
    if (world) {
        for (const EntityId id : mod.ledger.entities) {
            const entt::entity entity = World::fromId(id);
            if (world->registry.valid(entity)) world->registry.destroy(entity);
        }
    }
    if (world) {
        for (const ContentId id : mod.ledger.content) world->itemTable.remove(id);

        // Characters and presets go too. A mod that is gone should not still be
        // deciding who is on the pitch next kickoff.
        World::Roster& roster = world->roster;
        for (const ContentId id : mod.ledger.content) {
            for (int i = 0; i < roster.characterCount; ++i) {
                if (roster.characters[static_cast<std::size_t>(i)].id != id) continue;
                roster.characters[static_cast<std::size_t>(i)] =
                    roster.characters[static_cast<std::size_t>(--roster.characterCount)];
                break;
            }
            for (int i = 0; i < roster.presetCount; ++i) {
                if (roster.presets[static_cast<std::size_t>(i)].id != id) continue;
                roster.presets[static_cast<std::size_t>(i)] =
                    roster.presets[static_cast<std::size_t>(--roster.presetCount)];
                break;
            }
            for (ContentId& chosen : roster.chosen) {
                if (chosen == id) chosen = kNoContent;
            }
            world->arenaTable.remove(id);
        }
    }
    // Handlers hold references into the VM, so they have to go before it closes.
    mod.items.clear();
    mod.projectileCallbacks.clear();
    mod.ledger.clear();
    mod.vm.close();
}

int ModHost::loadAll(const ModHostOptions& options) {
    unloadAll();
    loadErrors_.clear();
    impl_->options = options;

    ModDiscovery discovery = discoverMods(options.modsDirectory);
    for (const std::string& error : discovery.errors) {
        loadErrors_.push_back(error);
        logError("mod manifest: {}", error);
    }

    ModLoadOrder order = resolveLoadOrder(std::move(discovery.manifests));
    for (const auto& [id, reason] : order.rejected) {
        loadErrors_.push_back(id + ": " + reason);
        logError("mod '{}' not loaded: {}", id, reason);
    }

    int loaded = 0;
    for (const ModManifest& manifest : order.ordered) {
        std::string error;
        if (impl_->loadMod(manifest, error)) {
            ++loaded;
            logInfo("mod '{}' {} loaded", manifest.id, manifest.version);
        } else {
            loadErrors_.push_back(error);
            logError("{}", error);
        }
    }
    return loaded;
}

void ModHost::unloadAll() {
    for (auto& mod : impl_->mods) impl_->unloadMod(*mod);
    impl_->mods.clear();
}

bool ModHost::reload(const std::string& id) {
    Mod* existing = impl_->find(id);
    if (!existing) return false;

    // Re-read the manifest too: a reload that ignored it would keep running with
    // stale dependencies and a stale entry point.
    const fs::path manifestPath = fs::path(existing->manifest.directory) / "mod.lua";
    ModManifest manifest;
    std::string error;
    if (!parseModManifest(manifestPath.string(), manifest, error)) {
        logError("reload '{}': {}", id, error);
        return false;
    }

    impl_->unloadMod(*existing);
    std::erase_if(impl_->mods, [&id](const std::unique_ptr<Mod>& m) {
        return m->manifest.id == id;
    });

    if (!impl_->loadMod(manifest, error)) {
        loadErrors_.push_back(error);
        logError("reload '{}': {}", id, error);
        return false;
    }
    logInfo("mod '{}' reloaded", id);
    return true;
}

bool ModHost::pollForChanges() {
    // Reloading mutates the mod list, so the candidates are chosen first.
    std::vector<std::string> stale;
    for (const auto& mod : impl_->mods) {
        for (const auto& [path, stamp] : mod->scriptTimes) {
            if (fileWriteTime(path) != stamp) {
                stale.push_back(mod->manifest.id);
                break;
            }
        }
    }
    bool any = false;
    for (const std::string& id : stale) any = reload(id) || any;
    return any;
}

void ModHost::tick(World& world) {
    const Tick now = world.tick;

    for (auto& mod : impl_->mods) {
        if (mod->disabled) continue;

        if (now < mod->suspendedUntil) continue;
        if (mod->suspendedUntil != 0 && now == mod->suspendedUntil) {
            logInfo("mod '{}' resumed", mod->manifest.id);
            mod->suspendedUntil = 0;
        }

        // One budget per mod per tick, armed here: a mod cannot spread an
        // unbounded loop across several callbacks and stay under the limit.
        mod->vm.resetBudget();
        impl_->runTimers(*mod);
        mod->vm.stepGc();
    }
}

float ModHost::itemUtility(World& world, EntityId user, ContentId item) {
    // Asked of the mod that defined the item, which is the only one entitled to an
    // opinion about it. A hook that errors costs its mod a strike like any other
    // callback and leaves the engine to guess, rather than freezing the AI.
    for (auto& mod : impl_->mods) {
        if (!mod->runnable(world.tick)) continue;
        const auto found = mod->items.find(item);
        if (found == mod->items.end() || !found->second.aiUtility.valid()) continue;

        sol::state_view lua(mod->vm.state());
        sol::table context = lua.create_table();
        context["enemy_carrier_dist"] = 1000.0f;

        // The one thing every item's utility hook is likely to want: how far away
        // the nearest opposing carrier is.
        if (world.registry.valid(world.ball)) {
            const auto& ball = world.registry.get<CBall>(world.ball);
            const entt::entity carrier = World::fromId(ball.carrier);
            const entt::entity self = World::fromId(user);
            if (ball.mode == BallMode::Carried && world.registry.valid(carrier) &&
                world.registry.valid(self)) {
                const auto* carrierTeam = world.registry.try_get<CTeam>(carrier);
                const auto* selfTeam = world.registry.try_get<CTeam>(self);
                if (carrierTeam && selfTeam && carrierTeam->team != selfTeam->team) {
                    context["enemy_carrier_dist"] =
                        distance(world.registry.get<CTransform>(carrier).pos,
                                 world.registry.get<CTransform>(self).pos);
                }
            }
        }

        const sol::protected_function_result result =
            found->second.aiUtility(static_cast<std::uint32_t>(user), context);
        if (!result.valid()) {
            const sol::error err = result;
            impl_->recordFailure(*mod, VmResult{VmError::Runtime, err.what()});
            return -1.0f;
        }
        const sol::optional<float> value = result;
        return value ? *value : -1.0f;
    }
    return -1.0f;
}

int ModHost::loadedCount() const {
    int count = 0;
    for (const auto& mod : impl_->mods) {
        if (mod->vm.isOpen()) ++count;
    }
    return count;
}

bool ModHost::stateNumber(const std::string& modId, const std::string& key, double& out) const {
    for (const auto& mod : impl_->mods) {
        if (mod->manifest.id != modId || !mod->vm.isOpen()) continue;
        sol::state_view lua(mod->vm.state());
        sol::optional<sol::table> backing = lua.registry()["footie.state"];
        if (!backing) return false;
        sol::optional<double> value = (*backing)[key];
        if (!value) return false;
        out = *value;
        return true;
    }
    return false;
}

const std::vector<ModHost::FxCommand>& ModHost::drainCommands() {
    impl_->drained.swap(impl_->commands);
    impl_->commands.clear();
    return impl_->drained;
}

std::uint64_t ModHost::contentHash() const {
    // Load order, not sorted order. Mods are loaded in dependency order, and two
    // peers whose load orders differ are running different content whatever the set
    // contains — so the hash should say so rather than paper over it.
    StateHasher h;
    for (const auto& mod : impl_->mods) {
        h.text(mod->manifest.id);
        h.text(mod->manifest.version);
        h.value(mod->sourceHash);
        h.value(mod->disabled);
    }
    return h.digest();
}

std::vector<ModStatus> ModHost::status() const {
    std::vector<ModStatus> out;
    out.reserve(impl_->mods.size());
    for (const auto& mod : impl_->mods) {
        ModStatus status;
        status.id = mod->manifest.id;
        status.name = mod->manifest.name;
        status.version = mod->manifest.version;
        status.loaded = mod->vm.isOpen();
        status.disabled = mod->disabled;
        status.suspended = impl_->currentTick() < mod->suspendedUntil;
        status.strikes = mod->strikes;
        status.memoryBytes = mod->vm.bytesInUse();
        status.lastError = mod->lastError;
        out.push_back(std::move(status));
    }
    return out;
}

}  // namespace fb
