// The power-up pocket (DESIGN.md 4.6).
//
// One slot became a small queue when the GameCube layout arrived: the Strikers
// manual has a switch-items button, and a switch button with nothing to switch
// is a dead control. The properties that matter are the ones a player would
// notice going wrong — using fires the item you are looking at, switching
// changes what you are looking at and nothing else, and a full pocket walks
// past a pickup instead of eating it.

#include <doctest/doctest.h>

#include "footie/script/mod_host.h"
#include "footie/sim/scenario.h"
#include "footie/sim/simulation.h"
#include "footie/sim/systems.h"

using namespace fb;

namespace {

// Handles for three distinguishable items. Interning is enough — nothing here
// needs the items to *do* anything, only to be told apart.
ContentId itemA() { return ModHost::internContent("test/alpha"); }
ContentId itemB() { return ModHost::internContent("test/beta"); }
ContentId itemC() { return ModHost::internContent("test/gamma"); }

// The item system driven directly, with input written straight onto the player.
// Ticking the whole simulation here would test player switching and the AI as
// much as the pocket: control migrates to whoever is nearest the ball, so a
// press fed through the device path lands on whichever entity slot 0 happens to
// control by then — a lesson the chaos tests learned the slow way.
struct Pitch {
    Simulation sim{0x17E35ULL};
    entt::entity player = entt::null;

    Pitch() {
        const BallScene scene = spawnMatchScene(sim.world(), 1);
        player = scene.player;
    }

    World& world() { return sim.world(); }
    // The home team's pocket: the player is slot 0 on team 0, and items are
    // team state now — auto-switch cannot walk the player away from them.
    ItemPocket& holder() { return world().teamItems[0]; }

    void step(std::uint32_t held) {
        auto& input = world().registry.get<CPlayerInput>(player);
        InputFrame frame;
        frame.held = held;
        frame.deriveEdges(input.frame.held);
        input.frame = frame;
        input.buffer.update(frame);
        sysItemsHazards(world());
        world().bus.dispatchSim();
        world().bus.clearFrameEvents();
    }

    void press(Button button) {
        step(bit(button));
        // The release edge, so the next press counts as a new one.
        for (int i = 0; i < 8; ++i) step(0);
    }
};

}  // namespace

TEST_CASE("the pocket is a queue: use fires the active item, switch cycles") {
    Pitch pitch;
    ItemPocket& holder = pitch.holder();

    REQUIRE(holder.add(itemA()));
    REQUIRE(holder.add(itemB()));
    REQUIRE(holder.add(itemC()));
    CHECK(holder.activeItem() == itemA());

    ContentId lastUsed = kNoContent;
    int uses = 0;
    pitch.world().bus.subscribeSim<OnItemUse>([&](const OnItemUse& e) {
        lastUsed = e.itemDefId;
        ++uses;
    });

    // Switch twice: looking at the third item.
    pitch.press(Button::SwitchItem);
    CHECK(pitch.holder().activeItem() == itemB());
    pitch.press(Button::SwitchItem);
    CHECK(pitch.holder().activeItem() == itemC());
    // And around the end back to the start.
    pitch.press(Button::SwitchItem);
    CHECK(pitch.holder().activeItem() == itemA());

    // Use fires the item being looked at, not the first one picked up.
    pitch.press(Button::SwitchItem);
    pitch.press(Button::UseItem);
    CHECK(uses == 1);
    CHECK(lastUsed == itemB());

    // What remains keeps its order, and the active slot moved to what came next.
    CHECK(pitch.holder().count == 2);
    CHECK(pitch.holder().activeItem() == itemC());
    pitch.press(Button::SwitchItem);
    CHECK(pitch.holder().activeItem() == itemA());
}

TEST_CASE("switching with one item or none changes nothing") {
    Pitch pitch;
    pitch.press(Button::SwitchItem);
    CHECK(pitch.holder().count == 0);

    pitch.holder().add(itemA());
    pitch.press(Button::SwitchItem);
    CHECK(pitch.holder().activeItem() == itemA());
}

TEST_CASE("a full pocket walks past a pickup instead of eating it") {
    Pitch pitch;
    World& w = pitch.world();

    // rules.max_held_items is the match's allowance; the component's four slots
    // are only the ceiling.
    w.tuning.rules.maxHeldItems = 2;
    pitch.holder().add(itemA());
    pitch.holder().add(itemB());

    // A pickup dropped at the player's feet, already armed.
    const entt::entity pickup = w.registry.create();
    w.registry.emplace<CTransform>(pickup,
                                   CTransform{w.registry.get<CTransform>(pitch.player).pos,
                                              Quat{}});
    w.registry.emplace<CItemPickup>(pickup, CItemPickup{itemC(), 0});
    w.registry.emplace<CTeam>(pickup, CTeam{0});

    for (int i = 0; i < 30; ++i) pitch.step(0);

    // Still on the ground, still two in the pocket.
    CHECK(w.registry.valid(pickup));
    CHECK(pitch.holder().count == 2);

    // Room appears; the pickup is collected on the next pass.
    pitch.press(Button::UseItem);
    for (int i = 0; i < 30; ++i) pitch.step(0);
    CHECK_FALSE(w.registry.valid(pickup));
    CHECK(pitch.holder().count == 2);
    CHECK(pitch.holder().items[1] == itemC());
}

TEST_CASE("the use button reaches the pocket through the whole simulation") {
    // Not the hand-driven buffer of the tests above: real humanInput, real
    // tick order, a real match. Notable on purpose: presses during the intro
    // and countdown are swallowed by the frozen-input gate — only the press
    // during live play fires. Written while chasing a report of "X did
    // nothing", to prove which layers could not be the reason.
    Simulation sim{0xABCULL};
    World& w = sim.world();
    w.initPhysics();
    spawnMatchScene(w, 1);
    w.teamItems[0].add(ModHost::internContent("test/probe"));

    int uses = 0;
    w.bus.subscribeSim<OnItemUse>([&](const OnItemUse&) { ++uses; });

    int usesEarly = -1;
    for (int i = 0; i < 500; ++i) {
        InputFrame frame;
        if (i == 60 || i == 400) frame.held = bit(Button::UseItem);
        w.humanInput[0] = frame;
        sim.tick();
        w.bus.clearFrameEvents();
        if (i == 200) usesEarly = uses;
    }
    MESSAGE("uses during intro/kickoff: ", usesEarly, "  total after live press: ", uses,
            "  phase: ", static_cast<int>(w.match.phase));
    CHECK(uses >= 1);
}
