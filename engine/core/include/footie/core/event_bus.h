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

    // Tells the bus that the ticks about to run have already been played once and
    // are being replayed after a rollback, so anything they emit that presentation
    // has already seen must not be shown again.
    //
    // Armed by the rollback driver rather than always on, and that distinction was
    // learned the hard way: an event emitted *outside* a tick is stamped with the
    // tick that just finished, and the per-tick sequence counter has already reset,
    // so two unrelated events can carry the same pair. Suppressing on that basis
    // unconditionally silenced a legitimate second sound. While disarmed nothing is
    // ever dropped, which is exactly the behaviour a local match had before any of
    // this existed.
    void beginResimulation();

    // Called once per rendered frame by the presentation layer.
    //
    // Delivers each (tick, seq) pair at most once for the life of a match. That is
    // what makes rollback survivable on the presentation side: a re-simulated tick
    // re-emits everything it emitted the first time, and without this the goal horn
    // sounds twice, the confetti bursts twice, and the screen shakes twice for one
    // goal — several times a second on a bad connection.
    //
    // The trade is deliberate and is the standard one (DESIGN.md 3.7): an effect
    // fired for a tick that was then rolled back has already been seen, and the
    // corrected event carrying the same pair is suppressed. Inside an eight-tick
    // window that is a rare, one-frame wrongness, and the alternative — replaying
    // every effect after every correction — is unwatchable.
    void dispatchPresentation();

    // Read-only view of everything dispatched since the last presentation drain.
    std::span<const EventEnvelope> frameEvents() const { return frameEvents_; }

    void clearFrameEvents() { frameEvents_.clear(); }

    // Discards queued and buffered events without delivering them; used on match
    // teardown so stale events never leak into the next match. Forgets what
    // presentation has been shown, which is right for a new match and wrong for a
    // rollback — see dropQueued.
    void reset();

    // The same, minus the forgetting. A restore throws away events the rolled-back
    // ticks had queued, but presentation has already *seen* the ones before that
    // point and must go on knowing it: clearing the high-water mark here quietly
    // disabled the rollback dedupe entirely, since a restore precedes every replay.
    void dropQueued();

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

    // The newest (tick, seq) handed to presentation, so re-emitted events are not
    // handed over again.
    Tick presentedTick_ = 0;
    std::uint32_t presentedSeq_ = 0;
    bool anyPresented_ = false;

    // The high-water mark as it stood when a rollback began, and whether we are
    // still replaying up to it.
    Tick dedupeTick_ = 0;
    std::uint32_t dedupeSeq_ = 0;
    bool dedupeArmed_ = false;
    SubscriptionId nextSubscriptionId_ = 1;
};

}  // namespace fb
