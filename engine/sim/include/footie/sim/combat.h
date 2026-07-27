#pragma once

// Shared contact effects (DESIGN.md 4.3).
//
// Exposed so that anything which can hurt a player — a tackle, a keeper
// smothering an attacker, and later hazards and items — applies stuns, knockback
// and hitstop through one implementation. Reimplementing "knock this player
// down" per caller is how two sources end up disagreeing about what a knockdown
// means.

#include <entt/entt.hpp>

#include "footie/core/event_catalog.h"
#include "footie/core/math.h"
#include "footie/core/time.h"

namespace fb {

class World;

// Freezes an entity for `ticks`. The longest pending freeze wins, so two hits
// landing together never shorten it.
void applyHitstop(World& w, entt::entity e, TickCount ticks);

// Puts an entity into the character state matching the stun kind and cancels any
// charge in progress.
void applyStun(World& w, entt::entity victim, StunKind kind, TickCount ticks);

// Explicit displacement curve rather than an impulse: characters are kinematic,
// so knockback runs through the controller and collides with the fence like any
// other motion, which is what makes fence slams detectable.
void applyKnockback(World& w, entt::entity victim, Vec3 direction, float speed, bool hard);

// Knocks the ball out of whoever is carrying it, with no tackler involved — an
// item, a hazard, or a mod calling ball.force_loose. Shares the pop-loose path
// with tackling so "the ball came loose" means one thing however it happened.
bool forceBallLoose(World& w);

}  // namespace fb
