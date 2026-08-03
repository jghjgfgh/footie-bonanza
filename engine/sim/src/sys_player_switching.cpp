// Player control handover, manual and automatic (DESIGN.md 3.6).
//
// Auto-switch is not a convenience toggle. Without it a solo player passes to an
// AI teammate and is not controlling the receiver, so they cannot hit the
// one-timer, so Perfect Passes — the game's central team-play mechanic — only
// ever pay off in couch co-op. This is the system that connects the passing
// game to the finishing game for one player.
//
// It runs after event dispatch so it can react to this tick's OnPass, and before
// the snapshot so the handover is visible on the same frame.

#include <algorithm>
#include <vector>

#include "footie/sim/systems.h"
#include "footie/sim/world.h"

namespace fb {
namespace {

// The entity a given human slot currently controls, or null.
entt::entity controlledBy(const World& w, int slot) {
    for (auto [entity, human] : w.registry.view<CHumanControlled>().each()) {
        if (human.slot == slot) return entity;
    }
    return entt::null;
}

bool isClaimedByAnother(const World& w, entt::entity target, int slot) {
    const auto* human = w.registry.try_get<CHumanControlled>(target);
    return human != nullptr && human->slot != slot;
}

bool isSwitchable(const World& w, entt::entity target) {
    if (!w.registry.valid(target)) return false;
    const auto* team = w.registry.try_get<CTeam>(target);
    if (!team) return false;

    // The keeper is claimable exactly while the ball is its business: holding
    // it, or about to receive a pass. Design assumption 2 said "never", and the
    // first real play session overturned it — a back-pass you cannot follow is
    // a possession you can only watch. Outside those moments the keeper stays
    // the AI's, so nobody is stranded playing goalkeeper.
    if (team->role == Role::Keeper) {
        const auto* ball =
            w.registry.valid(w.ball) ? w.registry.try_get<CBall>(w.ball) : nullptr;
        if (!ball) return false;
        const EntityId id = World::toId(target);
        const bool holding = ball->mode == BallMode::Carried && ball->carrier == id;
        const bool expecting =
            ball->mode == BallMode::PassInFlight && ball->intendedReceiver == id;
        if (!holding && !expecting) return false;
    }
    return w.registry.all_of<CCharState, CPlayerInput, CCharController>(target);
}

// Moves a slot's control to `target`. Releasing the previous character clears
// its input: otherwise it keeps acting on the last frame the human gave it, and
// a player who was sprinting when they passed would sprint away forever.
void giveControl(World& w, int slot, entt::entity target) {
    const entt::entity previous = controlledBy(w, slot);
    if (previous == target) return;

    if (w.registry.valid(previous)) {
        w.registry.remove<CHumanControlled>(previous);
        if (auto* input = w.registry.try_get<CPlayerInput>(previous)) {
            input->frame = InputFrame{};
            input->buffer.clear();
        }
        if (auto* charge = w.registry.try_get<CChargeMeter>(previous)) {
            // A charge in progress belongs to the player, not the character.
            charge->charging = false;
            charge->charge = 0.0f;
            charge->heldTicks = 0;
        }
    }

    if (w.registry.valid(target)) {
        w.registry.emplace_or_replace<CHumanControlled>(
            target, CHumanControlled{static_cast<std::int8_t>(slot)});

        if (auto* input = w.registry.try_get<CPlayerInput>(target)) {
            // Drop buffered intent — a press meant for the passer must not fire
            // on the receiver — but seed the held mask with what the player is
            // physically holding right now.
            //
            // Zeroing it instead manufactures phantom presses: next tick,
            // SysInputCollect derives edges against this frame, sees held going
            // 0 -> pressed, and reports a fresh press for every button the
            // player merely had down. That is how holding shoot while passing
            // ended up firing a shot from the receiver.
            input->buffer.clear();
            input->frame = InputFrame{};
            input->frame.held = w.humanInput[static_cast<std::size_t>(slot)].held;
        }
    }
}

// Nearest switchable, unclaimed teammate to the ball — the manual switch target.
// The switchable teammate nearest to `near` — the handover for a pass whose
// receiver can never be controlled (the keeper): control goes to whoever is
// best placed for the ball that is about to come back out.
entt::entity nearestSwitchable(const World& w, int slot, entt::entity near) {
    const entt::entity current = controlledBy(w, slot);
    const auto* currentTeam =
        w.registry.valid(current) ? w.registry.try_get<CTeam>(current) : nullptr;
    const auto* nearTransform =
        w.registry.valid(near) ? w.registry.try_get<CTransform>(near) : nullptr;
    if (!currentTeam || !nearTransform) return entt::null;

    entt::entity best = entt::null;
    EntityId bestId = kNoEntity;
    float bestDistance = 0.0f;
    for (auto [entity, transform, team] : w.registry.view<CTransform, CTeam>().each()) {
        if (team.team != currentTeam->team) continue;
        if (!isSwitchable(w, entity) || isClaimedByAnother(w, entity, slot)) continue;
        const float d = distance(nearTransform->pos, transform.pos);
        const EntityId id = World::toId(entity);
        if (best == entt::null || d < bestDistance ||
            (d == bestDistance && id < bestId)) {
            best = entity;
            bestId = id;
            bestDistance = d;
        }
    }
    return best;
}

entt::entity bestManualTarget(const World& w, int slot, entt::entity current) {
    const auto* currentTeam = w.registry.try_get<CTeam>(current);
    if (!currentTeam) return entt::null;

    Vec3 focus{};
    if (w.registry.valid(w.ball)) {
        if (const auto* ballTransform = w.registry.try_get<CTransform>(w.ball)) {
            focus = ballTransform->pos;
        }
    }

    struct Candidate {
        entt::entity entity;
        EntityId id;
        float distance;
    };
    std::vector<Candidate> candidates;

    for (auto [entity, transform, team] : w.registry.view<CTransform, CTeam>().each()) {
        if (entity == current) continue;
        if (team.team != currentTeam->team) continue;
        if (!isSwitchable(w, entity) || isClaimedByAnother(w, entity, slot)) continue;
        candidates.push_back(Candidate{entity, World::toId(entity), distance(focus, transform.pos)});
    }
    if (candidates.empty()) return entt::null;

    // Nearest to the ball; entity id breaks ties so the choice is deterministic
    // rather than dependent on iteration order.
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        if (a.distance != b.distance) return a.distance < b.distance;
        return a.id < b.id;
    });
    return candidates.front().entity;
}

}  // namespace

void sysPlayerSwitching(World& w) {
    // --- automatic handover, driven by this tick's events --------------------
    // Reads the dispatched event list rather than subscribing, so the ordering
    // is explicit in the tick and there is no registration to forget. Filtering
    // on the envelope tick matters: the presentation queue can hold several
    // ticks' events when the renderer is behind the simulation.
    for (const EventEnvelope& envelope : w.bus.frameEvents()) {
        if (envelope.tick != w.tick) continue;

        if (const auto* pass = std::get_if<OnPass>(&envelope.payload)) {
            // A pass into space has no receiver to follow.
            if (pass->targetPlayer == kNoEntity) continue;

            const entt::entity passer = World::fromId(pass->passer);
            const entt::entity receiver = World::fromId(pass->targetPlayer);
            const auto* human = w.registry.try_get<CHumanControlled>(passer);

            if (!human) {
                // An AI pass never moves a human's control — with one exception:
                // your own keeper distributing. The keeper is never controllable,
                // so a human who played the ball back to it was stranded on the
                // passer with nothing to do, and the keeper's outlet pass is the
                // moment control should rejoin the game. First eligible slot in
                // order takes it, which in couch play means slot order decides a
                // tie — deterministic, and rare enough not to matter.
                const auto* passerTeam = w.registry.try_get<CTeam>(passer);
                if (!passerTeam || passerTeam->role != Role::Keeper) continue;
                for (int slot = 0; slot < kMaxHumanSlots; ++slot) {
                    const entt::entity current = controlledBy(w, slot);
                    if (!w.registry.valid(current)) continue;
                    const auto* team = w.registry.try_get<CTeam>(current);
                    if (!team || team->team != passerTeam->team) continue;
                    if (w.humanSlots[static_cast<std::size_t>(slot)].mode ==
                        AutoSwitchMode::Off) {
                        continue;
                    }
                    if (!isSwitchable(w, receiver) || isClaimedByAnother(w, receiver, slot)) {
                        continue;
                    }
                    w.humanSlots[static_cast<std::size_t>(slot)].returnTo = kNoEntity;
                    giveControl(w, slot, receiver);
                    break;
                }
                continue;
            }

            const int slot = human->slot;
            if (slot < 0 || slot >= kMaxHumanSlots) continue;
            if (w.humanSlots[static_cast<std::size_t>(slot)].mode == AutoSwitchMode::Off) continue;

            // Never take a character another human is already playing: couch
            // play must not yank someone's player out from under them.
            if (!isSwitchable(w, receiver) || isClaimedByAnother(w, receiver, slot)) {
                // A pass to your own keeper: the receiver can never be yours, but
                // stranding you on the passer leaves you watching. Control moves
                // to the teammate nearest the keeper instead — the player best
                // placed for the ball that is about to come back out.
                const entt::entity fallback = nearestSwitchable(w, slot, receiver);
                if (fallback != entt::null) {
                    w.humanSlots[static_cast<std::size_t>(slot)].returnTo = kNoEntity;
                    giveControl(w, slot, fallback);
                }
                continue;
            }

            // Deliberately not deferred by the passer's committed state — the
            // pass itself put them in Pass/Lob, so deferring would block every
            // auto-switch. They play the release animation out under AI.
            w.humanSlots[static_cast<std::size_t>(slot)].returnTo = pass->passer;
            giveControl(w, slot, receiver);
            continue;
        }

        // Full auto-switch: control follows possession itself, not only passes.
        // Your team winning the ball hands you the winner; losing it moves you
        // to the teammate nearest the new carrier — the defender best placed to
        // chase, and the same choice the manual switch would offer first. The
        // current character is never the answer (nearestSwitchable skips it),
        // which is what makes a tackled carrier feel right: control leaves the
        // body on the floor and joins the player who can still do something.
        if (const auto* change = std::get_if<OnPossessionChange>(&envelope.payload)) {
            const entt::entity carrier = World::fromId(change->newCarrier);
            if (!w.registry.valid(carrier)) continue;   // popped loose: nobody to follow
            const auto* carrierTeam = w.registry.try_get<CTeam>(carrier);
            if (!carrierTeam) continue;

            for (int slot = 0; slot < kMaxHumanSlots; ++slot) {
                HumanSlotState& slotState = w.humanSlots[static_cast<std::size_t>(slot)];
                if (slotState.mode != AutoSwitchMode::Full) continue;

                const entt::entity current = controlledBy(w, slot);
                if (!w.registry.valid(current) || current == carrier) continue;
                const auto* team = w.registry.try_get<CTeam>(current);
                if (!team) continue;

                if (team->team == carrierTeam->team) {
                    if (isSwitchable(w, carrier) && !isClaimedByAnother(w, carrier, slot)) {
                        slotState.returnTo = kNoEntity;
                        giveControl(w, slot, carrier);
                    }
                } else {
                    const entt::entity defender = nearestSwitchable(w, slot, carrier);
                    if (defender != entt::null) {
                        slotState.returnTo = kNoEntity;
                        giveControl(w, slot, defender);
                    }
                }
            }
            continue;
        }

        if (const auto* intercepted = std::get_if<OnPassIntercepted>(&envelope.payload)) {
            // The pass was cut out, so the receiver this slot followed will
            // never get the ball. Hand control back rather than stranding the
            // player on a character with nothing to do.
            for (int slot = 0; slot < kMaxHumanSlots; ++slot) {
                HumanSlotState& slotState = w.humanSlots[static_cast<std::size_t>(slot)];
                if (slotState.returnTo == kNoEntity) continue;
                if (slotState.returnTo != intercepted->passer) continue;

                const entt::entity target = World::fromId(slotState.returnTo);
                slotState.returnTo = kNoEntity;
                if (isSwitchable(w, target) && !isClaimedByAnother(w, target, slot)) {
                    giveControl(w, slot, target);
                }
            }
            continue;
        }

        // A completed pass means the handover stuck; there is nothing to revert.
        if (std::holds_alternative<OnPassComplete>(envelope.payload)) {
            for (auto& slotState : w.humanSlots) slotState.returnTo = kNoEntity;
        }
    }

    // --- the keeper hands control back ---------------------------------------
    // A human may hold the keeper only while the ball is the keeper's business.
    // The moment it is not — the pass out has gone, the ball was smothered away,
    // the interception happened mid-flight — control moves to the field player
    // best placed for the ball, because a human stuck in goal while play runs
    // up the pitch is the strand this feature must not reintroduce.
    for (int slot = 0; slot < kMaxHumanSlots; ++slot) {
        const entt::entity current = controlledBy(w, slot);
        if (!w.registry.valid(current) || !w.registry.all_of<CKeeper>(current)) continue;
        if (isSwitchable(w, current)) continue;   // still holding or expecting

        const entt::entity target = bestManualTarget(w, slot, current);
        if (target != entt::null) giveControl(w, slot, target);
    }

    // --- manual switch --------------------------------------------------------
    // Processed in slot order so two humans pressing switch on the same tick
    // resolve deterministically.
    for (int slot = 0; slot < kMaxHumanSlots; ++slot) {
        const entt::entity current = controlledBy(w, slot);
        if (!w.registry.valid(current)) continue;

        auto* input = w.registry.try_get<CPlayerInput>(current);
        if (!input || !input->buffer.hasBufferedPress(Button::Switch)) continue;

        // The carrier never switches away from themselves. Eaten rather than left
        // buffered: on a pad where pass and switch share a button (the GameCube
        // layout, per the Strikers manual), the press that meant "pass" must not
        // linger and switch the moment the pass leaves.
        if (const auto* ball = w.registry.valid(w.ball) ? w.registry.try_get<CBall>(w.ball)
                                                        : nullptr;
            ball && ball->mode == BallMode::Carried && ball->carrier == World::toId(current)) {
            input->buffer.consume(Button::Switch);
            continue;
        }

        // Unlike auto-switch, manual switching waits for a committed action to
        // finish; the buffered press survives until then.
        if (const auto* state = w.registry.try_get<CCharState>(current)) {
            const bool committed =
                state->state == CharState::Pass || state->state == CharState::Lob ||
                state->state == CharState::Shoot || state->state == CharState::Dodge ||
                state->state == CharState::Trapping;
            if (committed) continue;
        }

        const entt::entity target = bestManualTarget(w, slot, current);
        if (target == entt::null) continue;

        input->buffer.consume(Button::Switch);
        w.humanSlots[static_cast<std::size_t>(slot)].returnTo = kNoEntity;
        giveControl(w, slot, target);
    }
}

void releaseHumanSlot(World& w, int slot) {
    // Idempotent on purpose. The netcode applies this on every tick from the agreed
    // one onward rather than once, so that a rollback across the takeover cannot
    // leave a departed player's character controlled by nobody.
    //
    // The component stays and is only marked: removing it threw away the one record
    // of which character belonged to that slot, so there was nothing to give back
    // when the player reconnected.
    for (auto [entity, human] : w.registry.view<CHumanControlled>().each()) {
        if (human.slot != static_cast<std::int8_t>(slot)) continue;
        human.aiDriven = true;
        break;
    }
}

void resumeHumanSlot(World& w, int slot) {
    for (auto [entity, human] : w.registry.view<CHumanControlled>().each()) {
        if (human.slot != static_cast<std::int8_t>(slot)) continue;
        human.aiDriven = false;
        break;
    }
}

}  // namespace fb
