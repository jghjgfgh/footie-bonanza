# Dogfooding audit — the base content against the public API

The vertical slice's Definition of Done requires that all shipped gameplay
content lives in `mods/` against the public modding API, with zero private
hooks, and that this audit exists to say so in writing (IMPLEMENTATION_PLAN.md,
Phase 7). This is that pass: every base-content file read in full, every API
call it makes checked against `docs/modding-api.md`, and the engine checked in
the other direction for special knowledge of any shipped mod.

Audited at commit `5f2287d`, re-run at `89c7117` after the content grew to the
slice's full scope, 2026-07-30. The mechanical halves of this document
are enforced by CI from now on — see "how this stays true" at the bottom — so
the date above is when the *judgment* half was last done, not the facts.

## The verdict

Zero private hooks. Five mods, twenty-six distinct API surfaces, all documented
in `docs/modding-api.md`, none of them reaching anything a third-party mod could
not reach. The engine's only mentions of shipped mod ids are two comments using
them as examples. Every base manifest carries priority `-100`, so a user mod
registering the same ids overrides the base game by default — which is the
posture the design asked for: the base game is a mod with no privileges, not a
mod with quiet ones. The example mod sits at the default priority, exactly as a
copy of it would.

## The pass, mod by mod

**base-items** (six items) — the bomb and boots from Phase 6, plus the Stasis
Orb (a projectile whose hit is a status), the Banana Trap (no entity at all — a
trap is two numbers and a team in `strikers.state`, checked by a timer), the
Shockwave (the mod computes only directions; how far a body flies for a given
strength is the engine's) and Keeper's Wall (finds the keeper by query and role,
never by assumption). The `ai_utility` hook is the direction worth noticing
throughout: the engine asks the mod how much the AI wants an item, rather than
the mod steering the AI. Nothing here touches the simulation except through
calls a stranger's mod could make.

**base-hazards** (four hazards) — the electric fence keeps the cleanest split in
the content: the engine owns the slam, the mod owns the electricity. The
trapdoors, the lightning and the debris are all the same three-part shape — a
timer, an `arena.has_hazard` gate, and effects applied through the same calls a
player-facing item uses. The lightning and debris draw their targets from the
mod rng, which the engine snapshots precisely so that a rolled-back bolt lands
on the same head twice; nothing in the mod knows rollback exists.

**base-arenas** (32 lines) — two `register_arena` calls. An arena is geometry
plus the hazards it *declares*, not defines: the same shock is installed and
silent in the Training Yard and live in the Thunder Dome, with no code changing
hands between the two mods beyond the hazard's name.

**base-roster** (76 lines) — ten characters and three squads through
`register_character` and `register_team_preset`. The proof piece is the Robo
Squad, the homage to the original's Super Team: four identical captains and a
robot keeper, needing nothing from the engine the other squads do not, because
captaincy is a property of the character rather than the squad slot. The plan
called that squad out as the test of whether the roster API was real; it is five
ordinary registrations.

**example-beachball** — the copy-me template the tutorial walks through:
an item, a projectile, a cosmetic goal reaction, and a hazard that waits for an
arena to declare it. Deliberately gentle (the beachball is comedy, not power)
because it ships enabled — the polish gate runs the determinism suite with it
loaded, so the example is held to everything the base content is.

## Temptations, and what the API grew instead

The audit's second job is the log of moments where content wanted more than the
API had, and what was decided (DESIGN.md §6.8). As built:

- **The lightning storm wanted random numbers.** `strikers.rng` existed but was
  host-side state outside the snapshot — safe only because nothing had ever
  drawn from it. Rather than have the first random hazard ship the first
  engine-manufactured desync, the stream moved into the mod-state blob beside
  the timer schedule. The mod's code is one plain `rng.range` call.
- **The plan's HUD widget has no API.** The example mod was specified with one;
  no `strikers.hud` surface exists, and faking it through the debug overlay
  would have been a private hook wearing a hat. Deferred, and logged here so the
  eventual API is designed rather than leaked.
- **The bomb wanted to remember which way it was thrown.** It originally carried
  its hit callbacks per spawn, in a closure capturing the throw direction —
  host-side state the engine cannot snapshot, which survived neither rollback
  nor rejoin. The API grew `register_projectile` (behaviour as content, keyed by
  kind) and a `hit` argument carrying position, velocity and owner — everything
  the closure used to capture now arrives with the event. The mod got simpler
  and both time-travel cases got correct.
- **The electricity wanted a fence hook.** It got an event subscription and
  `arena.has_hazard` instead: the general mechanism (any mod may react to any
  catalogued event, any arena may declare any hazard) rather than a special one.
- **The Super Team wanted engine support.** It got a data model instead:
  captaincy on the character. The squad that motivated the request ships as
  plain registrations.
- **Items wanted to influence the AI.** The hook points the safe way:
  `ai_utility` is the engine asking the mod for an opinion it is free to ignore,
  not the mod writing to the AI.

## Known gaps — scope, not hooks

The content now meets the slice's stated scope: six items, four hazards, the
example mod and its tutorial. The one remaining specified-but-absent piece is
the HUD widget, deferred for want of an API (see the log above).

## How this stays true

- The `mod_purity` CTest fails the build if any shipped script reaches for
  `require`, `dofile`, `loadfile`, `loadstring`, or the `io`/`os`/`package`/
  `debug` tables — the same escapes the VM strips at runtime, refused at CI time
  where the failure belongs.
- The chaos-rollback and rejoin suites run the real mod set under rollback, so
  "works as content" is exercised, not assumed.
- The online parity handshake hashes every mod's scripts as run, so a base mod
  that drifted from its published form cannot quietly play online against one
  that did not.

What CI cannot enforce is the judgment half — whether a future API addition is a
general mechanism or a private hook wearing one's clothes. That is what this
document is for: re-run the pass when base content grows, and log the
temptation.
