#include "footie/net/session.h"

#include <algorithm>
#include <bit>
#include <cinttypes>
#include <cstdio>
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
        // What they are running, kept from the handshake so the lobby can show it.
        // Parity has already been decided by the time any of this is stored — this
        // is for a player to read, not for the code to judge.
        std::string buildLabel;
        std::vector<ContentEntry> content;
        bool connected = false;
        bool ready = false;
        Tick lastHeardTick = 0;      // the tick they said they were on
        int reportedAdvantage = 0;   // how far ahead of us they think they are
        bool heardTick = false;

        // Frames — not ticks — since anything arrived from them. It has to be
        // frames: a peer waiting on missing input does not advance its tick, so a
        // tick-based timeout can never elapse. The match stalled indefinitely
        // waiting for a player who had gone, because the clock it was waiting on
        // had stopped for the same reason.
        int quietFrames = 0;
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
    Tick rejoinFromTick = 0;     // non-zero when the Welcome was for a running match

    // --- world transfer (rejoin and resync) ----------------------------------
    TransferState transferState = TransferState::Idle;
    std::uint32_t nextTransferId = 1;

    // What we are receiving: the pieces so far, and what they claim to be.
    std::uint32_t incomingId = 0;
    Tick incomingTick = 0;
    std::uint32_t incomingExpected = 0;
    std::uint16_t incomingNextChunk = 0;
    std::vector<std::uint8_t> incoming;

    // After adopting a world we are behind the rest of the session and run extra
    // ticks per frame until level.
    Tick catchUpTarget = 0;
    bool awaitingResume = false;

    // Whether waiting for a world means standing still.
    //
    // A rejoining peer has no usable world, so it must stop — and it can, because
    // its slots are being played by the AI and nobody is waiting on its input. A
    // peer resyncing mid-match is in the opposite position: its world is wrong but
    // its *input* is still needed by everyone else, and freezing it punched a hole
    // in that stream that stalled the whole session permanently, both sides waiting
    // for frames the other was no longer producing.
    bool transferFreezes = false;

    // Hash comparisons are suspended until this tick while a repair is under way.
    //
    // Both peers notice the same divergence, and the one being copied goes on
    // receiving hashes from the other's old world for as long as the transfer and
    // catch-up take. Counting those as fresh disagreements meant the arbiter used up
    // the single retry on the divergence that was already being fixed, and ended the
    // match while the repair was still in the post.
    Tick hashQuietUntil = 0;

    // --- pause ---------------------------------------------------------------
    // The tick everybody stops on, and whether we have reached it. Resuming is
    // deliberately not tick-agreed: every peer is stopped on the same tick, so one
    // starting a few frames of wall time before another changes nothing about the
    // simulation — only about who sees the ball move first, and the frame-advantage
    // pacing evens that out within a second.
    Tick pauseAtTick = 0;
    bool pausePending = false;
    bool paused = false;

    void quietenHashChecks() {
        hashQuietUntil = driver.currentTick() + 180;   // three seconds
    }

    // Slots this peer owns that are currently being played by the AI because we
    // were away. Cleared when the arbiter names the tick we get them back.
    bool ownSlotsAreAi = false;

    void sendWorld(PeerHandle to) {
        if (sim == nullptr) return;

        SimSnapshotState state;
        saveSimState(sim->world(), state);

        // The frames the receiver will need to play the very first tick of the
        // world it is about to be given, sent reliably and first.
        //
        // Without them it restores at, say, tick 371 and then cannot move: the live
        // input packets carry only the last eight frames, the sender has long since
        // moved past 371, and no redundant copy of that tick will ever be sent
        // again. Both peers then sit eight ticks apart forever, each waiting for
        // input the other is no longer producing — which is precisely what happened,
        // and which looks from the outside exactly like a bad connection.
        for (int slot = 0; slot < kMaxHumanSlots; ++slot) {
            InputsMessage catchUp;
            catchUp.slot = static_cast<std::uint8_t>(slot);
            catchUp.baseTick = state.tick;
            catchUp.senderTick = driver.currentTick();
            for (Tick tick = state.tick;
                 tick < state.tick + static_cast<Tick>(kRedundancy) &&
                 driver.isSlotKnown(slot, tick);
                 ++tick) {
                catchUp.frames.push_back(driver.inputFor(slot, tick));
            }
            if (catchUp.frames.empty()) continue;
            encodeInputs(catchUp, scratch);
            transport->send(to, scratch, Channel::Control);
            logInfo("net: sent {} catch-up frames for slot {} from tick {}",
                    catchUp.frames.size(), slot, catchUp.baseTick);
        }

        const std::uint32_t id = nextTransferId++;
        const auto total = static_cast<std::uint32_t>(state.bytes.size());
        const auto chunks = static_cast<std::uint16_t>(
            (state.bytes.size() + kSnapshotChunkBytes - 1) / kSnapshotChunkBytes);

        for (std::uint16_t index = 0; index < chunks; ++index) {
            const std::size_t begin = static_cast<std::size_t>(index) * kSnapshotChunkBytes;
            const std::size_t size = std::min(kSnapshotChunkBytes, state.bytes.size() - begin);

            SnapshotMessage message;
            message.transferId = id;
            message.tick = state.tick;
            message.chunkIndex = index;
            message.chunkCount = chunks;
            message.totalBytes = total;
            message.chunk.assign(state.bytes.begin() + static_cast<std::ptrdiff_t>(begin),
                                 state.bytes.begin() + static_cast<std::ptrdiff_t>(begin + size));
            encodeSnapshot(message, scratch);
            transport->send(to, scratch, Channel::Control);
        }
        logInfo("net: sent a {}-byte world in {} pieces at tick {}", total, chunks, state.tick);
    }

    void onSnapshot(const SnapshotMessage& message) {
        if (sim == nullptr) return;

        if (message.chunkIndex == 0) {
            incomingId = message.transferId;
            incomingTick = message.tick;
            incomingExpected = message.totalBytes;
            incomingNextChunk = 0;
            incoming.clear();
            incoming.reserve(message.totalBytes);
            transferState = TransferState::Receiving;
        } else if (message.transferId != incomingId ||
                   message.chunkIndex != incomingNextChunk) {
            // Out of order or from a transfer we are not following. The channel is
            // ordered, so this means a peer is confused or hostile; drop the lot
            // rather than assembling a world out of parts of two.
            logError("net: discarding a snapshot chunk that does not fit");
            incoming.clear();
            transferState = TransferState::Idle;
            return;
        }

        incoming.insert(incoming.end(), message.chunk.begin(), message.chunk.end());
        ++incomingNextChunk;
        if (incomingNextChunk < message.chunkCount) return;

        if (incoming.size() != incomingExpected) {
            logError("net: a transferred world is {} bytes, not the {} promised",
                     incoming.size(), incomingExpected);
            incoming.clear();
            transferState = TransferState::Idle;
            return;
        }

        SimSnapshotState state;
        state.tick = incomingTick;
        state.bytes = std::move(incoming);
        incoming.clear();

        // Where to catch up to, measured before adopting: a resync jumps *backwards*
        // to a tick the session has already passed, and after the adoption the
        // driver's own clock is no longer evidence of where the match is.
        const Tick before = std::max(driver.currentTick(), catchUpTargetTick());

        if (!driver.adoptSnapshot(state)) {
            fail("the world another peer sent could not be restored");
            return;
        }

        // Everything after the snapshot's tick has to be replayed from the inputs
        // that arrived while it was in flight, which the rings have been collecting
        // all along.
        catchUpTarget = std::max(before, catchUpTargetTick());
        transferState = TransferState::CatchingUp;
        logInfo("net: adopted a world at tick {}, catching up to {}", state.tick, catchUpTarget);
    }

    void sendLocalInput(std::span<const InputFrame> localFrames, Tick applyAt, bool frozen) {
        for (int i = 0; i < identity.localPlayers && i < static_cast<int>(localFrames.size());
             ++i) {
            const int slot = selfFirstSlot + i;
            if (slot >= kMaxHumanSlots) break;

            // The edge masks are cleared before anything else sees the frame. The
            // simulation derives them from the previous tick's held mask, so sending
            // them would send something the receiver recomputes — and if the local
            // copy kept them while the transmitted copy did not, the driver would
            // read its own correct prediction as a contradiction and roll back for
            // nothing.
            InputFrame frame = localFrames[static_cast<std::size_t>(i)];
            frame.pressed = 0;
            frame.released = 0;

            if (frozen) {
                driver.submitLocalAt(slot, applyAt, frame);
            } else {
                driver.submitLocal(slot, frame);
            }

            // The redundant window has to stay *consecutive*, because the packet
            // sends one base tick and the receiver counts forward from it. A stalled
            // peer submits the same tick again next frame, and appending that blindly
            // put a duplicate in the middle of the window — after which every frame
            // past it landed on the wrong tick at the far end. It desynced a match in
            // under a minute and looked exactly like a rollback bug.
            auto& past = history[static_cast<std::size_t>(slot)];
            if (!past.empty() && past.back().first == applyAt) {
                past.back().second = frame;
            } else if (!past.empty() && applyAt != past.back().first + 1) {
                // A jump — the session moved on while we were frozen. Start the
                // window again rather than sending a run of frames with a hole in it.
                past.clear();
                past.emplace_back(applyAt, frame);
            } else {
                past.emplace_back(applyAt, frame);
            }
            if (past.size() > static_cast<std::size_t>(kRedundancy)) past.erase(past.begin());

            InputsMessage message;
            message.slot = static_cast<std::uint8_t>(slot);
            message.senderTick = driver.currentTick();
            message.senderAdvantage = static_cast<std::int16_t>(localAdvantage);
            message.baseTick = past.front().first;
            for (const auto& [tick, value] : past) message.frames.push_back(value);
            encodeInputs(message, scratch);
            broadcast(Channel::Input);
        }
    }

    // The furthest any peer has told us it has reached; where catching up aims.
    Tick catchUpTargetTick() const {
        Tick target = driver.currentTick();
        for (const Peer& peer : peers) {
            if (peer.connected && peer.heardTick) target = std::max(target, peer.lastHeardTick);
        }
        return target;
    }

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

    // One file per detection, capped so a pathological session cannot paper the
    // disk. Written with what this machine still holds around the tick — the other
    // machine writes its own, and the diagnosis is the diff of the two.
    int journalsWritten = 0;

    void writeDesyncJournal() {
        if (config.journalDirectory.empty() || journalsWritten >= 4) return;
        ++journalsWritten;

        const std::string path = config.journalDirectory + "/footie-desync-tick" +
                                 std::to_string(desyncReport.tick) + "-" +
                                 (isArbiter() ? "arbiter" : "peer" + std::to_string(selfIndex)) +
                                 ".txt";
        std::FILE* out = std::fopen(path.c_str(), "w");
        if (out == nullptr) {
            logWarn("net: could not write the desync journal to {}", path);
            return;
        }

        std::fprintf(out, "FOOTIE BONANZA desync journal\nbuild:        %s\n",
                     identity.buildLabel.c_str());
        std::fprintf(out, "role:         %s (peer %d)\n", isArbiter() ? "arbiter" : "joiner",
                     selfIndex);
        std::fprintf(out, "detected at:  tick %u\n", desyncReport.tick);
        std::fprintf(out, "local hash:   %016" PRIx64 "\n", desyncReport.localHash);
        std::fprintf(out, "their hash:   %016" PRIx64 "  (peer %d)\n", desyncReport.remoteHash,
                     desyncReport.peerIndex);
        std::fprintf(out, "resyncs:      %d before this\n", desyncReport.resyncAttempts);
        std::fprintf(out, "match seed:   %016" PRIx64 "\n", match.seed);
        std::fprintf(out, "content hash: %016" PRIx64 "   tuning hash: %016" PRIx64 "\n",
                     identity.contentHash, identity.tuningHash);
        std::fprintf(out, "rollback:     %d rollbacks, deepest %d, %d stalls, %d predicted\n\n",
                     driver.stats().rollbacks, driver.stats().deepestRollback,
                     driver.stats().stalls, driver.stats().predictedTicks);

        std::fprintf(out,
                     "Exchange both machines' journals and diff them. The first tick where\n"
                     "the state hashes differ under identical input hashes is a determinism\n"
                     "bug; differing input hashes mean a frame was delivered wrong.\n\n");

        // The window this machine can still speak for. The ring holds roughly
        // config.rollback.historyTicks; anything that has aged out is skipped
        // rather than invented.
        const Tick centre = desyncReport.tick;
        const Tick from = centre > 40 ? centre - 40 : 0;
        const Tick to = centre + 12;

        std::fprintf(out, "tick history (what this machine still holds):\n");
        for (Tick t = from; t <= to; ++t) {
            std::uint64_t stateHash = 0;
            std::uint64_t inputHash = 0;
            if (!driver.snapshotHash(t, stateHash)) continue;
            driver.snapshotInputHash(t, inputHash);
            std::fprintf(out, "  tick %6u  state %016" PRIx64 "  inputs %016" PRIx64 "%s\n", t,
                         stateHash, inputHash, t == centre ? "   <-- reported" : "");
        }

        std::fprintf(out, "\ninputs as simulated (move as float and as raw bits):\n");
        for (int slot = 0; slot < kMaxHumanSlots; ++slot) {
            for (Tick t = from; t <= to; ++t) {
                InputFrame frame;
                bool known = false;
                if (!driver.journalInput(slot, t, frame, known)) break;
                std::fprintf(out,
                             "  slot %d tick %6u held %08x move %+.6f (%08x) %+.6f (%08x) %s\n",
                             slot, t, frame.held, static_cast<double>(frame.move.x),
                             std::bit_cast<std::uint32_t>(frame.move.x),
                             static_cast<double>(frame.move.y),
                             std::bit_cast<std::uint32_t>(frame.move.y),
                             known ? "known" : "predicted");
            }
        }

        std::fclose(out);
        logInfo("net: wrote a desync journal to {}", path);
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
        hello.content = identity.content;
        hello.tuning = identity.tuning;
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
            // Name the mods. Two hashes tell a player that something is wrong and
            // nothing whatsoever about what to do next, which in practice means
            // deleting things at random until it connects.
            reject.detail = describeContentDiff(hello.content, identity.content);
            if (reject.detail.empty()) {
                // Hashes disagree but the lists match: something that is hashed and
                // not listed, such as a mod that failed to load on one side.
                reject.detail = "the mod sets hash differently (" + hex(hello.contentHash) +
                                " against " + hex(identity.contentHash) +
                                ") though both list the same mods";
            }
            return false;
        }
        if (hello.tuningHash != identity.tuningHash) {
            reject.reason = RejectReason::ContentMismatch;
            const std::string which = describeTuningDiff(hello.tuning, identity.tuning);
            reject.detail = which.empty()
                                ? "different tuning values (" + hex(hello.tuningHash) +
                                      " against " + hex(identity.tuningHash) + ")"
                                : "different tuning: " + which;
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
            // Somebody returning inside the rejoin window keeps the slots they had
            // and the AI has been holding. Matched by the slots being AI-played
            // rather than by any notion of identity — a returning player arrives on
            // a fresh connection and there is nothing else to recognise them by,
            // and the worst case is that a stranger takes an abandoned slot in a
            // game they had to be told the address of.
            // The returning connection may land on the *same* entry it left from:
            // the transport frees a peer slot on disconnect and hands the number
            // straight back out, so pump() finds the old entry and marks it
            // connected again rather than making a new one. Looking only at *other*
            // entries therefore found nothing, refused the rejoin, and dropped the
            // player who had just come back — silently, because this refusal did not
            // log either.
            Peer* returning = nullptr;
            if (peer.takenOver) {
                returning = &peer;
            } else {
                for (Peer& other : peers) {
                    if (&other != &peer && !other.connected && other.takenOver) {
                        returning = &other;
                        break;
                    }
                }
            }
            if (returning == nullptr) {
                reject.reason = RejectReason::AlreadyStarted;
                reject.detail = "join before kickoff, or wait for the next match";
                encodeReject(reject, scratch);
                send(peer.handle, Channel::Control);
                logInfo("net: refused {} — {}", hello.displayName, describeReject(reject));
                transport->disconnect(peer.handle);
                peer.connected = false;
                return;
            }

            if (returning != &peer) {
                // Came back on a different connection: move the slots across and
                // retire the placeholder pump() made for it.
                returning->handle = peer.handle;
                peer.connected = false;
                peer.localPlayers = 0;
            }
            returning->connected = true;
            returning->ready = true;
            returning->name = hello.displayName;

            WelcomeMessage back;
            back.peerIndex = static_cast<std::uint8_t>(returning->index);
            back.firstSlot = static_cast<std::uint8_t>(returning->firstSlot);
            back.localPlayers = static_cast<std::uint8_t>(returning->localPlayers);
            back.seed = match.seed;
            back.aiDifficulty = static_cast<std::uint8_t>(match.aiDifficulty);
            back.halfLengthTicks = static_cast<std::uint32_t>(match.halfLengthTicks);
            back.squads[0] = match.squads[0];
            back.squads[1] = match.squads[1];
            back.arena = match.arena;
            back.startTick = static_cast<std::uint32_t>(driver.currentTick());
            encodeWelcome(back, scratch);
            send(returning->handle, Channel::Control);

            // Tell them their own slots have been AI-played since a particular tick.
            // Their driver has to agree about that or it will apply the input they
            // are about to start sending to ticks everyone else played without it.
            // Reliable and ordered, so it lands before the world does.
            for (int slot = returning->firstSlot;
                 slot < returning->firstSlot + returning->localPlayers; ++slot) {
                ControlMessage takeover;
                takeover.kind = ControlKind::AiTakeover;
                takeover.tick = driver.aiTakeoverTick(slot);
                takeover.slot = static_cast<std::uint8_t>(slot);
                if (takeover.tick == std::numeric_limits<Tick>::max()) continue;
                encodeControl(takeover, scratch);
                send(returning->handle, Channel::Control);
            }

            logInfo("net: {} is back, on slot {} — sending them the match",
                    returning->name, returning->firstSlot);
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
        peer.buildLabel = hello.buildLabel;
        peer.content = hello.content;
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
        welcome.buildLabel = identity.buildLabel;
        welcome.content = identity.content;
        encodeWelcome(welcome, scratch);
        send(peer.handle, Channel::Control);

        logInfo("net: {} joined as peer {} on slot {}", peer.name, peer.index, peer.firstSlot);
    }

    void onWelcome(Peer& peer, const WelcomeMessage& welcome) {
        if (hosting) return;

        selfIndex = welcome.peerIndex;
        selfFirstSlot = welcome.firstSlot;
        peer.buildLabel = welcome.buildLabel;
        peer.content = welcome.content;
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

        rejoinFromTick = static_cast<Tick>(welcome.startTick);
        state = SessionState::Lobby;
        if (rejoinFromTick > 0) {
            logInfo("net: rejoining a match already at tick {}", rejoinFromTick);
        } else {
            logInfo("net: joined as peer {} on slot {}", selfIndex, selfFirstSlot);
        }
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
                peer.quietFrames = 0;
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
        writeDesyncJournal();
        fail("the two machines did not start from the same match (" + hex(startHash) +
             " against " + hex(theirs) +
             ") — same protocol and content, so this is a difference the handshake "
             "cannot see: check both are the same build");
    }

    void onStateHash(Peer& peer, const StateHashMessage& message) {
        if (desyncReport.detected) return;
        if (message.tick > 0 && driver.currentTick() < hashQuietUntil) return;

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

        // Written before the repair is attempted, not after it fails: a resync
        // that works destroys the very state someone would need to work out why
        // it was necessary.
        writeDesyncJournal();

        // One repair attempt, by taking the arbiter's world (DESIGN.md 3.7). The
        // arbiter does not ask anybody — it is the one being copied — and a second
        // divergence after a resync ends the match, because whatever is causing it
        // is not something copying state can fix.
        if (desyncReport.resyncAttempts == 0 && !isArbiter()) {
            ++desyncReport.resyncAttempts;
            desyncReport.detected = false;
            logWarn("net: desynced from peer {} at tick {} ({} against {}) — asking for "
                    "their world",
                    peer.index, message.tick, hex(local), hex(message.hash));

            transferState = TransferState::Receiving;
            transferFreezes = false;
            quietenHashChecks();
            ControlMessage request;
            request.kind = ControlKind::ResyncRequest;
            request.tick = message.tick;
            request.slot = static_cast<std::uint8_t>(selfIndex);
            encodeControl(request, scratch);
            broadcast(Channel::Control);
            return;
        }
        if (isArbiter() && desyncReport.resyncAttempts == 0) {
            ++desyncReport.resyncAttempts;
            desyncReport.detected = false;
            logWarn("net: peer {} disagrees at tick {}; waiting for it to ask for our world",
                    peer.index, message.tick);
            quietenHashChecks();
            return;
        }

        fail("desynced from peer " + std::to_string(peer.index) + " at tick " +
             std::to_string(message.tick) + " (" + hex(local) + " against " +
             hex(message.hash) + ") and a resync did not fix it");
    }

    // Control messages that arrived before there was a match to apply them to.
    //
    // A rejoining peer is told "your slot has been played by the AI since tick N"
    // in the same breath as the Welcome, and that lands a frame before it has
    // spawned a world and bound a driver. Dropping it meant the returning peer
    // never knew its own slot was not its own yet, so it never produced the empty
    // frames everyone else was producing for it — and its confirmation, and with it
    // the whole session, stopped dead.
    std::vector<std::pair<int, ControlMessage>> pendingControl;

    void onControl(int fromPeerIndex, const ControlMessage& message) {
        if (sim == nullptr) {
            pendingControl.emplace_back(fromPeerIndex, message);
            return;
        }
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
            case ControlKind::RejoinRequest:
                // Only the arbiter answers, so a four-peer mesh does not send four
                // copies of the world to somebody who needs one.
                if (isArbiter()) {
                    for (const Peer& peer : peers) {
                        if (peer.index == message.slot && peer.connected) {
                            transferState = TransferState::Sending;
                            sendWorld(peer.handle);
                            transferState = TransferState::Idle;
                            break;
                        }
                    }
                }
                break;

            case ControlKind::ResyncRequest:
                quietenHashChecks();
                if (isArbiter()) {
                    for (const Peer& peer : peers) {
                        if (peer.index == message.slot && peer.connected) {
                            sendWorld(peer.handle);
                            break;
                        }
                    }
                }
                break;

            case ControlKind::RejoinReady:
                // They have the world and are level with us. Name the tick their
                // slots become theirs again — far enough ahead that everybody hears
                // about it first.
                if (isArbiter()) {
                    for (Peer& peer : peers) {
                        if (peer.index != message.slot) continue;
                        const Tick resumeAt = driver.currentTick() + 20;
                        for (int slot = peer.firstSlot;
                             slot < peer.firstSlot + peer.localPlayers; ++slot) {
                            ControlMessage resume;
                            resume.kind = ControlKind::HumanResume;
                            resume.tick = resumeAt;
                            resume.slot = static_cast<std::uint8_t>(slot);
                            encodeControl(resume, scratch);
                            broadcast(Channel::Control);
                            driver.scheduleHumanResume(slot, resumeAt);
                        }
                        peer.takenOver = false;
                        break;
                    }
                }
                break;

            case ControlKind::HumanResume:
                driver.scheduleHumanResume(message.slot, message.tick);
                if (message.slot >= selfFirstSlot &&
                    message.slot < selfFirstSlot + identity.localPlayers) {
                    ownSlotsAreAi = false;
                }
                for (Peer& peer : peers) {
                    if (message.slot >= peer.firstSlot &&
                        message.slot < peer.firstSlot + peer.localPlayers) {
                        peer.takenOver = false;
                    }
                }
                break;

            case ControlKind::Bye: {
                // One player leaving is not the end of the match. The host carries on
                // with the AI in their place — ending the session here meant a single
                // guest quitting closed everybody's game, which the soak found within
                // seconds of anyone doing it politely.
                for (Peer& peer : peers) {
                    if (peer.index != fromPeerIndex) continue;
                    peer.connected = false;
                    if (isArbiter()) takeOver(peer);
                    break;
                }

                // Unless it was the host telling a joiner the match is over, in which
                // case there is nothing left to play.
                if (!hosting && fromPeerIndex == 0) state = SessionState::Ended;
                break;
            }
            case ControlKind::PauseVote:
                // Only the arbiter answers, so four peers voting at once produce one
                // decision rather than four different ticks.
                if (!isArbiter()) break;
                if (message.flag != 0) {
                    if (paused || pausePending) break;
                    ControlMessage decision;
                    decision.kind = ControlKind::PauseAt;
                    decision.flag = 1;
                    // Far enough ahead that every peer, including one running a few
                    // ticks behind, can reach it before being told to stop.
                    decision.tick = std::max(driver.currentTick(), catchUpTargetTick()) + 12;
                    encodeControl(decision, scratch);
                    broadcast(Channel::Control);
                    onControl(selfIndex, decision);
                } else {
                    ControlMessage decision;
                    decision.kind = ControlKind::PauseAt;
                    decision.flag = 0;
                    decision.tick = driver.currentTick();
                    encodeControl(decision, scratch);
                    broadcast(Channel::Control);
                    onControl(selfIndex, decision);
                }
                break;

            case ControlKind::PauseAt:
                if (message.flag != 0) {
                    pauseAtTick = message.tick;
                    pausePending = true;
                    logInfo("net: pausing at tick {}", message.tick);
                } else {
                    pausePending = false;
                    paused = false;
                    logInfo("net: resuming");
                }
                break;
        }
    }

    // The arbiter's one in-match decision, and it is bookkeeping: a peer has stopped
    // sending, so from an agreed tick the AI plays its characters.
    void takeOver(Peer& peer) {
        if (peer.takenOver || !isArbiter() || sim == nullptr) return;
        peer.takenOver = true;

        for (int slot = peer.firstSlot; slot < peer.firstSlot + peer.localPlayers; ++slot) {
            // The first tick we have *no* input for — not the tick after the newest
            // one we hold. Those are different numbers whenever a packet arrived out
            // of order or a gap was left behind, and taking the newest one leaves the
            // holes below it unfilled: the AI takes over from tick 12 while everyone
            // still waits forever for the frame from tick 3.
            const Tick from = driver.firstMissing(slot, driver.confirmedTick());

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
                        if (decodeInputs(event.payload, inputs)) {
                            if (event.channel == Channel::Control) {
                                logInfo("net: got {} catch-up frames for slot {} from tick {}",
                                        inputs.frames.size(), inputs.slot, inputs.baseTick);
                            }
                            self.onInputs(inputs);
                        }
                        break;
                    }
                    case MessageType::StateHash: {
                        StateHashMessage hash;
                        if (decodeStateHash(event.payload, hash)) self.onStateHash(*peer, hash);
                        break;
                    }
                    case MessageType::Snapshot: {
                        SnapshotMessage snapshot;
                        if (decodeSnapshot(event.payload, snapshot)) self.onSnapshot(snapshot);
                        break;
                    }
                    case MessageType::Control: {
                        ControlMessage control;
                        if (decodeControl(event.payload, control)) {
                            self.onControl(peer->index, control);
                        }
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

    for (const auto& [fromIndex, queued] : self.pendingControl) {
        self.onControl(fromIndex, queued);
    }
    self.pendingControl.clear();

    // Joining a match in progress: the freshly spawned world is the right shape but
    // the wrong moment, so ask for the real one rather than playing a different
    // match from tick zero. The start-hash check above is skipped for the same
    // reason — of course they differ.
    if (self.rejoinFromTick > 0) {
        self.desyncReport = DesyncReport{};
        self.transferState = TransferState::Receiving;
        self.transferFreezes = true;
        self.awaitingResume = true;
        self.ownSlotsAreAi = true;

        ControlMessage request;
        request.kind = ControlKind::RejoinRequest;
        request.tick = self.rejoinFromTick;
        request.slot = static_cast<std::uint8_t>(self.selfIndex);
        encodeControl(request, self.scratch);
        self.broadcast(Channel::Control);
    }
}

TickOutcome Session::advance(std::span<const InputFrame> localFrames) {
    Impl& self = *impl_;
    if (self.sim == nullptr || self.state != SessionState::Playing) return TickOutcome::Stalled;

    // Paused, or about to be. The simulation stops on the agreed tick and not a
    // frame earlier — a peer that stopped as soon as it voted would simply be
    // behind, which is the thing pause is supposed to avoid.
    if (self.pausePending && !self.paused && self.driver.currentTick() >= self.pauseAtTick) {
        self.paused = true;
    }
    if (self.paused) {
        // Input keeps flowing while stopped, for two reasons: the silence timer that
        // hands a slot to the AI must not fire on a player who is merely paused, and
        // the frames for the ticks after the resume have to be in flight before the
        // resume happens or everybody stalls on the first tick back.
        const Tick resumeAt = self.driver.currentTick() +
                              static_cast<Tick>(std::max(0, self.config.rollback.inputDelayTicks));
        self.sendLocalInput(localFrames, resumeAt, true);
        return TickOutcome::Paced;
    }

    // Local input goes out first, whatever else is happening. A peer waiting for a
    // world is still holding a controller, and the rest of the session cannot
    // advance without its frames — that is a deadlock, and it is what this used to
    // do: the peer receiving a world stopped sending input, everybody stalled
    // waiting for it, and the match sat frozen forever with both sides blaming the
    // network.
    //
    // While frozen the frames are labelled with where the *session* is rather than
    // where we are, since that is the tick they will be played on.
    const bool frozen =
        (self.transferState == TransferState::Receiving && self.transferFreezes) ||
        self.transferState == TransferState::CatchingUp;
    const Tick base = frozen ? self.catchUpTargetTick() : self.driver.currentTick();
    const Tick applyAt =
        base + static_cast<Tick>(std::max(0, self.config.rollback.inputDelayTicks));
    self.sendLocalInput(localFrames, applyAt, frozen);

    // A rejoining peer waits: the world it has is not this match. A resyncing peer
    // keeps playing its own — wrong — copy until the replacement arrives, because
    // everyone else needs its input in the meantime and it is about to throw the
    // result away regardless.
    if (self.transferState == TransferState::Receiving && self.transferFreezes) {
        return TickOutcome::Paced;
    }

    // Replaying from the world we were given, using the inputs that arrived while it
    // was in flight. Several ticks a frame, so a two-second gap closes in about half
    // a second rather than never — a peer catching up one tick per frame never
    // catches up at all.
    if (self.transferState == TransferState::CatchingUp) {
        for (int i = 0; i < self.config.catchUpTicksPerFrame &&
                        self.driver.currentTick() < self.catchUpTarget;
             ++i) {
            if (!self.driver.advance()) break;
        }
        self.catchUpTarget = std::max(self.catchUpTarget, self.catchUpTargetTick());

        // Not until somebody has told us where the match actually is. Straight after
        // adopting a world, no peer tick has arrived yet, so the target is our own
        // tick and the catch-up ends before it starts — the peer then plays on at
        // normal speed several hundred ticks in the past, feeling perfectly healthy
        // right up until it runs out of the other side's input.
        const bool knowWhereTheMatchIs = std::any_of(
            self.peers.begin(), self.peers.end(),
            [](const Impl::Peer& peer) { return peer.connected && peer.heardTick; });

        if (knowWhereTheMatchIs && self.driver.currentTick() + 2 >= self.catchUpTarget) {
            self.transferState = TransferState::Idle;
            self.transferFreezes = false;
            self.startHash = 0;
            logInfo("net: caught up at tick {}", self.driver.currentTick());

            if (self.awaitingResume) {
                self.awaitingResume = false;
                ControlMessage ready;
                ready.kind = ControlKind::RejoinReady;
                ready.tick = self.driver.currentTick();
                ready.slot = static_cast<std::uint8_t>(self.selfIndex);
                encodeControl(ready, self.scratch);
                self.broadcast(Channel::Control);
            }
        }
        return TickOutcome::Paced;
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

    bool advanced = self.driver.advance();

    // Behind the rest of the session, for whatever reason — a hitch, a long frame,
    // a world just adopted — so run a few extra ticks rather than staying behind
    // forever at one tick per frame. This is the mirror of the frame-advantage
    // pacing above: that one gives a tick back, this one takes a few.
    if (advanced) {
        const Tick target = self.catchUpTargetTick();
        for (int i = 0; i < self.config.catchUpTicksPerFrame &&
                        self.driver.currentTick() + 2 < target;
             ++i) {
            // Each extra tick needs a frame of its own, or the peer outruns its own
            // input: local input is produced once per rendered frame, so advancing
            // several ticks in one frame while submitting one leaves gaps that
            // everybody — including this peer — then waits on forever. The player's
            // hands have not moved in the meantime, so repeating the frame is also
            // the truthful thing to send.
            const Tick extraAt = self.driver.currentTick() +
                                 static_cast<Tick>(
                                     std::max(0, self.config.rollback.inputDelayTicks));
            self.sendLocalInput(localFrames, extraAt, false);
            if (!self.driver.advance()) break;
        }
    }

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
            ++peer.quietFrames;
            if (peer.quietFrames > static_cast<int>(self.config.silenceBeforeTakeover)) {
                self.takeOver(peer);
            }
        }
    }

    return advanced ? TickOutcome::Advanced : TickOutcome::Stalled;
}

void Session::votePause(bool wantPaused) {
    Impl& self = *impl_;
    if (self.transport == nullptr || self.state != SessionState::Playing) return;

    ControlMessage vote;
    vote.kind = ControlKind::PauseVote;
    vote.flag = wantPaused ? 1 : 0;
    vote.tick = self.driver.currentTick();
    vote.slot = static_cast<std::uint8_t>(self.selfIndex);

    // The arbiter decides, including when the arbiter is us.
    if (self.isArbiter()) {
        self.onControl(self.selfIndex, vote);
        return;
    }
    encodeControl(vote, self.scratch);
    self.broadcast(Channel::Control);
}

bool Session::isPaused() const { return impl_->paused; }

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
TransferState Session::transfer() const { return impl_->transferState; }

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
        view.buildLabel = peer.buildLabel;
        view.content = peer.content;
        out.push_back(std::move(view));
    }
    return out;
}

RollbackDriver* Session::driver() { return impl_->sim != nullptr ? &impl_->driver : nullptr; }
const RollbackDriver* Session::driver() const {
    return impl_->sim != nullptr ? &impl_->driver : nullptr;
}

}  // namespace fb
