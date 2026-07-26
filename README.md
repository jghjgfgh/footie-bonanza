# Footie Bonanza

A 3D arcade soccer game in the style of Super Mario Strikers: 5v5 arena soccer with
tackling, powerups, charged super shots, arena hazards, and heavy game-feel — built
around a Lua modding framework that the base game's own content is implemented on.

- [`docs/DESIGN.md`](docs/DESIGN.md) — technical design
- [`docs/IMPLEMENTATION_PLAN.md`](docs/IMPLEMENTATION_PLAN.md) — phased plan

**Current status: Phase 1 (skeleton).** Fixed-timestep loop, event bus, ECS scaffolding,
flat arena, interpolated debug entities, determinism harness. No ball or gameplay yet —
that is Phase 2, which is the project's go/no-go milestone.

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

Controls (Phase 1 placeholder — every connected pad plus the keyboard is auto-assigned
to a player slot; the press-to-join flow lands in Phase 4): WASD/left stick to move,
shift/RT to sprint, escape to quit.

## Tests

```sh
ctest --test-dir build/default --output-on-failure
```

Two suites, reported separately on purpose:

- **`unit`** — logic tests over core and sim.
- **`determinism`** — the replay-hash suite. A failure here means every recorded replay
  is invalid and, from Phase 8, that netplay would desync. It is never the assertion
  that should be relaxed.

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
