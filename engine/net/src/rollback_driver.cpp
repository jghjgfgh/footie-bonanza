#include "footie/net/rollback_driver.h"

#include <algorithm>
#include <limits>

#include "footie/core/hash.h"
#include "footie/core/log.h"
#include "footie/sim/systems.h"
#include "footie/sim/world.h"

namespace fb {

void RollbackDriver::attach(Simulation& sim, const RollbackConfig& config) {
    sim_ = &sim;
    config_ = config;
    stats_ = RollbackStats{};

    for (InputRing& ring : inputs_) ring.reset();
    aiFrom_.fill(std::numeric_limits<Tick>::max());
    humanFrom_.fill(std::numeric_limits<Tick>::max());
    history_.assign(static_cast<std::size_t>(std::max(2, config.historyTicks)), Snapshot{});
    dirty_ = false;
    dirtyFrom_ = 0;

    // The first `inputDelayTicks` ticks can never carry input: local presses are
    // scheduled that far ahead, so nothing is ever submitted for them. Left unknown
    // they pin the confirmed tick at zero and the driver stalls on tick one and
    // never moves again. Every peer fills them the same way, so agreeing costs
    // nothing.
    for (int slot = 0; slot < kMaxHumanSlots; ++slot) {
        for (int tick = 0; tick < config_.inputDelayTicks; ++tick) {
            inputs_[static_cast<std::size_t>(slot)].submit(static_cast<Tick>(tick), InputFrame{});
        }
    }
}

void RollbackDriver::submitLocal(int slot, const InputFrame& frame) {
    if (!sim_ || slot < 0 || slot >= kMaxHumanSlots) return;

    // Local input lands in the future, not now. That gap is the whole reason a
    // remote peer can have our input in time to simulate the same tick we do.
    const Tick at = sim_->currentTick() + static_cast<Tick>(std::max(0, config_.inputDelayTicks));
    inputs_[static_cast<std::size_t>(slot)].submit(at, frame);
}

void RollbackDriver::scheduleAiTakeover(int slot, Tick at) {
    if (!sim_ || slot < 0 || slot >= kMaxHumanSlots) return;
    // Already AI-played at that tick? Then there is nothing to schedule. Comparing
    // against the takeover alone was wrong once a slot could be handed back: a
    // player who left, returned, and left again was refused a second takeover
    // because the *first* one was still on the books, and the match sat stalling for
    // input from somebody who had gone.
    const auto index = static_cast<std::size_t>(slot);
    if (aiFrom_[index] <= at && humanFrom_[index] > at) return;
    aiFrom_[index] = at;
    humanFrom_[index] = std::numeric_limits<Tick>::max();

    // Fill the ring from the takeover tick to now, immediately.
    //
    // Leaving it to applyInputsFor — which supplies the empty frame for whichever
    // tick is being simulated — is a deadlock waiting to happen: confirmation cannot
    // pass a tick with no frame, the driver cannot simulate more than the window
    // past its confirmed tick, and so the one tick that needed filling never gets
    // simulated and never gets filled. Both peers then sit still for the rest of the
    // match, each of them stalled on input for a player who left.
    for (Tick tick = at; tick <= sim_->currentTick(); ++tick) {
        inputs_[static_cast<std::size_t>(slot)].submit(tick, InputFrame{});
    }

    logInfo("net: slot {} is played by the AI from tick {}", slot, at);

    // Ticks from `at` onward were simulated on a guess about a player who is not
    // coming back. Correct them the same way any other wrong prediction is
    // corrected, rather than living with a divergence nobody would ever detect.
    if (at < sim_->currentTick() && (!dirty_ || at < dirtyFrom_)) {
        dirty_ = true;
        dirtyFrom_ = at;
    }
}

Tick RollbackDriver::aiTakeoverTick(int slot) const {
    if (slot < 0 || slot >= kMaxHumanSlots) return std::numeric_limits<Tick>::max();
    return aiFrom_[static_cast<std::size_t>(slot)];
}

Tick RollbackDriver::lastKnownTick(int slot) const {
    if (!sim_ || slot < 0 || slot >= kMaxHumanSlots) return 0;
    const InputRing& ring = inputs_[static_cast<std::size_t>(slot)];
    Tick tick = sim_->currentTick();
    for (int scanned = 0; scanned < InputRing::kCapacity && tick > 0; ++scanned, --tick) {
        if (ring.isKnown(tick)) return tick;
    }
    return tick;
}

InputFrame RollbackDriver::inputFor(int slot, Tick tick) const {
    if (slot < 0 || slot >= kMaxHumanSlots) return InputFrame{};
    return inputs_[static_cast<std::size_t>(slot)].at(tick);
}

void RollbackDriver::scheduleHumanResume(int slot, Tick at) {
    if (!sim_ || slot < 0 || slot >= kMaxHumanSlots) return;
    if (at <= aiFrom_[static_cast<std::size_t>(slot)]) return;   // nothing to resume from
    humanFrom_[static_cast<std::size_t>(slot)] = at;

    logInfo("net: slot {} is played by its own player again from tick {}", slot, at);

    if (at < sim_->currentTick() && (!dirty_ || at < dirtyFrom_)) {
        dirty_ = true;
        dirtyFrom_ = at;
    }
}

Tick RollbackDriver::humanResumeTick(int slot) const {
    if (slot < 0 || slot >= kMaxHumanSlots) return std::numeric_limits<Tick>::max();
    return humanFrom_[static_cast<std::size_t>(slot)];
}

bool RollbackDriver::adoptSnapshot(const SimSnapshotState& state) {
    if (!sim_) return false;
    if (!restoreSimState(sim_->world(), state)) return false;

    // The snapshot ring describes a timeline this peer never played, so it is
    // dropped rather than kept: a correction that restored one of those would put
    // the world somewhere it has never been.
    for (Snapshot& snapshot : history_) snapshot.used = false;
    dirty_ = false;
    dirtyFrom_ = 0;

    // Everything before this world's tick is settled by definition.
    for (InputRing& ring : inputs_) ring.assumeConfirmedThrough(state.tick);
    return true;
}

bool RollbackDriver::isSlotKnown(int slot, Tick tick) const {
    if (slot < 0 || slot >= kMaxHumanSlots) return false;
    return inputs_[static_cast<std::size_t>(slot)].isKnown(tick);
}

Tick RollbackDriver::firstMissing(int slot, Tick from) const {
    if (slot < 0 || slot >= kMaxHumanSlots) return from;
    const InputRing& ring = inputs_[static_cast<std::size_t>(slot)];
    for (int i = 0; i < InputRing::kCapacity; ++i) {
        if (!ring.isKnown(from + static_cast<Tick>(i))) return from + static_cast<Tick>(i);
    }
    return from + static_cast<Tick>(InputRing::kCapacity);
}

void RollbackDriver::applyTakeovers(Tick tick) {
    if (!sim_) return;
    for (int slot = 0; slot < kMaxHumanSlots; ++slot) {
        const auto index = static_cast<std::size_t>(slot);
        if (tick < aiFrom_[index]) continue;
        if (tick >= humanFrom_[index]) {
            resumeHumanSlot(sim_->world(), slot);
            continue;
        }
        releaseHumanSlot(sim_->world(), slot);
    }
}

void RollbackDriver::submitLocalAt(int slot, Tick at, const InputFrame& frame) {
    if (!sim_ || slot < 0 || slot >= kMaxHumanSlots) return;
    inputs_[static_cast<std::size_t>(slot)].submit(at, frame);
}

void RollbackDriver::submitRemote(int slot, Tick tick, const InputFrame& frame) {
    if (!sim_ || slot < 0 || slot >= kMaxHumanSlots) return;

    // Anything a departed peer managed to send for a tick it no longer owns is
    // discarded. The takeover tick is agreed; what arrived after it is not, and one
    // peer acting on a straggling packet that another peer never received is
    // exactly the sort of thing that ends a match forty seconds later.
    if (tick >= aiFrom_[static_cast<std::size_t>(slot)] &&
        tick < humanFrom_[static_cast<std::size_t>(slot)]) {
        return;
    }

    const bool contradicted = inputs_[static_cast<std::size_t>(slot)].submit(tick, frame);
    if (!contradicted) return;
    // Already simulated on a guess that turned out wrong. Remember the earliest such
    // tick; advance() does the correction, so that one packet arriving does not
    // trigger a rollback per packet when eight arrive at once.
    if (tick >= sim_->currentTick()) return;
    if (!dirty_ || tick < dirtyFrom_) {
        dirty_ = true;
        dirtyFrom_ = tick;
    }
}

bool RollbackDriver::journalInput(int slot, Tick tick, InputFrame& out, bool& known) const {
    if (slot < 0 || slot >= kMaxHumanSlots) return false;
    if ((config_.activeSlotMask & (1u << static_cast<unsigned>(slot))) == 0) return false;
    out = inputs_[static_cast<std::size_t>(slot)].at(tick);
    known = inputs_[static_cast<std::size_t>(slot)].isKnown(tick);
    return true;
}

Tick RollbackDriver::confirmedTick() const {
    // Only the slots in play. An unused slot never receives anything, so including
    // it would peg the confirmed tick at zero for the whole match.
    Tick earliest = std::numeric_limits<Tick>::max();
    bool any = false;
    for (int slot = 0; slot < kMaxHumanSlots; ++slot) {
        if ((config_.activeSlotMask & (1u << slot)) == 0) continue;
        earliest = std::min(earliest, inputs_[static_cast<std::size_t>(slot)].confirmedTick());
        any = true;
    }
    return any ? earliest : (sim_ ? sim_->currentTick() : 0);
}

bool RollbackDriver::snapshotHash(Tick tick, std::uint64_t& out) const {
    if (history_.empty()) return false;
    const Snapshot& slot = history_[static_cast<std::size_t>(tick % history_.size())];
    if (!slot.used || slot.tick != tick) return false;
    out = slot.hash;
    return true;
}

bool RollbackDriver::snapshotInputHash(Tick tick, std::uint64_t& out) const {
    if (history_.empty()) return false;
    const Snapshot& slot = history_[static_cast<std::size_t>(tick % history_.size())];
    if (!slot.used || slot.tick != tick) return false;
    out = slot.inputHash;
    return true;
}

void RollbackDriver::takeSnapshot() {
    if (!sim_ || history_.empty()) return;
    const Tick tick = sim_->currentTick();
    Snapshot& slot = history_[static_cast<std::size_t>(tick % history_.size())];
    saveSimState(sim_->world(), slot.state);
    slot.hash = sim_->world().stateHash();
    slot.inputHash = hashBytes(sim_->world().humanInput.data(),
                               sizeof(InputFrame) * sim_->world().humanInput.size());
    slot.tick = tick;
    slot.used = true;
}

bool RollbackDriver::restoreTo(Tick tick) {
    if (!sim_ || history_.empty()) return false;
    Snapshot& slot = history_[static_cast<std::size_t>(tick % history_.size())];
    if (!slot.used || slot.tick != tick) return false;
    return restoreSimState(sim_->world(), slot.state);
}

void RollbackDriver::applyInputsFor(Tick tick) {
    if (!sim_) return;
    World& world = sim_->world();
    for (int slot = 0; slot < kMaxHumanSlots; ++slot) {
        const auto index = static_cast<std::size_t>(slot);
        if (tick >= aiFrom_[index] && tick < humanFrom_[index]) {
            // Submitted rather than merely used: an empty frame that is *known*
            // advances confirmation, and without that the session would wait
            // forever on input from a peer that has gone.
            inputs_[static_cast<std::size_t>(slot)].submit(tick, InputFrame{});
            world.humanInput[static_cast<std::size_t>(slot)] = InputFrame{};
            continue;
        }
        // predictFor rather than at: simulating a tick on a guess only counts as a
        // prediction if the guess is written down, and an unrecorded guess can
        // never be found wrong.
        world.humanInput[static_cast<std::size_t>(slot)] =
            inputs_[static_cast<std::size_t>(slot)].predictFor(tick);
    }
}

bool RollbackDriver::advance() {
    if (!sim_) return false;

    const Tick present = sim_->currentTick();

    // --- flow control -------------------------------------------------------
    // Never run further ahead of confirmed input than the rollback window. This is
    // the invariant the whole scheme rests on: if predictions can only be that deep,
    // then any correction that arrives is always still reachable by a snapshot we
    // kept. Without it the driver runs ahead as fast as the frame loop allows, and a
    // contradiction arriving past the window has to be *dropped* — which is not a
    // stall, it is a permanent desync that no later packet can heal.
    //
    // Waiting is what a stall actually means: the peer stops, shows a connection
    // indicator, and resumes when the other end catches up.
    // Greater-or-equal, not greater. confirmedTick() is the first *unknown* tick,
    // so a correction can land on it, and allowing present == confirmed + window
    // before ticking leaves present one past the window afterwards — which showed
    // up as corrections exactly nine ticks deep against an eight-tick window.
    const Tick confirmed = confirmedTick();
    if (present >= confirmed + static_cast<Tick>(config_.maxRollbackTicks)) {
        ++stats_.stalls;
        return false;
    }

    // --- correction ---------------------------------------------------------
    if (dirty_ && dirtyFrom_ < present) {
        const auto depth = static_cast<int>(present - dirtyFrom_);

        // Flow control above means this should be unreachable: a contradiction can
        // only concern a tick inside the window. If it ever fires, the invariant has
        // been broken somewhere and the match is already wrong — say so loudly
        // rather than quietly carrying on with two different games.
        if (depth > config_.maxRollbackTicks) {
            ++stats_.stalls;
            dirty_ = false;
            logError("rollback: correction {} ticks back, past the {}-tick window — "
                     "this peer has desynced",
                     depth, config_.maxRollbackTicks);
            return false;
        }

        if (restoreTo(dirtyFrom_)) {
            ++stats_.rollbacks;
            // Presentation has already seen everything up to here. The ticks about
            // to be replayed will emit it all again, and the player should not see
            // the same goal celebrated twice.
            sim_->world().bus.beginResimulation();
            stats_.rolledBackTicks += depth;
            stats_.deepestRollback = std::max(stats_.deepestRollback, depth);

            // Re-simulate to the present with what actually happened. The events
            // these ticks re-emit are deduped by (tick, seq) on the presentation
            // lane, and sim-lane subscribers — rules, mods — simply run again,
            // because they are part of the deterministic simulation.
            for (Tick tick = dirtyFrom_; tick < present; ++tick) {
                applyInputsFor(tick);
                applyTakeovers(tick);
                takeSnapshot();
                sim_->tick();
            }
        } else {
            // The snapshot aged out. Nothing to be done about the past; carry on
            // from the present rather than pretending.
            ++stats_.stalls;
        }
        dirty_ = false;
    }

    // --- the new tick --------------------------------------------------------
    bool predicted = false;
    for (int slot = 0; slot < kMaxHumanSlots; ++slot) {
        if (!inputs_[static_cast<std::size_t>(slot)].isKnown(present)) predicted = true;
    }
    if (predicted) ++stats_.predictedTicks;

    applyInputsFor(present);
    applyTakeovers(present);
    takeSnapshot();
    sim_->tick();
    return true;
}

}  // namespace fb
