#include "footie/sim/sim_saveload.h"

#include <cstring>

#include "footie/core/log.h"
#include "footie/sim/world.h"

namespace fb {
namespace {

// The complete list of components that make up simulation state. Anything
// missing here silently fails to roll back, so this list and the
// FOOTIE_ASSERT_COMPONENT block in components.h must stay in step. The
// save/restore invariance test is what catches a component added to one and not
// the other: a missed component shows up as a hash mismatch after a restore.
template <typename... Ts>
struct ComponentList {};

using SimComponents = ComponentList<
    CTransform, CVelocity, CRenderable, CTeam, CStats, CCharState, CPlayerInput,
    CHumanControlled, CLifetime, CModOwned, CCharController, CBall, CPossession,
    CChargeMeter, CPerfectWindow>;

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
    archive(world.tick);
    archive(world.rng);
    archive(world.humanSlots);
    const EntityId ballId = World::toId(world.ball);
    archive(ballId);

    snapshotComponents(world.registry, archive, SimComponents{});

    // Physics last, length-prefixed so the loader knows how much to consume.
    std::vector<std::uint8_t> physicsBytes;
    if (world.physics) world.physics->saveState(physicsBytes);
    const std::uint64_t physicsSize = physicsBytes.size();
    archive(physicsSize);
    if (physicsSize > 0) archive.write(physicsBytes.data(), physicsBytes.size());
}

bool restoreSimState(World& world, const SimSnapshotState& state) {
    if (state.empty()) return false;

    InputArchive archive{state.bytes};

    archive(world.tick);
    archive(world.rng);
    archive(world.humanSlots);
    EntityId ballId = kNoEntity;
    archive(ballId);
    if (archive.failed) return false;

    // snapshot_loader restores onto a cleared registry. Entity identities are
    // part of the snapshot, so handles held across a restore stay valid.
    world.registry.clear();
    loadComponents(world.registry, archive, SimComponents{});
    if (archive.failed) {
        logError("sim restore: truncated component data");
        return false;
    }

    world.ball = World::fromId(ballId);

    std::uint64_t physicsSize = 0;
    archive(physicsSize);
    if (physicsSize > 0) {
        std::vector<std::uint8_t> physicsBytes(physicsSize);
        if (!archive.read(physicsBytes.data(), physicsBytes.size())) {
            logError("sim restore: truncated physics data");
            return false;
        }
        if (world.physics && !world.physics->restoreState(physicsBytes)) {
            logError("sim restore: physics rejected the saved state");
            return false;
        }
    }

    // The event bus is deliberately not restored: re-simulated ticks re-emit
    // their events, and the presentation lane dedupes them (DESIGN.md 3.7).
    world.bus.reset();
    return true;
}

}  // namespace fb
