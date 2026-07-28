#pragma once

// An in-memory network with a virtual clock, for tests (DESIGN.md 7.4).
//
// This is not a stub that delivers everything instantly — that would test nothing.
// It is a deliberately unpleasant network: configurable latency, jitter, packet
// loss and reordering on the unreliable channel, all driven by a seeded PRNG and a
// step counter rather than by wall time. A session played over it fails identically
// every time it fails, and a three-minute match at 150 ms and 3% loss takes under a
// second.
//
// The reliable channel behaves as ENet's does: delayed and jittered, never dropped,
// never reordered. Getting that distinction right matters, because the session
// leans on it — a handshake that could arrive out of order is a different protocol.

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include "footie/core/rng.h"
#include "footie/net/transport.h"

namespace fb {

struct LinkQuality {
    int latencySteps = 5;    // one way
    int jitterSteps = 4;     // added, uniform, per packet
    float lossChance = 0.0f; // unreliable channel only
};

class LoopbackNetwork;

// One machine's view of the in-memory network.
class LoopbackTransport final : public Transport {
public:
    LoopbackTransport(LoopbackNetwork& network, int index);

    bool listen(std::uint16_t port, int maxPeers) override;
    bool connect(const std::string& host, std::uint16_t port) override;
    void send(PeerHandle peer, std::span<const std::uint8_t> bytes, Channel channel) override;
    void broadcast(std::span<const std::uint8_t> bytes, Channel channel) override;
    void disconnect(PeerHandle peer) override;
    void poll(std::vector<NetEvent>& out) override;
    int roundTripMs(PeerHandle peer) const override;

    int index() const { return index_; }

private:
    LoopbackNetwork* network_ = nullptr;
    int index_ = 0;
};

class LoopbackNetwork {
public:
    explicit LoopbackNetwork(std::uint64_t seed = 0x5E55104u) : rng_(seed) {}

    // Creates an endpoint. Endpoints are numbered in creation order and that number
    // is how they are addressed, standing in for an address book.
    LoopbackTransport& addEndpoint();

    void setQuality(const LinkQuality& quality) { quality_ = quality; }

    // How many endpoints exist, so a test that adds them as players come and go can
    // address the one it just made.
    std::size_t endpointCount() const { return endpoints_.size(); }

    // Connects two endpoints, both of which see a Connected event on the next poll.
    // Instant on purpose: connection establishment is ENet's problem, not the
    // session's, and the session's timeouts are tested by *not* calling this.
    void connect(int a, int b);

    // Advances the virtual clock one step. Everything scheduled to arrive by now is
    // deliverable at the next poll.
    void advance() { ++step_; }
    int step() const { return step_; }

    // Whole-network statistics, for tests that want to assert the link was actually
    // as bad as they asked for.
    int dropped() const { return dropped_; }
    int sent() const { return sent_; }

private:
    friend class LoopbackTransport;

    struct Packet {
        NetEvent::Kind kind = NetEvent::Kind::Message;
        int from = 0;
        int to = 0;
        int arriveStep = 0;
        std::uint64_t sequence = 0;   // reliable delivery order
        Channel channel = Channel::Control;
        std::vector<std::uint8_t> payload;
    };

    void enqueue(int from, int to, std::span<const std::uint8_t> bytes, Channel channel);
    void enqueueEvent(NetEvent::Kind kind, int from, int to);
    int scheduleOrdered(int from, int to);
    void drain(int endpoint, std::vector<NetEvent>& out);
    bool linked(int a, int b) const;

    std::vector<std::unique_ptr<LoopbackTransport>> endpoints_;
    std::vector<Packet> inFlight_;

    std::vector<std::pair<int, int>> links_;

    // Arrival step of the last reliable packet on each ordered pair, so ordering
    // can be preserved without modelling retransmission. Sized for the largest
    // session the design allows, several times over.
    std::array<int, 64 * 64> lastControlArrival_{};

    Pcg32 rng_;
    LinkQuality quality_;
    int step_ = 0;
    int dropped_ = 0;
    int sent_ = 0;
    std::uint64_t nextSequence_ = 1;
};

}  // namespace fb
