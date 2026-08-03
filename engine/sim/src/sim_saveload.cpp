#include "footie/sim/sim_saveload.h"

#include <cstring>

#include "footie/core/hash.h"

#include "footie/core/log.h"
#include "footie/sim/world.h"

namespace fb {
namespace {

// The complete list of components that make up simulation state. Anything
// missing here silently fails to roll back, so this list and the
// FOOTIE_ASSERT_COMPONENT block in components.h must stay in step. The
// save/restore invariance test is what catches a component added to one and not
// the other: a missed component shows up as a hash mismatch after a restore.
// Identifies the format and catches a buffer that is not a snapshot at all.
// Bump when the layout changes so an old snapshot is refused rather than
// misread.
inline constexpr std::uint64_t kSnapshotMagic = 0x464F4F5449455F31ULL;  // "FOOTIE_1"


// Binary archives. Everything written is trivially copyable by construction —
// that constraint is exactly why components are required to be memcpy-able.
struct OutputArchive {
    std::vector<std::uint8_t>& out;

    template <typename T>
    void operator()(const T& value) {
        static_assert(std::is_trivially_copyable_v<T>,
                      "simulation state must be trivially copyable to be snapshotted");
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(&value);
        out.insert(out.end(), bytes, bytes + sizeof(T));
    }

    void write(const void* data, std::size_t size) {
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        out.insert(out.end(), bytes, bytes + size);
    }
};

struct InputArchive {
    const std::vector<std::uint8_t>& in;
    std::size_t offset = 0;
    bool failed = false;

    std::size_t remaining() const { return offset <= in.size() ? in.size() - offset : 0; }

    template <typename T>
    void operator()(T& value) {
        if (offset + sizeof(T) > in.size()) {
            failed = true;
            value = T{};
            return;
        }
        std::memcpy(&value, in.data() + offset, sizeof(T));
        offset += sizeof(T);
    }

    bool read(void* data, std::size_t size) {
        if (offset + size > in.size()) {
            failed = true;
            return false;
        }
        std::memcpy(data, in.data() + offset, size);
        offset += size;
        return true;
    }
};

// A comma fold rather than a chained call: the chain cannot be pack-expanded,
// and the fold guarantees the components are visited in list order, which is
// what makes the byte layout match between save and restore.
template <typename Archive, typename... Ts>
void snapshotComponents(const entt::registry& registry, Archive& archive, ComponentList<Ts...>) {
    auto snapshot = entt::snapshot{registry};
    snapshot.get<entt::entity>(archive);
    (snapshot.template get<Ts>(archive), ...);
}

template <typename Archive, typename... Ts>
void loadComponents(entt::registry& registry, Archive& archive, ComponentList<Ts...>) {
    auto loader = entt::snapshot_loader{registry};
    loader.get<entt::entity>(archive);
    (loader.template get<Ts>(archive), ...);
}

}  // namespace

void saveSimState(const World& world, SimSnapshotState& out) {
    out.tick = world.tick;
    out.bytes.clear();
    // Reserve generously: reallocating during a per-tick snapshot is exactly
    // the kind of cost the rollback budget cannot absorb.
    out.bytes.reserve(64 * 1024);

    OutputArchive archive{out.bytes};

    // Scalars first, in a fixed order matched exactly by the loader.
    archive(kSnapshotMagic);
    archive(world.tick);
    archive(world.rng);
    archive(world.humanSlots);
    archive(world.pendingItemAwards);
    archive(world.teamItems);

    // Match state that lives outside the registry. Missing one is a desync that
    // only shows up online: itemSpawnCooldown was absent, so a peer that rolled
    // back decremented it once per re-simulated tick and started spawning pickups
    // on different ticks from its opponent.
    //
    // The registration tables — roster, arenas, item definitions — are deliberately
    // *not* here. They are content, fixed before kickoff, and six kilobytes of them
    // per tick is six kilobytes of memcpy per tick for data that cannot change.
    // Registering content mid-match is a hot-reload operation, which already
    // invalidates a session rather than being something rollback has to survive.
    archive(world.itemSpawnCooldown);
    archive(world.arena);
    archive(world.aiDifficulty);
    archive(world.match);
    archive(world.ballPreviousPos);
    const EntityId ballId = World::toId(world.ball);
    archive(ballId);

    // Components are serialised into their own buffer, then written with a
    // length and a checksum.
    //
    // This framing is not bookkeeping for its own sake. EnTT's loader reads
    // element counts straight out of the stream, so a truncated or corrupted
    // snapshot can hand it a count taken from the middle of some float — a
    // request to allocate a billion components. Restoring a deliberately
    // truncated snapshot really did try to take three gigabytes. Phase 8
    // receives snapshots over a network, so a bad one has to be rejected before
    // the parser ever sees it, not survived afterwards.
    std::vector<std::uint8_t> componentBytes;
    componentBytes.reserve(48 * 1024);
    OutputArchive componentArchive{componentBytes};
    snapshotComponents(world.registry, componentArchive, SimComponents{});

    const std::uint64_t componentSize = componentBytes.size();
    archive(componentSize);
    archive(hashBytes(componentBytes.data(), componentBytes.size()));
    if (componentSize > 0) archive.write(componentBytes.data(), componentBytes.size());

    // Physics likewise, length-prefixed and checksummed.
    std::vector<std::uint8_t> physicsBytes;
    if (world.physics) world.physics->saveState(physicsBytes);
    const std::uint64_t physicsSize = physicsBytes.size();
    archive(physicsSize);
    archive(hashBytes(physicsBytes.data(), physicsBytes.size()));
    if (physicsSize > 0) archive.write(physicsBytes.data(), physicsBytes.size());

    // Mod state, framed and checksummed like the others. Mods hold simulation
    // state — a hazard counting how many times it has shocked somebody — and a
    // snapshot that skipped it would restore a world that has forgotten something
    // its mods still remember (DESIGN.md 6.10).
    std::vector<std::uint8_t> modBytes;
    if (world.mods != nullptr) world.mods->saveModState(modBytes);
    const std::uint64_t modSize = modBytes.size();
    archive(modSize);
    archive(hashBytes(modBytes.data(), modBytes.size()));
    if (modSize > 0) archive.write(modBytes.data(), modBytes.size());

    // A checksum over everything above, appended last. The framed sections carry
    // their own, but the scalars in front of them carried none — so a flipped bit
    // in the tick, the RNG or the match clock restored silently into the world. It
    // went unnoticed until adding a field moved the corruption test's target byte
    // into the header and the test started passing corrupt snapshots. Covering the
    // whole payload means the guarantee no longer depends on which fields exist.
    const std::uint64_t payloadHash = hashBytes(out.bytes.data(), out.bytes.size());
    archive(payloadHash);
}

// Reads a length-and-checksum framed section into `out`. Everything is
// validated against the buffer we actually hold before any of it is parsed.
bool readSection(InputArchive& archive, const char* what, std::vector<std::uint8_t>& out) {
    std::uint64_t size = 0;
    std::uint64_t expectedHash = 0;
    archive(size);
    archive(expectedHash);
    if (archive.failed) {
        logError("sim restore: {} header is truncated", what);
        return false;
    }
    if (size > archive.remaining()) {
        logError("sim restore: {} claims {} bytes but only {} remain", what, size,
                 archive.remaining());
        return false;
    }

    out.resize(static_cast<std::size_t>(size));
    if (size > 0 && !archive.read(out.data(), out.size())) {
        logError("sim restore: {} is truncated", what);
        return false;
    }
    if (hashBytes(out.data(), out.size()) != expectedHash) {
        logError("sim restore: {} failed its checksum", what);
        return false;
    }
    return true;
}

bool restoreSimState(World& world, const SimSnapshotState& state) {
    if (state.empty()) return false;

    // Verify the trailing whole-payload checksum before parsing a single field.
    // Everything below this point trusts the bytes; nothing above it does.
    if (state.bytes.size() < sizeof(std::uint64_t)) {
        logError("sim restore: snapshot is too small to hold a checksum");
        return false;
    }
    const std::size_t payloadSize = state.bytes.size() - sizeof(std::uint64_t);
    std::uint64_t storedHash = 0;
    std::memcpy(&storedHash, state.bytes.data() + payloadSize, sizeof(storedHash));
    if (hashBytes(state.bytes.data(), payloadSize) != storedHash) {
        logError("sim restore: checksum mismatch — the snapshot is corrupt");
        return false;
    }

    InputArchive archive{state.bytes};

    std::uint64_t magic = 0;
    archive(magic);
    if (archive.failed || magic != kSnapshotMagic) {
        logError("sim restore: not a simulation snapshot");
        return false;
    }

    Tick tick = 0;
    RngSet rng;
    std::array<HumanSlotState, kMaxHumanSlots> humanSlots{};
    EntityId ballId = kNoEntity;
    archive(tick);
    archive(rng);
    archive(humanSlots);
    std::array<std::uint8_t, 2> pendingItemAwards{};
    archive(pendingItemAwards);
    std::array<ItemPocket, 2> teamItems{};
    archive(teamItems);

    std::array<TickCount, 2> itemSpawnCooldown{};
    ArenaDesc arena;
    archive(itemSpawnCooldown);
    archive(arena);

    int aiDifficulty = 0;
    archive(aiDifficulty);
    MatchState match;
    Vec3 ballPreviousPos{};
    archive(match);
    archive(ballPreviousPos);
    archive(ballId);
    if (archive.failed) return false;

    // Every variable-length section is read and validated before anything is
    // applied, so a rejected snapshot leaves the world exactly as it was rather
    // than half-loaded.
    std::vector<std::uint8_t> componentBytes;
    std::vector<std::uint8_t> physicsBytes;
    std::vector<std::uint8_t> modBytes;
    if (!readSection(archive, "component data", componentBytes)) return false;
    if (!readSection(archive, "physics data", physicsBytes)) return false;
    if (!readSection(archive, "mod state", modBytes)) return false;

    world.tick = tick;
    world.rng = rng;
    world.humanSlots = humanSlots;
    world.pendingItemAwards = pendingItemAwards;
    world.teamItems = teamItems;
    world.itemSpawnCooldown = itemSpawnCooldown;
    world.arena = arena;
    world.aiDifficulty = aiDifficulty;
    world.match = match;
    world.ballPreviousPos = ballPreviousPos;
    world.ball = World::fromId(ballId);

    // snapshot_loader restores onto an *empty* registry. Entity identities are part
    // of the snapshot, so handles held across a restore stay valid.
    //
    // clear() alone is not empty enough, and the difference is a desync. It erases
    // entities rather than clearing them, which pushes every one onto the free list;
    // the loader then assigns the snapshot's identifiers on top of a registry that
    // still holds them, and entt's own "registry must be empty" assertion is
    // compiled out of a release build. The damage does not show up at the restore —
    // the state hash matches — but the next entity created afterwards gets a
    // different identifier than it would have, so a peer that rolled back across an
    // item spawn and one that did not disagreed from that pickup onwards. It cost a
    // day to find because every part of it looked correct in isolation.
    world.registry.clear();
    world.registry.storage<entt::entity>().clear();
    InputArchive componentArchive{componentBytes};
    loadComponents(world.registry, componentArchive, SimComponents{});
    if (componentArchive.failed) {
        logError("sim restore: component data did not parse");
        return false;
    }

    if (!physicsBytes.empty() && world.physics &&
        !world.physics->restoreState(physicsBytes)) {
        logError("sim restore: physics rejected the saved state");
        return false;
    }

    if (!modBytes.empty() && world.mods != nullptr &&
        !world.mods->restoreModState(modBytes)) {
        logError("sim restore: mod state rejected the saved state");
        return false;
    }

    // Put the ball's motion type back in step with the restored simulation.
    //
    // Jolt saves "properties that can change at runtime", and motion type is not on
    // that list — it is treated as part of how a body was created. But this game
    // changes it constantly: the ball is Dynamic while it is loose and Kinematic
    // while a carry or a trajectory owns it. A rollback across a pickup therefore
    // restored a world whose ball was free according to every component, and
    // kinematic according to Jolt, which then declined to integrate it at all. The
    // peers' balls drifted a few hundredths of a millimetre apart per tick and the
    // match diverged for good about thirteen seconds later.
    if (world.physics && world.registry.valid(world.ball)) {
        if (const auto* ballState = world.registry.try_get<CBall>(world.ball)) {
            world.physics->syncBallMotion(ballState->body,
                                          ballState->mode == BallMode::Free);
        }
    }

    // The event bus is deliberately not restored: re-simulated ticks re-emit their
    // events, and the presentation lane dedupes them (DESIGN.md 3.7). Only the
    // queue is dropped — what presentation has already been shown has to survive,
    // or there is nothing to dedupe against.
    world.bus.dropQueued();
    return true;
}

}  // namespace fb
