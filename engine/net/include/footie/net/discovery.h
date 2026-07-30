#pragma once

// LAN discovery (DESIGN.md 3.7, Phase 8).
//
// The other half of "direct IP connect + LAN discovery": a host on the same
// network should appear in a list, because the alternative is one player reading
// an IP address to another down the phone, and the address that gets misheard is
// a support question this game does not want.
//
// One UDP datagram each way. The joiner broadcasts a probe; every host that
// hears it replies with what a browse list needs — the port to join, a name, the
// build, and the content hash, that last one so a host running different mods
// can be shown as such *before* anyone connects and is refused. No session state
// on either side: a probe is answered statelessly, and losing either datagram
// costs one second, because the browser probes once a second for as long as it
// is open.
//
// These bytes arrive from strangers on the local network, so both ends parse
// with the same suspicion the session protocol gets: bounded strings, refused
// truncations, and an unknown version is ignored rather than guessed at.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "footie/net/protocol.h"

namespace fb {

// The port hosts listen for probes on — one below the default game port, so the
// two never fight over a bind.
inline constexpr std::uint16_t kDiscoveryPort = 7776;

// What a host says about itself, and what the responder therefore needs to know.
struct DiscoveryInfo {
    std::uint16_t gamePort = 7777;
    std::string name;
    std::string buildLabel;
    std::uint64_t contentHash = 0;
};

// One host the browser has heard from. `address` is where the reply came from,
// which is the only address worth trusting — a reply that *claimed* an address
// could redirect a join anywhere on the internet.
struct DiscoveredHost {
    std::string address;
    std::uint16_t gamePort = 7777;
    std::string name;
    std::string buildLabel;
    std::uint64_t contentHash = 0;

    // Probes since this host last answered. The browser drops entries that stay
    // silent for a few probes, so a host that quit disappears from the list in
    // seconds rather than staying there as a join that will never connect.
    int silentProbes = 0;
};

// The wire format, exposed for the tests: the datagrams arrive from strangers,
// so the parsing is the part most worth hammering, and it should not need a
// socket to hammer. Encode returns the length written, or 0 if the buffer is too
// small; decode fills everything but the address (which only the socket knows,
// and is the only address worth trusting).
std::size_t encodeDiscoveryProbe(std::uint8_t* out, std::size_t capacity);
std::size_t encodeDiscoveryReply(const DiscoveryInfo& info, std::uint8_t* out,
                                 std::size_t capacity);
bool isDiscoveryProbe(const std::uint8_t* in, std::size_t length);
bool decodeDiscoveryReply(const std::uint8_t* in, std::size_t length, DiscoveredHost& out);

// The host's half: answers probes for as long as it is open. Runs on its own
// UDP socket, so it needs nothing from the session and can outlive or predate it.
class DiscoveryResponder {
public:
    DiscoveryResponder();
    ~DiscoveryResponder();

    DiscoveryResponder(const DiscoveryResponder&) = delete;
    DiscoveryResponder& operator=(const DiscoveryResponder&) = delete;

    // Binds the discovery port and starts answering. `listenPort` is a parameter
    // for the tests, which cannot assume 7776 is free on a shared machine.
    bool open(const DiscoveryInfo& info, std::uint16_t listenPort = kDiscoveryPort);
    void close();
    bool isOpen() const;

    // Answers everything that has arrived since the last call. Non-blocking;
    // call once a frame.
    void poll();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// The joiner's half: probes, listens, and keeps a list.
class DiscoveryBrowser {
public:
    DiscoveryBrowser();
    ~DiscoveryBrowser();

    DiscoveryBrowser(const DiscoveryBrowser&) = delete;
    DiscoveryBrowser& operator=(const DiscoveryBrowser&) = delete;

    bool open(std::uint16_t probePort = kDiscoveryPort);
    void close();
    bool isOpen() const;

    // Broadcasts one probe and ages the list. Once a second is the intended
    // cadence; every call costs one datagram on the LAN.
    void probe();

    // The same probe aimed at one machine, for the tests — a loopback interface
    // does not do broadcast the same way on every platform — and for "I know the
    // host's address, is it up".
    void probeAddress(const std::string& address);

    // Collects replies. Non-blocking; call once a frame.
    void poll();

    const std::vector<DiscoveredHost>& hosts() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace fb
