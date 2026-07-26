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

Controls (placeholder — every connected pad plus the keyboard is auto-assigned to a
player slot; the press-to-join flow lands in Phase 4):

| Action | Keyboard | Gamepad |
|---|---|---|
| Move | WASD | left stick |
| Sprint | shift | RT |
| Pass / Lob | J / K | X / Y |
| Shoot (hold to charge) | space | A |
| Dodge | ctrl | LB |
| Tackle | L | B / circle |
| Slide tackle | sprint + tackle | RB + B |
| Use item *(Phase 6)* | E | d-pad down |
| Switch player | Q | LT |
| Call keeper *(Phase 4)* | R | start |
| Near fence | F1 | — |
| Controls panel | F2 | — |
| Debug overlay | F3 | — |
| Reset ball to centre | F5 | — |
| Restart match | F6 | — |
| Quit | ESC | — |

The controls panel is shown in-game by default (F2 to hide). Actions marked with a
phase are bound but not implemented yet.

**Super Strike.** A captain who charges all the way to full enters a cinematic windup
and a two-click timing meter. Hit both clicks dead centre and the shot is unsavable;
miss them entirely and it fizzles and leaves you flat. The defence is stopping the
charge, not the meter — which is why charging is slow and a tackle on a charging player
always knocks them down.

Both shot buttons charge: hold to build power, release to strike. They differ only in
trajectory — `space` drives the ball along the ground, `I` chips it over the keeper. The
pass buttons (`J`, `K`) never shoot.

**Tuning while it runs.** Edit `tuning/ball.lua` or `tuning/movement.lua` and save; the
values reload live and the overlay's reload counter ticks up. This is the intended way
to work on ball feel — a syntax error keeps the previous values rather than breaking the
session.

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
