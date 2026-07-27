#pragma once

// The seam between the netcode and the network (DESIGN.md 3.7).
//
// Everything above this interface — the session layer, the rollback driver, the
// simulation — is written against it and never against a socket. That is not
// abstraction for its own sake; it buys two specific things.
//
// The first is testability. A session running over an in-memory transport with a
// virtual clock can be given 150 ms of latency, jitter, reordering and 3% loss and
// asked to play a whole match, deterministically, in under a second. A desync
// found that way is reproducible on the failing tick. A desync found over a real
// socket is a story about an afternoon.
//
// The second is that ENet is the dependency most likely to be replaced — with
// GameNetworkingSockets, or with whatever a platform requires — and the cost of
// that swap should be one file, not the netcode.
//
// The interface is deliberately small: connect, send on one of two channels, poll,
// disconnect. Anything richer would be a feature of one transport leaking into
// code that must work with all of them.

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace fb {

// A connected peer, as this end of the wire numbers them. Handles are local: the
// same remote machine is a different handle on every peer, so nothing that crosses
// the wire may refer to one. Session-wide identity is the session's business.
using PeerHandle = int;
inline constexpr PeerHandle kNoPeer = -1;

// The two delivery modes, named for what they carry rather than for how they
// behave, because the choice is a property of the message.
enum class Channel : std::uint8_t {
    // Ordered and guaranteed. Handshakes, state hashes, AI-takeover agreements:
    // messages where "eventually, once, in order" is worth waiting for.
    Control = 0,

    // Neither ordered nor guaranteed. Inputs, which carry the last several frames
    // in every packet — so a lost packet costs nothing unless the whole redundant
    // window is lost, and a late packet is worse than useless because the tick it
    // describes has already been played and corrected.
    Input = 1,
};

struct NetEvent {
    enum class Kind : std::uint8_t { Connected, Disconnected, Message };

    Kind kind = Kind::Message;
    PeerHandle peer = kNoPeer;
    Channel channel = Channel::Control;
    std::vector<std::uint8_t> payload;   // Message only
};

class Transport {
public:
    virtual ~Transport();

    Transport() = default;
    Transport(const Transport&) = delete;
    Transport& operator=(const Transport&) = delete;

    // Accepts connections. `maxPeers` bounds the session, not the world: a mesh of
    // four humans needs three.
    virtual bool listen(std::uint16_t port, int maxPeers) = 0;

    // Starts connecting. Returns false only for an immediately invalid request (a
    // hostname that will not resolve); success means the attempt is under way, and
    // the result arrives as a Connected event or a timeout.
    virtual bool connect(const std::string& host, std::uint16_t port) = 0;

    virtual void send(PeerHandle peer, std::span<const std::uint8_t> bytes,
                      Channel channel) = 0;
    virtual void broadcast(std::span<const std::uint8_t> bytes, Channel channel) = 0;

    virtual void disconnect(PeerHandle peer) = 0;

    // Drains everything that has arrived, appending to `out` rather than returning
    // a fresh vector: this runs every frame for the life of a match.
    virtual void poll(std::vector<NetEvent>& out) = 0;

    // Round trip in milliseconds, or -1 if not yet known. The session uses it to
    // choose input delay, never to make a simulation decision.
    virtual int roundTripMs(PeerHandle peer) const = 0;
};

}  // namespace fb
