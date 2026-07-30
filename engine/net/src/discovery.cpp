#include "footie/net/discovery.h"

#include <cstring>

#include <enet/enet.h>

#include "enet_shared.h"
#include "footie/core/log.h"

namespace fb {
namespace {

// The wire: four magic bytes, the protocol version, a kind. Replies carry the
// host's card. Everything length-prefixed and bounded, nothing trusted.
constexpr char kMagic[4] = {'F', 'B', 'L', 'N'};
constexpr std::uint8_t kKindProbe = 1;
constexpr std::uint8_t kKindReply = 2;
constexpr std::size_t kMaxDatagram = 192;
constexpr std::size_t kMaxName = 31;
constexpr std::size_t kMaxLabel = 63;

// Entries this many silent probes old are dropped: at a probe a second, a host
// that quit vanishes from the list in about three seconds.
constexpr int kSilentProbesBeforeGone = 3;

std::size_t writeHeader(std::uint8_t* out, std::uint8_t kind) {
    std::memcpy(out, kMagic, sizeof(kMagic));
    out[4] = static_cast<std::uint8_t>(kProtocolVersion & 0xFF);
    out[5] = static_cast<std::uint8_t>((kProtocolVersion >> 8) & 0xFF);
    out[6] = kind;
    return 7;
}

// Returns the kind, or 0 for anything that is not ours: wrong magic, wrong
// version, too short. A version we do not speak is ignored rather than answered
// — there is nothing useful to say in a format the other end may not parse.
std::uint8_t readHeader(const std::uint8_t* in, std::size_t length) {
    if (length < 7) return 0;
    if (std::memcmp(in, kMagic, sizeof(kMagic)) != 0) return 0;
    const std::uint16_t version =
        static_cast<std::uint16_t>(in[4] | (static_cast<std::uint16_t>(in[5]) << 8));
    if (version != kProtocolVersion) return 0;
    return in[6];
}

ENetSocket openUdpSocket(const ENetAddress* bindTo, bool broadcast) {
    const ENetSocket socket = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
    if (socket == ENET_SOCKET_NULL) return ENET_SOCKET_NULL;

    enet_socket_set_option(socket, ENET_SOCKOPT_NONBLOCK, 1);
    // The responder rebinding after a crash, and the tests rebinding between
    // cases, both need the port back before the kernel would naturally return it.
    enet_socket_set_option(socket, ENET_SOCKOPT_REUSEADDR, 1);
    if (broadcast) enet_socket_set_option(socket, ENET_SOCKOPT_BROADCAST, 1);

    if (bindTo != nullptr && enet_socket_bind(socket, bindTo) != 0) {
        enet_socket_destroy(socket);
        return ENET_SOCKET_NULL;
    }
    return socket;
}

}  // namespace

std::size_t encodeDiscoveryProbe(std::uint8_t* out, std::size_t capacity) {
    if (capacity < 7) return 0;
    return writeHeader(out, kKindProbe);
}

std::size_t encodeDiscoveryReply(const DiscoveryInfo& info, std::uint8_t* out,
                                 std::size_t capacity) {
    const std::size_t nameLength = std::min(info.name.size(), kMaxName);
    const std::size_t labelLength = std::min(info.buildLabel.size(), kMaxLabel);
    const std::size_t total = 7 + 2 + 8 + 1 + nameLength + 1 + labelLength;
    if (capacity < total) return 0;

    std::size_t at = writeHeader(out, kKindReply);
    out[at++] = static_cast<std::uint8_t>(info.gamePort & 0xFF);
    out[at++] = static_cast<std::uint8_t>((info.gamePort >> 8) & 0xFF);
    for (int i = 0; i < 8; ++i) {
        out[at++] = static_cast<std::uint8_t>((info.contentHash >> (i * 8)) & 0xFF);
    }
    out[at++] = static_cast<std::uint8_t>(nameLength);
    std::memcpy(out + at, info.name.data(), nameLength);
    at += nameLength;
    out[at++] = static_cast<std::uint8_t>(labelLength);
    std::memcpy(out + at, info.buildLabel.data(), labelLength);
    at += labelLength;
    return at;
}

bool isDiscoveryProbe(const std::uint8_t* in, std::size_t length) {
    return readHeader(in, length) == kKindProbe;
}

bool decodeDiscoveryReply(const std::uint8_t* in, std::size_t length, DiscoveredHost& out) {
    if (readHeader(in, length) != kKindReply) return false;

    std::size_t at = 7;
    if (at + 2 + 8 + 1 > length) return false;
    DiscoveredHost host;
    host.gamePort = static_cast<std::uint16_t>(in[at] | (in[at + 1] << 8));
    at += 2;
    for (int b = 0; b < 8; ++b) {
        host.contentHash |= static_cast<std::uint64_t>(in[at + static_cast<std::size_t>(b)])
                            << (b * 8);
    }
    at += 8;
    const std::size_t nameLength = in[at++];
    if (nameLength > kMaxName || at + nameLength + 1 > length) return false;
    host.name.assign(reinterpret_cast<const char*>(in + at), nameLength);
    at += nameLength;
    const std::size_t labelLength = in[at++];
    if (labelLength > kMaxLabel || at + labelLength != length) return false;
    host.buildLabel.assign(reinterpret_cast<const char*>(in + at), labelLength);

    out = std::move(host);
    return true;
}

// --- responder ---------------------------------------------------------------------

struct DiscoveryResponder::Impl {
    ENetSocket socket = ENET_SOCKET_NULL;
    bool haveEnet = false;
    DiscoveryInfo info;

    // The reply is identical for every probe, so it is built once at open.
    std::uint8_t reply[kMaxDatagram] = {};
    std::size_t replyLength = 0;

    void buildReply() { replyLength = encodeDiscoveryReply(info, reply, sizeof(reply)); }
};

DiscoveryResponder::DiscoveryResponder() : impl_(std::make_unique<Impl>()) {}

DiscoveryResponder::~DiscoveryResponder() { close(); }

bool DiscoveryResponder::isOpen() const { return impl_->socket != ENET_SOCKET_NULL; }

bool DiscoveryResponder::open(const DiscoveryInfo& info, std::uint16_t listenPort) {
    close();
    if (!acquireEnet()) return false;
    impl_->haveEnet = true;

    ENetAddress address;
    address.host = ENET_HOST_ANY;
    address.port = listenPort;
    impl_->socket = openUdpSocket(&address, /*broadcast=*/false);
    if (impl_->socket == ENET_SOCKET_NULL) {
        logWarn("net: discovery could not bind UDP {} — this host will not be browseable",
                listenPort);
        releaseEnet();
        impl_->haveEnet = false;
        return false;
    }

    impl_->info = info;
    impl_->buildReply();
    logInfo("net: answering LAN discovery on UDP {}", listenPort);
    return true;
}

void DiscoveryResponder::close() {
    if (impl_->socket != ENET_SOCKET_NULL) {
        enet_socket_destroy(impl_->socket);
        impl_->socket = ENET_SOCKET_NULL;
    }
    if (impl_->haveEnet) {
        releaseEnet();
        impl_->haveEnet = false;
    }
}

void DiscoveryResponder::poll() {
    if (!isOpen()) return;

    // Drain everything waiting, answering the probes and discarding the rest. The
    // cap stops a flood from owning the frame.
    for (int i = 0; i < 32; ++i) {
        std::uint8_t datagram[kMaxDatagram];
        ENetAddress from;
        ENetBuffer buffer;
        buffer.data = datagram;
        buffer.dataLength = sizeof(datagram);
        const int received = enet_socket_receive(impl_->socket, &from, &buffer, 1);
        if (received <= 0) break;

        if (!isDiscoveryProbe(datagram, static_cast<std::size_t>(received))) continue;

        ENetBuffer out;
        out.data = impl_->reply;
        out.dataLength = impl_->replyLength;
        enet_socket_send(impl_->socket, &from, &out, 1);
    }
}

// --- browser -----------------------------------------------------------------------

struct DiscoveryBrowser::Impl {
    ENetSocket socket = ENET_SOCKET_NULL;
    bool haveEnet = false;
    std::uint16_t probePort = kDiscoveryPort;
    std::vector<DiscoveredHost> hosts;

    void sendProbe(const ENetAddress& to) {
        std::uint8_t datagram[16];
        const std::size_t length = encodeDiscoveryProbe(datagram, sizeof(datagram));
        ENetBuffer buffer;
        buffer.data = datagram;
        buffer.dataLength = length;
        enet_socket_send(socket, &to, &buffer, 1);
    }
};

DiscoveryBrowser::DiscoveryBrowser() : impl_(std::make_unique<Impl>()) {}

DiscoveryBrowser::~DiscoveryBrowser() { close(); }

bool DiscoveryBrowser::isOpen() const { return impl_->socket != ENET_SOCKET_NULL; }

bool DiscoveryBrowser::open(std::uint16_t probePort) {
    close();
    if (!acquireEnet()) return false;
    impl_->haveEnet = true;

    // Any port: replies come back to wherever the probe went out from.
    impl_->socket = openUdpSocket(nullptr, /*broadcast=*/true);
    if (impl_->socket == ENET_SOCKET_NULL) {
        logWarn("net: discovery browser could not open a socket");
        releaseEnet();
        impl_->haveEnet = false;
        return false;
    }
    impl_->probePort = probePort;
    return true;
}

void DiscoveryBrowser::close() {
    if (impl_->socket != ENET_SOCKET_NULL) {
        enet_socket_destroy(impl_->socket);
        impl_->socket = ENET_SOCKET_NULL;
    }
    if (impl_->haveEnet) {
        releaseEnet();
        impl_->haveEnet = false;
    }
    impl_->hosts.clear();
}

void DiscoveryBrowser::probe() {
    if (!isOpen()) return;

    ENetAddress to;
    to.host = ENET_HOST_BROADCAST;
    to.port = impl_->probePort;
    impl_->sendProbe(to);

    // Aging rides the probe cadence: a host is gone when it has ignored a few
    // probes, not when a wall clock says so — the browser has no other clock,
    // and needs none.
    std::erase_if(impl_->hosts, [](DiscoveredHost& host) {
        return ++host.silentProbes > kSilentProbesBeforeGone;
    });
}

void DiscoveryBrowser::probeAddress(const std::string& address) {
    if (!isOpen()) return;
    ENetAddress to;
    if (enet_address_set_host_ip(&to, address.c_str()) != 0) return;
    to.port = impl_->probePort;
    impl_->sendProbe(to);
}

void DiscoveryBrowser::poll() {
    if (!isOpen()) return;

    for (int i = 0; i < 32; ++i) {
        std::uint8_t datagram[kMaxDatagram];
        ENetAddress from;
        ENetBuffer buffer;
        buffer.data = datagram;
        buffer.dataLength = sizeof(datagram);
        const int received = enet_socket_receive(impl_->socket, &from, &buffer, 1);
        if (received <= 0) break;

        DiscoveredHost entry;
        if (!decodeDiscoveryReply(datagram, static_cast<std::size_t>(received), entry)) continue;

        // The address is where the reply actually came from, never a claim inside
        // the packet: a datagram that could name an arbitrary address to join
        // would be a redirect to anywhere.
        char fromAddress[64] = {};
        if (enet_address_get_host_ip(&from, fromAddress, sizeof(fromAddress)) != 0) continue;
        entry.address = fromAddress;

        bool updated = false;
        for (DiscoveredHost& known : impl_->hosts) {
            if (known.address == entry.address && known.gamePort == entry.gamePort) {
                known = entry;
                updated = true;
                break;
            }
        }
        if (!updated) impl_->hosts.push_back(std::move(entry));
    }
}

const std::vector<DiscoveredHost>& DiscoveryBrowser::hosts() const { return impl_->hosts; }

}  // namespace fb
