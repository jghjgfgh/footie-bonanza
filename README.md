# Footie Bonanza

A 3D arcade soccer game in the style of Super Mario Strikers: 5v5 arena soccer with
tackling, powerups, charged super shots, arena hazards, and heavy game-feel — built
around a Lua modding framework that the base game's own content is implemented on.

- [`docs/DESIGN.md`](docs/DESIGN.md) — technical design
- [`docs/IMPLEMENTATION_PLAN.md`](docs/IMPLEMENTATION_PLAN.md) — phased plan

**Current status: Phase 4 (full match).** On top of the Phase 1
skeleton: Jolt physics, a kinematic character controller, the hybrid ball model
(free/carried/pass-in-flight/shot-in-flight with analytic trajectories), charge shots,
one-timers and Perfect Passes, tackling with knockback and fence slams, goals and the
rules state machine, a goalkeeper with a save-probability model, and 5v5 with role-based
utility AI. Lua-backed tuning hot-reloads while the game runs, and simulation
snapshot/restore is in place as the Phase 8 rollback prerequisite.

Phase 2's go/no-go milestone passed: the ball feels right. Next up is Phase 5 (juice:
camera, hitstop, slow-mo, animation, audio) and the ozz spike still outstanding from
Phase 1.

## Building

Requires a C++20 compiler and CMake 3.25+.

```sh
cmake --preset default        # client + headless + tests
cmake --build build/default
```

Dependencies come from **vcpkg** when its toolchain is supplied (set `VCPKG_ROOT`, or
pass `-DCMAKE_TOOLCHAIN_FILE`). Without vcpkg the build fetches the same pinned versions
directly over HTTPS, which is enough for the headless simulation and the test suite.

### Presets

| Preset | What it builds |
|---|---|
| `default` | Everything: client, headless runner, tests |
| `headless` | Simulation only — no raylib, no GL stack needed |
| `debug` | Debug build |
| `ci` | Warnings as errors |
| `msvc` | Visual Studio 2022 |

On Linux the client needs X11/GL development packages:

```sh
sudo apt-get install libgl1-mesa-dev libx11-dev libxrandr-dev \
                     libxinerama-dev libxcursor-dev libxi-dev libasound2-dev
```

## Running

```sh
./build/default/game/footie                          # the client
./build/default/headless/footie-headless --ticks 600 # simulation, no window
./build/default/headless/footie-headless --list-events
```

**Getting into a match.** The game opens on a setup screen: press your confirm button
(Enter, or A on a pad) to claim a slot, left/right to switch team, and START or F1 to
kick off. Up to four players, any team split, and starting with nobody joined plays an
AI-vs-AI match. Backspace or B leaves a slot; Escape quits.

Controls:

| Action | Keyboard | Gamepad |
|---|---|---|
| Move | WASD | left stick |
| Sprint | shift | RB |
| Pass / Lob | J / K | X / Y |
| Shoot (hold to charge) | space | A |
| Dodge | ctrl | LB |
| Heavy tackle | L | B / circle |
| Slide tackle | O | d-pad up |
| Use item | E | d-pad down |
| Switch player | Q | LT |
| Call keeper *(Phase 4)* | R | start |
| Near fence | F1 | — |
| Controls panel | F2 | — |
| Debug overlay | F3 | — |
| Reset ball to centre | F5 | — |
| Restart match | F6 | — |
| Cycle AI difficulty | F7 | — |
| Slow the game down | F8 | — |
| Pause menu | ESC | Start |

Every one of those is rebindable: **Esc** (or Start) opens the pause menu, and Controls
lists each action for keyboard and pad. Bindings and sound settings are written to
`footie-settings.cfg` in the working directory when you resume — plain text, so a binding
you have made unreachable can be fixed in an editor.

The menu is drivable entirely from a pad, which is why it is hand-rolled rather than
raygui: none of the obvious libraries model a focus cursor, so gamepad navigation is
hand-written under any of them, and raygui reads the mouse directly.

The controls panel is also shown in-game by default (F2 to hide). Actions marked with a
phase are bound but not implemented yet.

**Characters** are a skinned model (`assets/characters/test_human.glb`), tinted red or
blue per team. The rig carries no animation clips, so poses are generated: legs and arms
swing from how far the character actually moved, which keeps feet planted at the speed
they are travelling, and the character's state puts a body on the floor when it is
knocked down, extends a leg into a slide, leans back to charge, swings through a kick and
throws its arms up to celebrate. Poses blend over about an eighth of a second, so falling
over looks like falling over rather than teleporting. Delete the asset and the game draws the capsules it always
did. Skeleton conversion is `gltf2ozz --file=test_human.glb`, run by hand — see
`tools/spikes/ozz_raylib/README.md`.

**Feel** — shake, flashes, slow-motion depths, particle counts — lives in
`tuning/juice.lua` and hot-reloads like every other table. Tackles kick up dust,
fence slams throw sparks back off the wall they hit, and a goal rains confetti in
both team colours. Particles are pooled and presentation-only: two machines watching
the same match are allowed to see different sparks.

**Sound.** There are no audio assets yet, so the bank is synthesised at startup —
shaped tones and noise bursts, obvious placeholders, but real audio at the right
moment, which is what tells you whether a hit landed. A machine with no audio device
runs silent and plays identically. Mods call `strikers.audio.play("sfx/boom")` and
the path is mapped onto the bank until the asset pipeline exists.

**Items.** Tackling someone who is not carrying awards the *other* team an item, which
appears as a floating cube in their half a few seconds later. Run into it to pick it up
(one slot, no inventory), and press `E` to use it. What items exist and what they do is
`mods/base-items`, not the engine — the engine only owns when and where pickups appear.
The AI collects and uses them too, weighted by each item's own `ai_utility` hook.

**Two challenges.** They are different moves, not degrees of the same one, and which
one you get is the button you press — not your stats and not whether you were sprinting.

- **Heavy (L)** always knocks the victim down, for about two seconds, and the ball
  spills loose into a scramble. It launches you forward first, roughly half a dodge, and
  then plants for the swing. Short reach and a long recovery: this is the committed read,
  and the answer to a captain charging a Super Strike.
- **Slide (O)** takes the ball cleanly off the carrier and only staggers them. It reaches
  further and closes faster, and a miss leaves you on the floor while play carries on.

Either one against a player who is *not* carrying still hands the opposing team an item.

**Sprinting.** Sprinting is also how you win the ball back without committing to a
tackle: run into an opponent who is carrying at full pace and the ball comes loose to
you. It is weaker than a tackle by design — nobody goes down, and there is a short
cooldown before the ball can be captured again — but it costs nothing and cannot whiff.
Carriers can sprint too; they are simply slower than the player chasing them.

**Practising timing.** F8 cycles a held slow-motion — 100%, 50%, 25%, 10%, 5% — applied
to how fast real time feeds the simulation, so the world crawls while the game keeps
rendering at full frame rate. At 10% a Super Strike meter is something you can rehearse
rather than guess at. It stacks with the automatic slow-mo dips, and it cannot affect the
simulation: the tick sequence is identical either way.

**Difficulty.** The levels live in `tuning/difficulty.lua`, easiest first, and F7 cycles
them live; the overlay shows the active level and how many there are (`hard (4/4)`). If it
says *no levels loaded* instead, the tuning directory being used does not contain
`difficulty.lua` — the startup log line `tuning: loaded N file(s) from <path>` says which
directory that is. The client looks for it in the path baked in at configure time, then
`./tuning`, then beside the executable and up to three directories above it, so a build
configured from a directory that has since moved still finds the tables. Difficulty only changes decision quality — how eagerly the AI commits, how
noisy its scoring is, how well it aims, how quickly it reacts. It never changes the rules
and never gives the AI something a player cannot do. The lowest level, `practice`, does
not chase, tackle, sprint-steal, or smother in goal, which is what makes rare mechanics
like Super Strikes possible to rehearse.

**Captains** wear a spinning gold crown and a gold seam on the body. The team-coloured
ring and pip under your feet is a different thing: that marks whoever you are currently
controlling, which moves around as auto-switch follows the ball.

**Super Strike.** A captain who charges all the way to full enters a cinematic windup
and a two-click timing meter. **Aim for the gold** — the narrow band in the middle,
outlined and pulsing so it is unmistakable. Each click lights up the band it landed in,
leaves a mark where it landed, and names its grade; when both are in, the bar holds long
enough to show what they added up to and what that leaves the keeper.

Both clicks perfect is unsavable. Anything less leaves the keeper a chance that shrinks
the closer you got — on *both* clicks, so one sloppy half spoils a perfect one. Miss the
meter entirely and the keeper catches it every time, the shot fizzles, and you are left
flat on the floor for it.

The defence is stopping the charge, not the meter — which is why charging is slow and a
tackle on a charging player always knocks them down.

Both shot buttons charge: hold to build power, release to strike. They differ only in
trajectory — `space` drives the ball along the ground, `I` chips it over the keeper. The
pass buttons (`J`, `K`) never shoot.

**Tuning while it runs.** Edit `tuning/ball.lua` or `tuning/movement.lua` and save; the
values reload live and the overlay's reload counter ticks up. This is the intended way
to work on ball feel — a syntax error keeps the previous values rather than breaking the
session.

## Mods

The base game's items and its electric fence are mods, in `mods/`, written against
the same API anyone else gets — no private hooks. Delete `mods/base-hazards` and
fence slams stop sparking while everything else plays identically.

```
mods/
  base-items/      bomb, speed boots
  base-hazards/    the electrified fence
  base-roster/     ten characters and three squads, including the robot team
  base-arenas/     the training yard and the thunder dome
```

Characters carry stats on a 0–10 designer scale and their own captaincy, which is
what makes the all-captain robot squad work with no engine support: it is five
characters that all have `is_captain`. An arena is geometry plus the hazards it
*declares* — the same electric fence is installed in both arenas and only fires in
the Thunder Dome. Squads and arena are picked on the setup screen.

Editing a mod script while the game runs reloads it in place, the same loop as
tuning. [docs/modding-api.md](docs/modding-api.md) is the API reference; DESIGN.md
§6 has the design behind it.

## Tests

```sh
ctest --test-dir build/default --output-on-failure
```

Two suites, reported separately on purpose:

- **`unit`** — logic tests over core and sim.
- **`determinism`** — the replay-hash and save/restore suites. A failure here means every
  recorded replay is invalid and, from Phase 8, that netplay would desync. It is never
  the assertion that should be relaxed.

## Layout

```
engine/core     timing, math, RNG, hashing, event bus, snapshot types  (no raylib/Jolt/Lua)
engine/sim      ECS, systems, the fixed tick order                     (never links raylib)
engine/render   raylib presentation, camera, input devices
game            the client executable
headless        simulation runner — also the layering guard in CI
tests           unit + determinism suites
docs            design and plan
```

The rule that keeps the architecture honest: **`engine/sim` must never depend on the
presentation layer.** The headless target exists so a violation breaks the build rather
than being noticed in review.
