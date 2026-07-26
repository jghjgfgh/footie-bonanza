#include "footie/core/event_bus.h"

#include "footie/core/log.h"

namespace fb {

SubscriptionId EventBus::subscribe(std::vector<std::vector<Subscriber>>& table, std::size_t index,
                                   std::function<void(const Event&)> handler) {
    const SubscriptionId id = nextSubscriptionId_++;
    table[index].push_back(Subscriber{id, std::move(handler)});
    return id;
}

SubscriptionId EventBus::subscribeSimAll(std::function<void(const EventEnvelope&)> handler) {
    const SubscriptionId id = nextSubscriptionId_++;
    simAllSubscribers_.push_back(AllSubscriber{id, std::move(handler)});
    return id;
}

SubscriptionId EventBus::subscribePresentationAll(std::function<void(const EventEnvelope&)> handler) {
    const SubscriptionId id = nextSubscriptionId_++;
    presentationAllSubscribers_.push_back(AllSubscriber{id, std::move(handler)});
    return id;
}

bool EventBus::unsubscribe(SubscriptionId id) {
    const auto eraseFrom = [id](std::vector<std::vector<Subscriber>>& table) {
        for (auto& bucket : table) {
            for (auto it = bucket.begin(); it != bucket.end(); ++it) {
                if (it->id == id) {
                    bucket.erase(it);
                    return true;
                }
            }
        }
        return false;
    };
    const auto eraseAllFrom = [id](std::vector<AllSubscriber>& table) {
        for (auto it = table.begin(); it != table.end(); ++it) {
            if (it->id == id) {
                table.erase(it);
                return true;
            }
        }
        return false;
    };

    return eraseFrom(simSubscribers_) || eraseFrom(presentationSubscribers_) ||
           eraseAllFrom(simAllSubscribers_) || eraseAllFrom(presentationAllSubscribers_);
}

void EventBus::deliver(const EventEnvelope& envelope,
                       const std::vector<std::vector<Subscriber>>& table,
                       const std::vector<AllSubscriber>& allTable) {
    // Index-order iteration over a vector: subscribers fire in registration
    // order, which for mods is load order (DESIGN.md 6.2).
    const auto& bucket = table[envelope.payload.index()];
    for (std::size_t i = 0; i < bucket.size(); ++i) {
        bucket[i].handler(envelope.payload);
    }
    for (std::size_t i = 0; i < allTable.size(); ++i) {
        allTable[i].handler(envelope);
    }
}

std::size_t EventBus::dispatchSim() {
    std::size_t dispatched = 0;
    int depth = 0;

    while (!pending_.empty()) {
        if (depth >= kMaxCascadeDepth) {
            logError("event cascade exceeded depth {} at tick {}; dropping {} queued event(s)",
                     kMaxCascadeDepth, currentTick_, pending_.size());
            pending_.clear();
            break;
        }

        // Swap rather than iterate: handlers emit into pending_, and we must not
        // invalidate the range being walked.
        dispatching_.clear();
        dispatching_.swap(pending_);

        for (const auto& envelope : dispatching_) {
            deliver(envelope, simSubscribers_, simAllSubscribers_);
            frameEvents_.push_back(envelope);
            ++dispatched;
        }
        ++depth;
    }

    return dispatched;
}

void EventBus::dispatchPresentation() {
    for (const auto& envelope : frameEvents_) {
        deliver(envelope, presentationSubscribers_, presentationAllSubscribers_);
    }
    frameEvents_.clear();
}

void EventBus::reset() {
    pending_.clear();
    dispatching_.clear();
    frameEvents_.clear();
    currentTick_ = 0;
    nextSeq_ = 0;
}

}  // namespace fb
