#include <doctest/doctest.h>

#include <vector>

#include "footie/core/snapshot.h"
#include "footie/sim/scenario.h"
#include "footie/sim/simulation.h"

using namespace fb;

namespace {

EntitySnapshot makeEntity(EntityId id, Vec3 pos) {
    EntitySnapshot e;
    e.id = id;
    e.pos = pos;
    e.kind = RenderKind::Character;
    return e;
}

}  // namespace

TEST_CASE("a single snapshot renders directly rather than interpolating from nothing") {
    SnapshotBuffer buffer;
    SimSnapshot& first = buffer.writeTarget();
    first.tick = 0;
    first.entities.push_back(makeEntity(1, {5.0f, 0.0f, 0.0f}));
    buffer.commit();

    CHECK_FALSE(buffer.canInterpolate());

    std::vector<EntitySnapshot> out;
    buffer.interpolate(0.5f, out);
    REQUIRE(out.size() == 1);
    CHECK(out[0].pos.x == doctest::Approx(5.0f));
}

TEST_CASE("positions interpolate between the two most recent ticks") {
    SnapshotBuffer buffer;

    SimSnapshot& a = buffer.writeTarget();
    a.tick = 0;
    a.entities.push_back(makeEntity(1, {0.0f, 0.0f, 0.0f}));
    buffer.commit();

    SimSnapshot& b = buffer.writeTarget();
    b.tick = 1;
    b.entities.push_back(makeEntity(1, {10.0f, 0.0f, 4.0f}));
    buffer.commit();

    REQUIRE(buffer.canInterpolate());

    std::vector<EntitySnapshot> out;
    buffer.interpolate(0.5f, out);
    REQUIRE(out.size() == 1);
    CHECK(out[0].pos.x == doctest::Approx(5.0f));
    CHECK(out[0].pos.z == doctest::Approx(2.0f));

    buffer.interpolate(0.0f, out);
    CHECK(out[0].pos.x == doctest::Approx(0.0f));

    buffer.interpolate(1.0f, out);
    CHECK(out[0].pos.x == doctest::Approx(10.0f));
}

TEST_CASE("an entity that spawned this tick is drawn at its current pose") {
    // Otherwise a newly spawned ball or item visibly slides in from the origin.
    SnapshotBuffer buffer;

    SimSnapshot& a = buffer.writeTarget();
    a.entities.push_back(makeEntity(1, {0.0f, 0.0f, 0.0f}));
    buffer.commit();

    SimSnapshot& b = buffer.writeTarget();
    b.entities.push_back(makeEntity(1, {2.0f, 0.0f, 0.0f}));
    b.entities.push_back(makeEntity(2, {50.0f, 0.0f, 0.0f}));  // new this tick
    buffer.commit();

    std::vector<EntitySnapshot> out;
    buffer.interpolate(0.5f, out);

    REQUIRE(out.size() == 2);
    CHECK(out[0].pos.x == doctest::Approx(1.0f));
    CHECK(out[1].pos.x == doctest::Approx(50.0f));
}

TEST_CASE("an entity that despawned is dropped") {
    SnapshotBuffer buffer;

    SimSnapshot& a = buffer.writeTarget();
    a.entities.push_back(makeEntity(1, {0.0f, 0.0f, 0.0f}));
    a.entities.push_back(makeEntity(2, {1.0f, 0.0f, 0.0f}));
    buffer.commit();

    SimSnapshot& b = buffer.writeTarget();
    b.entities.push_back(makeEntity(1, {2.0f, 0.0f, 0.0f}));
    buffer.commit();

    std::vector<EntitySnapshot> out;
    buffer.interpolate(0.5f, out);

    REQUIRE(out.size() == 1);
    CHECK(out[0].id == 1u);
}

TEST_CASE("the merge pairs correctly with gaps in the id sequence") {
    SnapshotBuffer buffer;

    SimSnapshot& a = buffer.writeTarget();
    a.entities.push_back(makeEntity(1, {0.0f, 0.0f, 0.0f}));
    a.entities.push_back(makeEntity(7, {0.0f, 0.0f, 0.0f}));
    a.entities.push_back(makeEntity(99, {0.0f, 0.0f, 0.0f}));
    buffer.commit();

    SimSnapshot& b = buffer.writeTarget();
    b.entities.push_back(makeEntity(1, {10.0f, 0.0f, 0.0f}));
    b.entities.push_back(makeEntity(50, {10.0f, 0.0f, 0.0f}));  // spawned
    b.entities.push_back(makeEntity(99, {10.0f, 0.0f, 0.0f}));
    buffer.commit();

    std::vector<EntitySnapshot> out;
    buffer.interpolate(0.5f, out);

    REQUIRE(out.size() == 3);
    CHECK(out[0].id == 1u);
    CHECK(out[0].pos.x == doctest::Approx(5.0f));
    CHECK(out[1].id == 50u);
    CHECK(out[1].pos.x == doctest::Approx(10.0f));  // spawned: no interpolation
    CHECK(out[2].id == 99u);
    CHECK(out[2].pos.x == doctest::Approx(5.0f));
}

TEST_CASE("rotation interpolates along the shortest arc") {
    SnapshotBuffer buffer;

    SimSnapshot& a = buffer.writeTarget();
    EntitySnapshot e0 = makeEntity(1, {});
    e0.rot = quatFromYaw(0.0f);
    a.entities.push_back(e0);
    buffer.commit();

    SimSnapshot& b = buffer.writeTarget();
    EntitySnapshot e1 = makeEntity(1, {});
    e1.rot = quatFromYaw(kPi * 0.5f);
    b.entities.push_back(e1);
    buffer.commit();

    std::vector<EntitySnapshot> out;
    buffer.interpolate(0.5f, out);

    REQUIRE(out.size() == 1);
    const Quat expected = quatFromYaw(kPi * 0.25f);
    CHECK(out[0].rot.y == doctest::Approx(expected.y).epsilon(0.001));
    CHECK(out[0].rot.w == doctest::Approx(expected.w).epsilon(0.001));
}

// --- what the snapshot has to carry beyond position ---------------------------

TEST_CASE("captains are flagged in the snapshot so the renderer can mark them") {
    // Presentation holds no registry reference, so anything the renderer must
    // distinguish has to travel in the snapshot row. Who the captain is decides
    // who can Super Strike, so it has to be visible without clicking anything.
    Simulation sim{0xC0DEC0DEULL};
    World& w = sim.world();
    w.initPhysics();
    spawnMatchScene(w, 0);
    sim.tick();

    const SimSnapshot& snapshot = w.snapshots.current();
    REQUIRE_FALSE(snapshot.entities.empty());

    int flagged = 0;
    int captains = 0;
    for (const EntitySnapshot& e : snapshot.entities) {
        const entt::entity entity = World::fromId(e.id);
        REQUIRE(w.registry.valid(entity));
        const bool isCaptain = w.registry.all_of<CCaptain>(entity);
        CHECK(e.has(SnapshotFlag::Captain) == isCaptain);
        if (isCaptain) ++captains;
        if (e.has(SnapshotFlag::Captain)) ++flagged;
    }

    // One per team, and the ball is not one of them.
    CHECK(captains == 2);
    CHECK(flagged == captains);
}
