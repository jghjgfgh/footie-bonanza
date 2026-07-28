#include "footie/net/input_ring.h"

namespace fb {

void InputRing::reset() {
    slots_ = {};
    lastKnown_ = InputFrame{};
    confirmed_ = 0;
    anyKnown_ = false;
}

void InputRing::assumeConfirmedThrough(Tick tick) {
    if (tick <= confirmed_) return;
    confirmed_ = tick;
    anyKnown_ = true;

    // The ring itself is left alone: those ticks are behind the snapshot and will
    // never be asked for again. Only the confirmation point moves.
}

bool InputRing::submit(Tick tick, const InputFrame& frame) {
    Slot& slot = slotFor(tick);

    // A frame this old has already left the window; it cannot change anything we
    // are still able to correct, so accepting it would only risk rewriting a slot
    // that now belongs to a much later tick.
    if (slot.used && slot.tick > tick) return false;

    // Was there a prediction here, and was it wrong? That is the entire question
    // rollback exists to answer.
    const bool contradicts = slot.used && slot.tick == tick && !slot.known &&
                             !(slot.frame == frame);

    slot.frame = frame;
    slot.tick = tick;
    slot.known = true;
    slot.used = true;

    if (!anyKnown_ || tick >= confirmed_) lastKnown_ = frame;
    anyKnown_ = true;

    advanceConfirmed();
    return contradicts;
}

InputFrame InputRing::at(Tick tick) const {
    const Slot& slot = slotFor(tick);
    if (slot.used && slot.tick == tick) return slot.frame;

    // Prediction: repeat the last thing we know they did. Right far more often than
    // it is wrong, because a player holding a direction holds it for many ticks.
    return lastKnown_;
}

InputFrame InputRing::predictFor(Tick tick) {
    Slot& slot = slotFor(tick);
    if (slot.used && slot.tick == tick) return slot.frame;

    slot.frame = lastKnown_;
    slot.tick = tick;
    slot.known = false;   // a guess, and marked as one
    slot.used = true;
    return slot.frame;
}

bool InputRing::isKnown(Tick tick) const {
    const Slot& slot = slotFor(tick);
    return slot.used && slot.tick == tick && slot.known;
}

void InputRing::advanceConfirmed() {
    // Walk forward while every tick is known. Stopping at the first gap is what
    // makes this "confirmed" rather than "mostly arrived": a snapshot older than
    // this can be discarded, and one newer cannot.
    while (true) {
        const Slot& slot = slotFor(confirmed_);
        if (!(slot.used && slot.tick == confirmed_ && slot.known)) break;
        ++confirmed_;
    }
}

}  // namespace fb
