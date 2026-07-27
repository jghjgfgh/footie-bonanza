#pragma once

// The real transport: ENet over UDP (DESIGN.md 3.7, decision 20).
//
// This is the only file in the project that knows a socket exists. Everything else
// — session, rollback, simulation — talks to Transport, which is why a whole match
// can be played against a virtual clock in a test and why replacing ENet later is a
// contained change rather than a netcode rewrite.
//
// Two channels, matching the interface: control is reliable and ordered, input is
// unreliable and unsequenced. Unsequenced rather than merely unreliable is
// deliberate — ENet's plain unreliable channel still drops packets that arrive out
// of order, and a late input packet is not useless: it carries the seven frames
// before it, one of which may still be inside the rollback window.

#include <cstdint>
#include <memory>

#include "footie/net/transport.h"

namespace fb {

class EnetTransport final : public Transport {
public:
    EnetTransport();
    ~EnetTransport() override;

    bool listen(std::uint16_t port, int maxPeers) override;
    bool connect(const std::string& host, std::uint16_t port) override;
    void send(PeerHandle peer, std::span<const std::uint8_t> bytes, Channel channel) override;
    void broadcast(std::span<const std::uint8_t> bytes, Channel channel) override;
    void disconnect(PeerHandle peer) override;
    void poll(std::vector<NetEvent>& out) override;
    int roundTripMs(PeerHandle peer) const override;

    // True once a host exists, whether by listening or by connecting out.
    bool isOpen() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace fb
