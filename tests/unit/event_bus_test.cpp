#include <doctest/doctest.h>

#include <string>
#include <vector>

#include "footie/core/event_bus.h"

using namespace fb;

TEST_CASE("events reach sim subscribers only after dispatch") {
    EventBus bus;
    int calls = 0;
    bus.subscribeSim<OnGoal>([&](const OnGoal&) { ++calls; });

    bus.emit(OnGoal{0, 7, kNoEntity, ShotKind::Normal, 20.0f});
    CHECK(calls == 0);  // queued, not delivered: systems never see a half-updated world

    bus.dispatchSim();
    CHECK(calls == 1);
}

TEST_CASE("payloads survive the round trip") {
    EventBus bus;
    OnGoal received{};
    bus.subscribeSim<OnGoal>([&](const OnGoal& e) { received = e; });

    bus.emit(OnGoal{1, 42, 13, ShotKind::Super, 33.5f});
    bus.dispatchSim();

    CHECK(received.scoringTeam == 1);
    CHECK(received.scorer == 42u);
    CHECK(received.assister == 13u);
    CHECK(received.shotKind == ShotKind::Super);
    CHECK(received.shotSpeed == doctest::Approx(33.5f));
}

TEST_CASE("subscribers of other event types are not invoked") {
    EventBus bus;
    int goals = 0;
    int tackles = 0;
    bus.subscribeSim<OnGoal>([&](const OnGoal&) { ++goals; });
    bus.subscribeSim<OnTackle>([&](const OnTackle&) { ++tackles; });

    bus.emit(OnTackle{1, 2, TackleKind::Slide, true});
    bus.dispatchSim();

    CHECK(goals == 0);
    CHECK(tackles == 1);
}

TEST_CASE("delivery follows registration order") {
    // Mods subscribe at load time, so registration order IS mod load order.
    // Deterministic dispatch depends on this (DESIGN.md 3.4).
    EventBus bus;
    std::vector<int> order;
    for (int i = 0; i < 5; ++i) {
        bus.subscribeSim<OnKickoff>([&order, i](const OnKickoff&) { order.push_back(i); });
    }

    bus.emit(OnKickoff{0, 100});
    bus.dispatchSim();

    REQUIRE(order.size() == 5);
    CHECK(order == std::vector<int>{0, 1, 2, 3, 4});
}

TEST_CASE("events are delivered in emission order") {
    EventBus bus;
    std::vector<EntityId> scorers;
    bus.subscribeSim<OnGoal>([&](const OnGoal& e) { scorers.push_back(e.scorer); });

    for (EntityId i = 0; i < 4; ++i) bus.emit(OnGoal{0, i, kNoEntity, ShotKind::Normal, 1.0f});
    bus.dispatchSim();

    CHECK(scorers == std::vector<EntityId>{0, 1, 2, 3});
}

TEST_CASE("handlers may emit, and cascades are delivered") {
    EventBus bus;
    int goals = 0;
    int kickoffs = 0;

    // The rules layer really does this: a goal triggers a kickoff.
    bus.subscribeSim<OnGoal>([&](const OnGoal&) {
        ++goals;
        bus.emit(OnKickoff{1, 500});
    });
    bus.subscribeSim<OnKickoff>([&](const OnKickoff&) { ++kickoffs; });

    bus.emit(OnGoal{0, 1, kNoEntity, ShotKind::Normal, 10.0f});
    const std::size_t dispatched = bus.dispatchSim();

    CHECK(goals == 1);
    CHECK(kickoffs == 1);
    CHECK(dispatched == 2);
}

TEST_CASE("a runaway cascade is bounded instead of hanging the tick") {
    // A buggy mod that re-emits the event it handles must degrade, not freeze
    // the game (DESIGN.md 3.4).
    EventBus bus;
    int calls = 0;
    bus.subscribeSim<OnGetUp>([&](const OnGetUp&) {
        ++calls;
        bus.emit(OnGetUp{1});
    });

    bus.emit(OnGetUp{1});
    bus.dispatchSim();

    CHECK(calls <= EventBus::kMaxCascadeDepth);
    CHECK(calls > 0);
    CHECK(bus.pendingCount() == 0);  // queue drained, not left to leak into next tick
}

TEST_CASE("presentation subscribers run on their own drain, never during the tick") {
    EventBus bus;
    int simCalls = 0;
    int presentationCalls = 0;
    bus.subscribeSim<OnFenceSlam>([&](const OnFenceSlam&) { ++simCalls; });
    bus.subscribePresentation<OnFenceSlam>([&](const OnFenceSlam&) { ++presentationCalls; });

    bus.emit(OnFenceSlam{3, 4, 2});
    bus.dispatchSim();

    CHECK(simCalls == 1);
    CHECK(presentationCalls == 0);  // juice does not run inside the simulation

    bus.dispatchPresentation();
    CHECK(presentationCalls == 1);
}

TEST_CASE("frame events accumulate across several ticks and drain once") {
    EventBus bus;
    int shakes = 0;
    bus.subscribePresentation<OnTackle>([&](const OnTackle&) { ++shakes; });

    for (int tick = 0; tick < 3; ++tick) {
        bus.setCurrentTick(static_cast<Tick>(tick));
        bus.emit(OnTackle{1, 2, TackleKind::Lunge, true});
        bus.dispatchSim();
    }

    CHECK(bus.frameEvents().size() == 3);
    bus.dispatchPresentation();
    CHECK(shakes == 3);
    CHECK(bus.frameEvents().empty());
}

TEST_CASE("envelopes carry tick and per-tick sequence") {
    // Phase 8 dedupes speculative presentation effects on exactly this pair.
    EventBus bus;
    std::vector<EventEnvelope> seen;
    bus.subscribeSimAll([&](const EventEnvelope& e) { seen.push_back(e); });

    bus.setCurrentTick(41);
    bus.emit(OnChargeStart{1});
    bus.emit(OnChargeRelease{1, 0.9f});
    bus.dispatchSim();

    REQUIRE(seen.size() == 2);
    CHECK(seen[0].tick == 41);
    CHECK(seen[0].seq == 0);
    CHECK(seen[1].tick == 41);
    CHECK(seen[1].seq == 1);
}

TEST_CASE("unsubscribe stops delivery") {
    EventBus bus;
    int calls = 0;
    const SubscriptionId id = bus.subscribeSim<OnDodge>([&](const OnDodge&) { ++calls; });

    bus.emit(OnDodge{1, 2});
    bus.dispatchSim();
    CHECK(calls == 1);

    CHECK(bus.unsubscribe(id));
    bus.emit(OnDodge{1, 2});
    bus.dispatchSim();
    CHECK(calls == 1);

    CHECK_FALSE(bus.unsubscribe(id));  // second removal is a no-op, not a crash
}

TEST_CASE("reset drops queued and buffered events") {
    EventBus bus;
    int calls = 0;
    bus.subscribeSim<OnGoal>([&](const OnGoal&) { ++calls; });

    bus.emit(OnGoal{0, 1, kNoEntity, ShotKind::Normal, 5.0f});
    bus.reset();
    bus.dispatchSim();

    CHECK(calls == 0);  // stale events must not leak into the next match
    CHECK(bus.frameEvents().empty());
}

TEST_CASE("every catalog entry has a name and round-trips") {
    for (std::size_t i = 0; i < kEventTypeCount; ++i) {
        const std::string name = eventName(i);
        CAPTURE(i);
        CHECK_FALSE(name.empty());
        CHECK(name != "UnknownEvent");
        CHECK(eventIndexFromName(name) == i);
    }
    CHECK(eventIndexFromName("NoSuchEvent") == kEventTypeCount);
}

TEST_CASE("the catalog covers the events the design calls out by name") {
    // Guards against an event being renamed out from under mods, which would
    // silently break their subscriptions.
    for (const char* required : {"OnGoal", "OnTackle", "OnBallTouch", "OnItemPickup",
                                 "OnMatchStart", "OnPerfectPass", "OnPerfectPassWindow",
                                 "OnFenceSlam", "OnSuperStrikeStart", "OnHitstop"}) {
        CAPTURE(required);
        CHECK(eventIndexFromName(required) < kEventTypeCount);
    }
}
