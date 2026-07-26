#pragma once

// The engine event bus (DESIGN.md 3.4).
//
// Two consumption lanes over one catalog:
//
//   Sim lane          synchronous and deterministic. Events emitted during a tick
//                     are delivered at the end of that tick, in emission order,
//                     to subscribers in registration order. Handlers may emit
//                     further events; the cascade is bounded so a mod cannot hang
//                     the tick with a feedback loop.
//
//   Presentation lane every event dispatched during the frame's ticks is copied
//                     into a queue the presentation layer drains read-only.
//                     Presentation can never emit into the sim lane — the whole
//                     point of the split is that juice cannot alter simulation.
//
// Determinism notes: subscriber storage is a vector per event type (registration
// order, never a hash map iteration), and events carry (tick, seq) so the
// presentation lane can dedupe re-emitted events during Phase 8 rollback
// re-simulation.

#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include "footie/core/event_catalog.h"
#include "footie/core/time.h"

namespace fb {

struct EventEnvelope {
    Event payload;
    Tick tick = 0;
    std::uint32_t seq = 0;  // emission order within the tick
};

using SubscriptionId = std::uint64_t;
inline constexpr SubscriptionId kInvalidSubscription = 0;

class EventBus {
public:
    // Maximum number of times handler-emitted events may cascade within one
    // dispatch. Exceeding it drops the remainder and logs — a buggy subscriber
    // degrades instead of freezing the game (DESIGN.md 3.4).
    static constexpr int kMaxCascadeDepth = 8;

    EventBus() : simSubscribers_(kEventTypeCount), presentationSubscribers_(kEventTypeCount) {}

    EventBus(const EventBus&) = delete;
    EventBus& operator=(const EventBus&) = delete;

    // --- emission -------------------------------------------------------------
    // Called by simulation systems during a tick. Events are queued, not
    // delivered, so a system never observes a partially-updated world.
    template <typename T>
    void emit(T&& event) {
        pending_.push_back(EventEnvelope{Event{std::forward<T>(event)}, currentTick_, nextSeq_++});
    }

    void setCurrentTick(Tick tick) {
        currentTick_ = tick;
        nextSeq_ = 0;
    }

    // --- subscription ---------------------------------------------------------
    // Sim-lane subscribers run inside the tick and may mutate simulation state:
    // the rules layer, and (Phase 6) mods.
    template <typename T>
    SubscriptionId subscribeSim(std::function<void(const T&)> handler) {
        return subscribe(simSubscribers_, eventIndex<T>, [h = std::move(handler)](const Event& e) {
            h(std::get<T>(e));
        });
    }

    // Presentation-lane subscribers run after the frame's ticks and must not
    // touch simulation state.
    template <typename T>
    SubscriptionId subscribePresentation(std::function<void(const T&)> handler) {
        return subscribe(presentationSubscribers_, eventIndex<T>,
                         [h = std::move(handler)](const Event& e) { h(std::get<T>(e)); });
    }

    // Subscribe to every event type — used by the debug event tap and the replay
    // recorder, not by gameplay code.
    SubscriptionId subscribeSimAll(std::function<void(const EventEnvelope&)> handler);
    SubscriptionId subscribePresentationAll(std::function<void(const EventEnvelope&)> handler);

    bool unsubscribe(SubscriptionId id);

    // --- dispatch -------------------------------------------------------------
    // Runs at the end of a tick (scheduler step SysEventDispatch). Delivers all
    // queued events to sim subscribers and moves them into the presentation
    // queue. Returns the number of events dispatched.
    std::size_t dispatchSim();

    // Called once per rendered frame by the presentation layer.
    void dispatchPresentation();

    // Read-only view of everything dispatched since the last presentation drain.
    std::span<const EventEnvelope> frameEvents() const { return frameEvents_; }

    void clearFrameEvents() { frameEvents_.clear(); }

    // Discards queued and buffered events without delivering them; used on match
    // teardown so stale events never leak into the next match.
    void reset();

    std::size_t pendingCount() const { return pending_.size(); }

private:
    struct Subscriber {
        SubscriptionId id = kInvalidSubscription;
        std::function<void(const Event&)> handler;
    };

    struct AllSubscriber {
        SubscriptionId id = kInvalidSubscription;
        std::function<void(const EventEnvelope&)> handler;
    };

    SubscriptionId subscribe(std::vector<std::vector<Subscriber>>& table, std::size_t index,
                             std::function<void(const Event&)> handler);

    void deliver(const EventEnvelope& envelope, const std::vector<std::vector<Subscriber>>& table,
                 const std::vector<AllSubscriber>& allTable);

    std::vector<std::vector<Subscriber>> simSubscribers_;
    std::vector<std::vector<Subscriber>> presentationSubscribers_;
    std::vector<AllSubscriber> simAllSubscribers_;
    std::vector<AllSubscriber> presentationAllSubscribers_;

    std::vector<EventEnvelope> pending_;      // emitted this tick, not yet delivered
    std::vector<EventEnvelope> dispatching_;  // swap target so handlers can emit safely
    std::vector<EventEnvelope> frameEvents_;  // awaiting presentation drain

    Tick currentTick_ = 0;
    std::uint32_t nextSeq_ = 0;
    SubscriptionId nextSubscriptionId_ = 1;
};

}  // namespace fb
