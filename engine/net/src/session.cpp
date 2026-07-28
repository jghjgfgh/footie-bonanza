#include "footie/net/session.h"

#include <algorithm>
#include <limits>

#include "footie/core/log.h"

namespace fb {
namespace {

// How many frames of history every input packet repeats. Eight at 60 Hz is 133 ms
// of redundancy for 96 bytes, which is the cheapest insurance in the whole engine:
// a lost packet costs nothing unless eight consecutive ones are lost.
constexpr int kRedundancy = kMaxInputFramesPerPacket;

std::string hex(std::uint64_t value) {
    static const char* digits = "0123456789abcdef";
    std::string out(16, '0');
    for (int i = 15; i >= 0; --i) {
        out[static_cast<std::size_t>(i)] = digits[value & 0xF];
        value >>= 4;
    }
    return out;
}

}  // namespace

struct Session::Impl {
    struct Peer {
        PeerHandle handle = kNoPeer;
        int index = 0;
        int firstSlot = 0;
        int localPlayers = 0;
        std::string name;
        bool connected = false;
        bool ready = false;
        Tick lastHeardTick = 0;      // the tick they said they were on
        int reportedAdvantage = 0;   // how far ahead of us they think they are
        bool heardTick = false;
        bool takenOver = false;
    };

    Transport* transport = nullptr;
    Simulation* sim = nullptr;
    RollbackDriver driver;

    SessionIdentity identity;
    SessionMatch match;
    SessionConfig config;

    SessionState state = SessionState::Idle;
    std::string failure;
    DesyncReport desyncReport;
    ClockReport clockReport;

    bool hosting = false;
    int selfIndex = 0;
    int selfFirstSlot = 0;
    int nextIndex = 1;
    int nextSlot = 0;

    std::vector<Peer> peers;

    // Recent local frames per slot, so every packet can repeat the last eight.
    std::array<std::vector<std::pair<Tick, InputFrame>>, kMaxHumanSlots> history;

    std::vector<NetEvent> events;
    std::vector<std::uint8_t> scratch;
    Tick lastHashSent = 0;
    int localAdvantage = 0;      // what we last told the other peers about our clock
    int paceCooldown = 0;        // frames left before another correction is allowed

    // The hash of the world as it was before anybody had played a tick, and any
    // peer's copy of it that arrived before we had spawned ours.
    //
    // This is the most useful single number in the whole protocol. Comparing it
    // says whether the two machines even started from the same match, which is a
    // completely different problem from drifting apart during play — different
    // builds, different content, or something in the world that the handshake's
    // hashes do not cover. Without it, a session that never agreed about anything
    // reports "desynced at tick 44", which is simply the first tick the two
    // happened to compare and says nothing about the cause.
    std::uint64_t startHash = 0;
    bool started = false;
    std::uint64_t pendingStartHash = 0;
    int pendingStartPeer = -1;

    Peer* peerByHandle(PeerHandle handle) {
        for (Peer& peer : peers) {
            if (peer.handle == handle) return &peer;
        }
        return nullptr;
    }

    void fail(std::string text) {
        state = SessionState::Failed;
        failure = std::move(text);
        logError("net: {}", failure);
    }

    // The arbiter is simply the lowest-numbered peer still connected, so an arbiter
    // leaving promotes the next one without an election. It only ever decides
    // bookkeeping, which is what makes that acceptable.
    bool isArbiter() const {
        for (const Peer& peer : peers) {
            if (peer.connected && peer.index < selfIndex) return false;
        }
        return true;
    }

    void send(PeerHandle handle, Channel channel) {
        transport->send(handle, scratch, channel);
    }

    void broadcast(Channel channel) {
        for (const Peer& peer : peers) {
            if (peer.connected) transport->send(peer.handle, scratch, channel);
        }
    }

    // --- handshake ---------------------------------------------------------------

    HelloMessage makeHello() const {
        HelloMessage hello;
        hello.protocolVersion = kProtocolVersion;
        hello.buildId = identity.buildId;
        hello.buildLabel = identity.buildLabel;
        hello.platform = currentPlatform();
        hello.contentHash = identity.contentHash;
        hello.tuningHash = identity.tuningHash;
        hello.localPlayers = static_cast<std::uint8_t>(std::max(1, identity.localPlayers));
        hello.displayName = identity.displayName;
        return hello;
    }

    // The whole point of the handshake: find every reason these two machines would
    // simulate different matches, and say which one it was in words a player can
    // act on. "Desynced" is not a diagnosis.
    bool checkParity(const HelloMessage& hello, RejectMessage& reject) const {
        if (hello.protocolVersion != kProtocolVersion) {
            reject.reason = RejectReason::ProtocolMismatch;
            reject.detail = "they speak protocol " + std::to_string(hello.protocolVersion) +
                            ", this build speaks " + std::to_string(kProtocolVersion);
            return false;
        }
        if (hello.buildId != identity.buildId) {
            reject.reason = RejectReason::BuildMismatch;
            const std::string theirs = hello.buildLabel.empty() ? hex(hello.buildId)
                                                                : hello.buildLabel;
            const std::string ours = identity.buildLabel.empty() ? hex(identity.buildId)
                                                                 : identity.buildLabel;
            reject.detail = "they are running " + theirs + ", this is " + ours;
            return false;
        }
        if (hello.contentHash != identity.contentHash) {
            reject.reason = RejectReason::ContentMismatch;
            reject.detail = "a different set of mods (" + hex(hello.contentHash) + " against " +
                            hex(identity.contentHash) + ")";
            return false;
        }
        if (hello.tuningHash != identity.tuningHash) {
            reject.reason = RejectReason::ContentMismatch;
            reject.detail = "different tuning values (" + hex(hello.tuningHash) + " against " +
                            hex(identity.tuningHash) + ")";
            return false;
        }
        return true;
    }

    void onHello(Peer& peer, const HelloMessage& hello) {
        if (!hosting) return;   // only the host assigns anything

        RejectMessage reject;
        if (!checkParity(hello, reject)) {
            encodeReject(reject, scratch);
            send(peer.handle, Channel::Control);
            logInfo("net: refused {} — {}", hello.displayName, describeReject(reject));
            transport->disconnect(peer.handle);
            peer.connected = false;
            return;
        }
        if (state == SessionState::Playing) {
            reject.reason = RejectReason::AlreadyStarted;
            reject.detail = "join before kickoff, or wait for the next match";
            encodeReject(reject, scratch);
            send(peer.handle, Channel::Control);
            transport->disconnect(peer.handle);
            peer.connected = false;
            return;
        }

        const int wanted = std::max(1, static_cast<int>(hello.localPlayers));
        if (nextSlot + wanted > kMaxHumanSlots) {
            reject.reason = RejectReason::SessionFull;
            reject.detail = "no free player slots";
            encodeReject(reject, scratch);
            send(peer.handle, Channel::Control);
            transport->disconnect(peer.handle);
            peer.connected = false;
            return;
        }

        peer.index = nextIndex++;
        peer.firstSlot = nextSlot;
        peer.localPlayers = wanted;
        peer.name = hello.displayName;
        peer.ready = true;
        nextSlot += wanted;

        WelcomeMessage welcome;
        welcome.peerIndex = static_cast<std::uint8_t>(peer.index);
        welcome.firstSlot = static_cast<std::uint8_t>(peer.firstSlot);
        welcome.localPlayers = static_cast<std::uint8_t>(peer.localPlayers);
        welcome.seed = match.seed;
        welcome.aiDifficulty = static_cast<std::uint8_t>(match.aiDifficulty);
        welcome.halfLengthTicks = static_cast<std::uint32_t>(match.halfLengthTicks);
        welcome.squads[0] = match.squads[0];
        welcome.squads[1] = match.squads[1];
        welcome.arena = match.arena;
        welcome.startTick = 0;
        encodeWelcome(welcome, scratch);
        send(peer.handle, Channel::Control);

        logInfo("net: {} joined as peer {} on slot {}", peer.name, peer.index, peer.firstSlot);
    }

    void onWelcome(Peer& peer, const WelcomeMessage& welcome) {
        if (hosting) return;

        selfIndex = welcome.peerIndex;
        selfFirstSlot = welcome.firstSlot;
        identity.localPlayers = std::max(1, static_cast<int>(welcome.localPlayers));

        match.seed = welcome.seed;
        match.aiDifficulty = welcome.aiDifficulty;
        match.halfLengthTicks = static_cast<TickCount>(welcome.halfLengthTicks);
        match.squads[0] = welcome.squads[0];
        match.squads[1] = welcome.squads[1];
        match.arena = welcome.arena;

        // The host is peer 0 and holds the slots before ours. It is the only peer a
        // joiner knows about until the mesh grows.
        peer.index = 0;
        peer.firstSlot = 0;
        peer.localPlayers = selfFirstSlot;
        peer.ready = true;

        state = SessionState::Lobby;
        logInfo("net: joined as peer {} on slot {}", selfIndex, selfFirstSlot);
    }

    // --- in-match ----------------------------------------------------------------

    void onInputs(const InputsMessage& message) {
        if (sim == nullptr) return;
        // A peer may only speak for the slots it owns. Without this, a modified
        // client could drive somebody else's striker, and no amount of rollback
        // correctness would save the match.
        const Peer* owner = nullptr;
        for (const Peer& peer : peers) {
            if (message.slot >= peer.firstSlot &&
                message.slot < peer.firstSlot + peer.localPlayers) {
                owner = &peer;
                break;
            }
        }
        if (owner == nullptr) return;

        // Their clock, as of the packet that just arrived. Compared against ours in
        // advance(), which is where the pacing decision belongs.
        for (Peer& peer : peers) {
            if (message.slot >= peer.firstSlot &&
                message.slot < peer.firstSlot + peer.localPlayers) {
                peer.lastHeardTick = message.senderTick;
                peer.reportedAdvantage = message.senderAdvantage;
                peer.heardTick = true;
                break;
            }
        }

        for (std::size_t i = 0; i < message.frames.size(); ++i) {
            driver.submitRemote(message.slot, message.baseTick + static_cast<Tick>(i),
                                message.frames[i]);
        }
    }

    void reportStartMismatch(int peerIndex, std::uint64_t theirs) {
        desyncReport.detected = true;
        desyncReport.tick = 0;
        desyncReport.localHash = startHash;
        desyncReport.remoteHash = theirs;
        desyncReport.peerIndex = peerIndex;
        fail("the two machines did not start from the same match (" + hex(startHash) +
             " against " + hex(theirs) +
             ") — same protocol and content, so this is a difference the handshake "
             "cannot see: check both are the same build");
    }

    void onStateHash(Peer& peer, const StateHashMessage& message) {
        if (desyncReport.detected) return;

        // Tick zero is answered from the stored start hash rather than from a
        // snapshot, because it can arrive before this peer has spawned its world.
        if (message.tick == 0) {
            if (!started) {
                pendingStartHash = message.hash;
                pendingStartPeer = peer.index;
                return;
            }
            if (message.hash != startHash) reportStartMismatch(peer.index, message.hash);
            return;
        }

        if (sim == nullptr) return;

        std::uint64_t local = 0;
        // Not an error when it is missing: the tick may have aged out of the ring
        // because this peer is running behind. A hash we cannot check is a hash we
        // say nothing about, rather than one we assume.
        if (!driver.snapshotHash(message.tick, local)) return;
        if (local == message.hash) return;

        desyncReport.detected = true;
        desyncReport.tick = message.tick;
        desyncReport.localHash = local;
        desyncReport.remoteHash = message.hash;
        desyncReport.peerIndex = peer.index;

        // Ending the match is the honest response. Resync by snapshot transfer is
        // the design's next step (DESIGN.md 3.7) and is not built yet; carrying on
        // would mean two people playing two different matches and neither being
        // told, which is strictly worse than stopping.
        fail("desynced from peer " + std::to_string(peer.index) + " at tick " +
             std::to_string(message.tick) + " (" + hex(local) + " against " +
             hex(message.hash) + ")");
    }

    void onControl(const ControlMessage& message) {
        switch (message.kind) {
            case ControlKind::AiTakeover:
                driver.scheduleAiTakeover(message.slot, message.tick);
                for (Peer& peer : peers) {
                    if (message.slot >= peer.firstSlot &&
                        message.slot < peer.firstSlot + peer.localPlayers) {
                        peer.takenOver = true;
                    }
                }
                break;
            case ControlKind::Bye:
                if (state == SessionState::Playing || state == SessionState::Lobby) {
                    state = SessionState::Ended;
                }
                break;
            case ControlKind::RejoinRequest:
            case ControlKind::PauseVote:
                // Both are designed (DESIGN.md 3.7) and neither is built. Ignoring
                // them is correct for now and better than half-applying one.
                break;
        }
    }

    // The arbiter's one in-match decision, and it is bookkeeping: a peer has stopped
    // sending, so from an agreed tick the AI plays its characters.
    void takeOver(Peer& peer) {
        if (peer.takenOver || !isArbiter() || sim == nullptr) return;
        peer.takenOver = true;

        for (int slot = peer.firstSlot; slot < peer.firstSlot + peer.localPlayers; ++slot) {
            // The last tick we have real input for. Everything after it is a guess
            // about somebody who is not there.
            const Tick from = driver.lastKnownTick(slot) + 1;

            // Flush that slot's final frames reliably before announcing the tick, so
            // a peer that lost the packet carrying them can still fill the gap. The
            // control channel is ordered, so these arrive first by construction.
            InputsMessage inputs;
            inputs.slot = static_cast<std::uint8_t>(slot);
            const Tick base = from > static_cast<Tick>(kRedundancy)
                                  ? from - static_cast<Tick>(kRedundancy)
                                  : 0;
            inputs.baseTick = base;
            for (Tick tick = base; tick < from; ++tick) {
                inputs.frames.push_back(driver.inputFor(slot, tick));
            }
            if (!inputs.frames.empty()) {
                encodeInputs(inputs, scratch);
                broadcast(Channel::Control);
            }

            ControlMessage control;
            control.kind = ControlKind::AiTakeover;
            control.tick = from;
            control.slot = static_cast<std::uint8_t>(slot);
            encodeControl(control, scratch);
            broadcast(Channel::Control);

            driver.scheduleAiTakeover(slot, from);
        }
    }
};

Session::Session() : impl_(std::make_unique<Impl>()) {}
Session::~Session() = default;

bool Session::host(Transport& transport, std::uint16_t port, const SessionIdentity& identity,
                   const SessionMatch& match, const SessionConfig& config) {
    impl_->transport = &transport;
    impl_->identity = identity;
    impl_->match = match;
    impl_->config = config;
    impl_->hosting = true;
    impl_->selfIndex = 0;
    impl_->selfFirstSlot = 0;
    impl_->nextSlot = std::max(1, identity.localPlayers);
    impl_->nextIndex = 1;

    if (!transport.listen(port, std::max(1, config.maxPeers))) {
        impl_->fail("could not open port " + std::to_string(port));
        return false;
    }
    impl_->state = SessionState::Lobby;
    return true;
}

bool Session::join(Transport& transport, const std::string& address, std::uint16_t port,
                   const SessionIdentity& identity, const SessionConfig& config) {
    impl_->transport = &transport;
    impl_->identity = identity;
    impl_->config = config;
    impl_->hosting = false;

    if (!transport.connect(address, port)) {
        impl_->fail("could not reach " + address + ":" + std::to_string(port));
        return false;
    }
    impl_->state = SessionState::Connecting;
    return true;
}

void Session::pump() {
    Impl& self = *impl_;
    if (self.transport == nullptr || self.state == SessionState::Idle) return;

    self.events.clear();
    self.transport->poll(self.events);

    for (NetEvent& event : self.events) {
        switch (event.kind) {
            case NetEvent::Kind::Connected: {
                Impl::Peer* existing = self.peerByHandle(event.peer);
                if (existing == nullptr) {
                    Impl::Peer peer;
                    peer.handle = event.peer;
                    peer.connected = true;
                    self.peers.push_back(peer);
                    existing = &self.peers.back();
                } else {
                    existing->connected = true;
                }

                if (!self.hosting) {
                    // The joiner speaks first: everything the host needs to decide
                    // whether these two machines can play the same match.
                    encodeHello(self.makeHello(), self.scratch);
                    self.send(existing->handle, Channel::Control);
                    self.state = SessionState::Handshaking;
                }
                break;
            }

            case NetEvent::Kind::Disconnected: {
                Impl::Peer* peer = self.peerByHandle(event.peer);
                if (peer == nullptr) break;
                peer->connected = false;
                peer->ready = false;
                logInfo("net: peer {} disconnected", peer->index);

                if (self.state == SessionState::Playing) {
                    self.takeOver(*peer);
                } else if (!self.hosting) {
                    // Losing the host before kickoff is the end of the session; there
                    // is nobody left to be joining.
                    self.fail("the host disconnected");
                }
                break;
            }

            case NetEvent::Kind::Message: {
                Impl::Peer* peer = self.peerByHandle(event.peer);
                if (peer == nullptr) break;

                MessageType type{};
                if (!peekMessageType(event.payload, type)) {
                    logError("net: unintelligible message from peer {}", peer->index);
                    break;
                }
                switch (type) {
                    case MessageType::Hello: {
                        HelloMessage hello;
                        if (decodeHello(event.payload, hello)) self.onHello(*peer, hello);
                        break;
                    }
                    case MessageType::Welcome: {
                        WelcomeMessage welcome;
                        if (decodeWelcome(event.payload, welcome)) self.onWelcome(*peer, welcome);
                        break;
                    }
                    case MessageType::Reject: {
                        RejectMessage reject;
                        if (decodeReject(event.payload, reject)) {
                            self.fail(describeReject(reject));
                        }
                        break;
                    }
                    case MessageType::Inputs: {
                        InputsMessage inputs;
                        if (decodeInputs(event.payload, inputs)) self.onInputs(inputs);
                        break;
                    }
                    case MessageType::StateHash: {
                        StateHashMessage hash;
                        if (decodeStateHash(event.payload, hash)) self.onStateHash(*peer, hash);
                        break;
                    }
                    case MessageType::Control: {
                        ControlMessage control;
                        if (decodeControl(event.payload, control)) self.onControl(control);
                        break;
                    }
                }
                break;
            }
        }
    }
}

void Session::beginMatch(Simulation& sim) {
    Impl& self = *impl_;
    self.sim = &sim;

    // Only the slots actually being played are waited on. Counting a slot nobody
    // holds means waiting forever for input that will never come.
    RollbackConfig rollback = self.config.rollback;
    rollback.activeSlotMask = 0;
    for (int slot = 0; slot < self.identity.localPlayers; ++slot) {
        rollback.activeSlotMask |= 1u << (self.selfFirstSlot + slot);
    }
    for (const Impl::Peer& peer : self.peers) {
        for (int slot = 0; slot < peer.localPlayers; ++slot) {
            rollback.activeSlotMask |= 1u << (peer.firstSlot + slot);
        }
    }

    self.driver.attach(sim, rollback);
    self.state = SessionState::Playing;
    self.lastHashSent = 0;

    // Announce the starting state immediately, and check anything that arrived
    // before we were ready.
    self.startHash = sim.world().stateHash();
    self.started = true;

    StateHashMessage start;
    start.tick = 0;
    start.hash = self.startHash;
    encodeStateHash(start, self.scratch);
    self.broadcast(Channel::Control);

    if (self.pendingStartPeer >= 0 && self.pendingStartHash != self.startHash) {
        self.reportStartMismatch(self.pendingStartPeer, self.pendingStartHash);
    }
}

TickOutcome Session::advance(std::span<const InputFrame> localFrames) {
    Impl& self = *impl_;
    if (self.sim == nullptr || self.state != SessionState::Playing) return TickOutcome::Stalled;

    const Tick applyAt = self.driver.currentTick() +
                         static_cast<Tick>(std::max(0, self.config.rollback.inputDelayTicks));

    for (int i = 0; i < self.identity.localPlayers && i < static_cast<int>(localFrames.size());
         ++i) {
        const int slot = self.selfFirstSlot + i;
        if (slot >= kMaxHumanSlots) break;

        // The edge masks are cleared before anything else sees the frame. The
        // simulation derives them from the previous tick's held mask, so sending
        // them would send something the receiver recomputes — and if the local copy
        // kept them while the transmitted copy did not, the driver would read its
        // own correct prediction as a contradiction and roll back for nothing.
        InputFrame frame = localFrames[static_cast<std::size_t>(i)];
        frame.pressed = 0;
        frame.released = 0;

        self.driver.submitLocal(slot, frame);

        // The redundant window has to stay *consecutive*, because the packet sends
        // one base tick and the receiver counts forward from it. A stalled peer
        // submits the same tick again next frame, and appending that blindly put a
        // duplicate in the middle of the window — after which every frame past it
        // landed on the wrong tick at the far end. It desynced a match in under a
        // minute and looked exactly like a rollback bug.
        auto& history = self.history[static_cast<std::size_t>(slot)];
        if (!history.empty() && history.back().first == applyAt) {
            history.back().second = frame;
        } else {
            history.emplace_back(applyAt, frame);
        }
        if (history.size() > static_cast<std::size_t>(kRedundancy)) {
            history.erase(history.begin());
        }

        InputsMessage message;
        message.slot = static_cast<std::uint8_t>(slot);
        message.senderTick = self.driver.currentTick();
        message.senderAdvantage = static_cast<std::int16_t>(self.localAdvantage);
        message.baseTick = history.front().first;
        for (const auto& [tick, past] : history) message.frames.push_back(past);
        encodeInputs(message, self.scratch);
        self.broadcast(Channel::Input);
    }

    // --- frame advantage ------------------------------------------------------
    // How far ahead of the furthest-behind peer we are. Their reported tick is
    // already a little stale by the time it arrives, which is fine: this only has
    // to catch sustained drift, and reacting to a single late packet would make the
    // pacing worse than leaving it alone.
    int rawAdvantage = 0;
    int skew = 0;
    for (const Impl::Peer& peer : self.peers) {
        if (!peer.connected || !peer.heardTick || peer.takenOver) continue;

        // The raw measure is dominated by flight time — on a 150 ms link it reads as
        // eight or nine frames even when the two machines are in perfect step. It is
        // still what gets *sent*, because the other end subtracts it from its own
        // identical measurement and the flight time cancels. Sending the already
        // halved figure instead, which is what this did first, leaves each peer
        // subtracting half a number from a whole one: both concluded they were
        // ahead, both gave a tick back, and they did it for a fifth of the match.
        const int mine = static_cast<int>(self.driver.currentTick()) -
                         static_cast<int>(peer.lastHeardTick);
        rawAdvantage = std::max(rawAdvantage, mine);
        skew = std::max(skew, (mine - peer.reportedAdvantage) / 2);
    }
    self.clockReport.frameAdvantage = skew;
    self.localAdvantage = rawAdvantage;

    // One correction, then a pause long enough to see its effect. The measurement
    // arrives a round trip late, so correcting on every frame means correcting
    // repeatedly for a skew that has already been dealt with — the two peers chase
    // each other and neither settles.
    if (self.paceCooldown > 0) --self.paceCooldown;

    if (skew > self.config.maxFrameAdvantage && self.paceCooldown == 0) {
        self.paceCooldown = self.config.paceCooldownTicks;
        // Give a tick back, once, rather than sprinting into the rollback window
        // and stalling there. Local input for this tick has already been submitted
        // and sent, so nothing is lost — the tick simply happens next frame.
        ++self.clockReport.ticksGivenBack;
        return TickOutcome::Paced;
    }

    const bool advanced = self.driver.advance();

    // The desync tripwire. A tick far enough back to be settled and recent enough
    // to still be in everyone's snapshot ring.
    // Early on, every 15 ticks rather than every 60. A desync usually happens in
    // the first seconds if it is going to, and the difference between "diverged
    // somewhere in the last second" and "diverged somewhere in the last four" is
    // most of the diagnosis.
    const Tick now = self.driver.currentTick();
    const TickCount interval = now < 600 ? std::min<TickCount>(15, self.config.hashIntervalTicks)
                                         : self.config.hashIntervalTicks;
    if (self.config.hashIntervalTicks > 0 && now > self.config.hashLagTicks &&
        now % interval == 0 && now != self.lastHashSent) {
        self.lastHashSent = now;
        StateHashMessage message;
        message.tick = now - self.config.hashLagTicks;
        if (self.driver.snapshotHash(message.tick, message.hash)) {
            encodeStateHash(message, self.scratch);
            self.broadcast(Channel::Control);
        }
    }

    // A peer that has stopped speaking is treated exactly like one that has
    // disconnected: silence and a closed socket are the same thing to a match.
    if (self.isArbiter()) {
        for (Impl::Peer& peer : self.peers) {
            if (!peer.connected || peer.takenOver || peer.localPlayers <= 0) continue;
            Tick newest = 0;
            for (int slot = peer.firstSlot; slot < peer.firstSlot + peer.localPlayers; ++slot) {
                newest = std::max(newest, self.driver.lastKnownTick(slot));
            }
            if (now - newest > self.config.silenceBeforeTakeover) self.takeOver(peer);
        }
    }

    return advanced ? TickOutcome::Advanced : TickOutcome::Stalled;
}

void Session::leave() {
    Impl& self = *impl_;
    if (self.transport == nullptr) return;
    if (self.state == SessionState::Playing || self.state == SessionState::Lobby) {
        ControlMessage bye;
        bye.kind = ControlKind::Bye;
        bye.tick = self.driver.currentTick();
        encodeControl(bye, self.scratch);
        self.broadcast(Channel::Control);
    }
    for (Impl::Peer& peer : self.peers) {
        if (peer.connected) self.transport->disconnect(peer.handle);
        peer.connected = false;
    }
    self.state = SessionState::Ended;
}

SessionState Session::state() const { return impl_->state; }
const std::string& Session::failureText() const { return impl_->failure; }
bool Session::isArbiter() const { return impl_->isArbiter(); }
int Session::localIndex() const { return impl_->selfIndex; }
int Session::firstSlot() const { return impl_->selfFirstSlot; }
int Session::localPlayers() const { return impl_->identity.localPlayers; }
const SessionMatch& Session::match() const { return impl_->match; }
const DesyncReport& Session::desync() const { return impl_->desyncReport; }
const ClockReport& Session::clock() const { return impl_->clockReport; }

std::vector<SessionPeerView> Session::peers() const {
    std::vector<SessionPeerView> out;
    out.reserve(impl_->peers.size());
    for (const Impl::Peer& peer : impl_->peers) {
        SessionPeerView view;
        view.index = peer.index;
        view.firstSlot = peer.firstSlot;
        view.localPlayers = peer.localPlayers;
        view.name = peer.name;
        view.connected = peer.connected;
        view.ready = peer.ready;
        view.roundTripMs =
            impl_->transport != nullptr ? impl_->transport->roundTripMs(peer.handle) : -1;
        out.push_back(std::move(view));
    }
    return out;
}

RollbackDriver* Session::driver() { return impl_->sim != nullptr ? &impl_->driver : nullptr; }
const RollbackDriver* Session::driver() const {
    return impl_->sim != nullptr ? &impl_->driver : nullptr;
}

}  // namespace fb
