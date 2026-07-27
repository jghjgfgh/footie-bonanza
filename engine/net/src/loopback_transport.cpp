#include "footie/net/loopback_transport.h"

#include <algorithm>

namespace fb {

Transport::~Transport() = default;

LoopbackTransport::LoopbackTransport(LoopbackNetwork& network, int index)
    : network_(&network), index_(index) {}

bool LoopbackTransport::listen(std::uint16_t, int) { return true; }

// Addresses are not modelled: tests wire endpoints together through the network
// object, which is the part of connection setup a session actually has opinions
// about. What a session must handle is a peer that never answers, and that is
// tested by leaving it unconnected rather than by simulating DNS.
bool LoopbackTransport::connect(const std::string&, std::uint16_t) { return true; }

void LoopbackTransport::send(PeerHandle peer, std::span<const std::uint8_t> bytes,
                             Channel channel) {
    network_->enqueue(index_, peer, bytes, channel);
}

void LoopbackTransport::broadcast(std::span<const std::uint8_t> bytes, Channel channel) {
    for (int other = 0; other < static_cast<int>(network_->endpoints_.size()); ++other) {
        if (other == index_ || !network_->linked(index_, other)) continue;
        network_->enqueue(index_, other, bytes, channel);
    }
}

void LoopbackTransport::disconnect(PeerHandle peer) {
    // Both ends learn of it, and both learn of it *after* anything already sent
    // reliably — see enqueueEvent.
    network_->enqueueEvent(NetEvent::Kind::Disconnected, index_, peer);
    network_->enqueueEvent(NetEvent::Kind::Disconnected, peer, index_);
    network_->links_.erase(
        std::remove_if(network_->links_.begin(), network_->links_.end(),
                       [&](const std::pair<int, int>& link) {
                           return (link.first == index_ && link.second == peer) ||
                                  (link.first == peer && link.second == index_);
                       }),
        network_->links_.end());
}

void LoopbackTransport::poll(std::vector<NetEvent>& out) { network_->drain(index_, out); }

int LoopbackTransport::roundTripMs(PeerHandle) const {
    // Two one-way trips, at 60 steps per second.
    return (network_->quality_.latencySteps * 2 * 1000) / 60;
}

LoopbackTransport& LoopbackNetwork::addEndpoint() {
    const int index = static_cast<int>(endpoints_.size());
    endpoints_.push_back(std::make_unique<LoopbackTransport>(*this, index));
    return *endpoints_.back();
}

bool LoopbackNetwork::linked(int a, int b) const {
    for (const auto& [x, y] : links_) {
        if ((x == a && y == b) || (x == b && y == a)) return true;
    }
    return false;
}

void LoopbackNetwork::connect(int a, int b) {
    if (linked(a, b)) return;
    links_.emplace_back(a, b);
    enqueueEvent(NetEvent::Kind::Connected, a, b);
    enqueueEvent(NetEvent::Kind::Connected, b, a);
}

// Connection changes travel the ordered path, exactly like a reliable message.
//
// That is not decoration. ENet flushes a peer's queued reliable packets before its
// disconnect completes, so a refusal sent immediately before a disconnect arrives
// first and the joiner learns *why* it was refused. Delivering the disconnect
// instantly instead — which this did at first — meant the joiner reported "the host
// disconnected" and threw away the reason it had been given.
int LoopbackNetwork::scheduleOrdered(int from, int to) {
    const int jitter = quality_.jitterSteps > 0 ? rng_.range(0, quality_.jitterSteps) : 0;
    int& last = lastControlArrival_[static_cast<std::size_t>(from) * 64 +
                                    static_cast<std::size_t>(to)];
    const int arrive = std::max(step_ + quality_.latencySteps + jitter, last + 1);
    last = arrive;
    return arrive;
}

void LoopbackNetwork::enqueueEvent(NetEvent::Kind kind, int from, int to) {
    Packet packet;
    packet.kind = kind;
    packet.from = from;
    packet.to = to;
    packet.channel = Channel::Control;
    packet.sequence = nextSequence_++;
    packet.arriveStep = scheduleOrdered(from, to);
    inFlight_.push_back(std::move(packet));
}

void LoopbackNetwork::enqueue(int from, int to, std::span<const std::uint8_t> bytes,
                              Channel channel) {
    if (!linked(from, to)) return;
    ++sent_;

    if (channel == Channel::Input && rng_.chance(quality_.lossChance)) {
        ++dropped_;
        return;
    }

    Packet packet;
    packet.from = from;
    packet.to = to;
    packet.channel = channel;
    packet.sequence = nextSequence_++;
    packet.payload.assign(bytes.begin(), bytes.end());

    if (channel == Channel::Control) {
        // Reliable means ordered as well as guaranteed. Jitter is still applied — a
        // control message is not instant — but never enough to overtake one sent
        // before it, because a session that had to cope with a Welcome arriving
        // before its Hello would be a different protocol.
        packet.arriveStep = scheduleOrdered(from, to);
    } else {
        const int jitter = quality_.jitterSteps > 0 ? rng_.range(0, quality_.jitterSteps) : 0;
        packet.arriveStep = step_ + quality_.latencySteps + jitter;
    }

    inFlight_.push_back(std::move(packet));
}

void LoopbackNetwork::drain(int endpoint, std::vector<NetEvent>& out) {
    // Arrival order, ties broken by send order. Jitter therefore reorders the
    // unreliable channel, which is what a jittered link does and what the receiver
    // has to cope with.
    std::vector<Packet> arrived;
    for (auto it = inFlight_.begin(); it != inFlight_.end();) {
        if (it->to == endpoint && it->arriveStep <= step_) {
            arrived.push_back(std::move(*it));
            it = inFlight_.erase(it);
        } else {
            ++it;
        }
    }
    std::sort(arrived.begin(), arrived.end(), [](const Packet& a, const Packet& b) {
        if (a.arriveStep != b.arriveStep) return a.arriveStep < b.arriveStep;
        return a.sequence < b.sequence;
    });

    for (Packet& packet : arrived) {
        NetEvent event;
        event.kind = packet.kind;
        event.peer = packet.from;
        event.channel = packet.channel;
        event.payload = std::move(packet.payload);
        out.push_back(std::move(event));
    }
}

}  // namespace fb
