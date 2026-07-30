#include "footie/net/enet_transport.h"

#include <enet/enet.h>

#include <algorithm>
#include <vector>

#include "footie/core/log.h"
#include "footie/net/protocol.h"

namespace fb {

// ENet wants global init/teardown exactly once per process. Refcounted rather than
// done at startup, because the headless runner and every test binary link this
// library and most of them never open a socket. Shared with discovery, which runs
// its own sockets and must not tear ENet down under a live transport.
namespace {
int gRefCount = 0;
}  // namespace

bool acquireEnet() {
    if (gRefCount++ > 0) return true;
    if (enet_initialize() != 0) {
        gRefCount = 0;
        logError("net: could not initialise ENet");
        return false;
    }
    return true;
}

void releaseEnet() {
    if (--gRefCount > 0) return;
    gRefCount = 0;
    enet_deinitialize();
}

namespace {

constexpr std::size_t kChannelCount = 2;

enet_uint8 channelOf(Channel channel) {
    return channel == Channel::Control ? 0 : 1;
}

}  // namespace

struct EnetTransport::Impl {
    ENetHost* host = nullptr;
    bool initialised = false;

    // Peers are addressed by handle, so the mapping has to survive disconnects
    // without renumbering anyone: a handle is an index into this table and a freed
    // slot stays empty until it is reused.
    std::vector<ENetPeer*> peers;

    PeerHandle handleFor(ENetPeer* peer) {
        for (std::size_t i = 0; i < peers.size(); ++i) {
            if (peers[i] == peer) return static_cast<PeerHandle>(i);
        }
        return kNoPeer;
    }

    PeerHandle adopt(ENetPeer* peer) {
        for (std::size_t i = 0; i < peers.size(); ++i) {
            if (peers[i] == nullptr) {
                peers[i] = peer;
                return static_cast<PeerHandle>(i);
            }
        }
        peers.push_back(peer);
        return static_cast<PeerHandle>(peers.size() - 1);
    }
};

EnetTransport::EnetTransport() : impl_(std::make_unique<Impl>()) {
    impl_->initialised = acquireEnet();
}

EnetTransport::~EnetTransport() {
    if (impl_->host != nullptr) {
        // Give peers a moment to hear the goodbye, then drop the host regardless.
        // A destructor is not the place to wait for a network.
        for (ENetPeer* peer : impl_->peers) {
            if (peer != nullptr) enet_peer_disconnect_now(peer, 0);
        }
        enet_host_flush(impl_->host);
        enet_host_destroy(impl_->host);
        impl_->host = nullptr;
    }
    if (impl_->initialised) releaseEnet();
}

bool EnetTransport::isOpen() const { return impl_->host != nullptr; }

bool EnetTransport::listen(std::uint16_t port, int maxPeers) {
    if (!impl_->initialised || impl_->host != nullptr) return false;

    ENetAddress address{};
    address.host = ENET_HOST_ANY;
    address.port = port;

    impl_->host = enet_host_create(&address, static_cast<std::size_t>(std::max(1, maxPeers)),
                                   kChannelCount, 0, 0);
    if (impl_->host == nullptr) {
        logError("net: could not listen on port {}", port);
        return false;
    }
    logInfo("net: listening on port {}", port);
    return true;
}

bool EnetTransport::connect(const std::string& host, std::uint16_t port) {
    if (!impl_->initialised) return false;

    if (impl_->host == nullptr) {
        // A client still needs a host object; it just has no bound address.
        impl_->host = enet_host_create(nullptr, 4, kChannelCount, 0, 0);
        if (impl_->host == nullptr) {
            logError("net: could not create a client host");
            return false;
        }
    }

    ENetAddress address{};
    address.port = port;
    if (enet_address_set_host(&address, host.c_str()) != 0) {
        logError("net: cannot resolve {}", host);
        return false;
    }

    ENetPeer* peer = enet_host_connect(impl_->host, &address, kChannelCount, 0);
    if (peer == nullptr) {
        logError("net: no room for another connection");
        return false;
    }
    impl_->adopt(peer);
    logInfo("net: connecting to {}:{}", host, port);
    return true;
}

void EnetTransport::send(PeerHandle handle, std::span<const std::uint8_t> bytes, Channel channel) {
    if (impl_->host == nullptr || handle < 0 ||
        handle >= static_cast<PeerHandle>(impl_->peers.size())) {
        return;
    }
    ENetPeer* peer = impl_->peers[static_cast<std::size_t>(handle)];
    if (peer == nullptr) return;

    // Oversized messages are a bug on this side, not a condition to handle on the
    // other: say so loudly rather than fragmenting silently.
    if (bytes.size() > kMaxMessageBytes) {
        logError("net: refusing to send {} bytes, over the {} limit", bytes.size(),
                 kMaxMessageBytes);
        return;
    }

    const enet_uint32 flags = channel == Channel::Control
                                  ? ENET_PACKET_FLAG_RELIABLE
                                  : ENET_PACKET_FLAG_UNSEQUENCED;
    ENetPacket* packet = enet_packet_create(bytes.data(), bytes.size(), flags);
    if (packet == nullptr) return;
    if (enet_peer_send(peer, channelOf(channel), packet) != 0) enet_packet_destroy(packet);
}

void EnetTransport::broadcast(std::span<const std::uint8_t> bytes, Channel channel) {
    for (PeerHandle handle = 0; handle < static_cast<PeerHandle>(impl_->peers.size()); ++handle) {
        if (impl_->peers[static_cast<std::size_t>(handle)] != nullptr) send(handle, bytes, channel);
    }
}

void EnetTransport::disconnect(PeerHandle handle) {
    if (handle < 0 || handle >= static_cast<PeerHandle>(impl_->peers.size())) return;
    ENetPeer* peer = impl_->peers[static_cast<std::size_t>(handle)];
    if (peer != nullptr) enet_peer_disconnect(peer, 0);
}

void EnetTransport::poll(std::vector<NetEvent>& out) {
    if (impl_->host == nullptr) return;

    ENetEvent event;
    // Zero timeout: this runs inside the frame loop and must never wait on a
    // network. Everything that has arrived is here; everything else can wait a
    // sixtieth of a second.
    while (enet_host_service(impl_->host, &event, 0) > 0) {
        switch (event.type) {
            case ENET_EVENT_TYPE_CONNECT: {
                NetEvent connected;
                connected.kind = NetEvent::Kind::Connected;
                connected.peer = impl_->handleFor(event.peer);
                if (connected.peer == kNoPeer) connected.peer = impl_->adopt(event.peer);
                out.push_back(std::move(connected));
                break;
            }
            case ENET_EVENT_TYPE_DISCONNECT: {
                NetEvent gone;
                gone.kind = NetEvent::Kind::Disconnected;
                gone.peer = impl_->handleFor(event.peer);
                if (gone.peer != kNoPeer) {
                    impl_->peers[static_cast<std::size_t>(gone.peer)] = nullptr;
                    out.push_back(std::move(gone));
                }
                break;
            }
            case ENET_EVENT_TYPE_RECEIVE: {
                const PeerHandle from = impl_->handleFor(event.peer);
                if (from != kNoPeer && event.packet->dataLength <= kMaxMessageBytes) {
                    NetEvent message;
                    message.kind = NetEvent::Kind::Message;
                    message.peer = from;
                    message.channel = event.channelID == 0 ? Channel::Control : Channel::Input;
                    message.payload.assign(event.packet->data,
                                           event.packet->data + event.packet->dataLength);
                    out.push_back(std::move(message));
                }
                enet_packet_destroy(event.packet);
                break;
            }
            case ENET_EVENT_TYPE_NONE:
                break;
        }
    }
}

int EnetTransport::roundTripMs(PeerHandle handle) const {
    if (handle < 0 || handle >= static_cast<PeerHandle>(impl_->peers.size())) return -1;
    ENetPeer* peer = impl_->peers[static_cast<std::size_t>(handle)];
    if (peer == nullptr) return -1;
    return static_cast<int>(peer->roundTripTime);
}

}  // namespace fb
