# Modding API v1

Footie Bonanza's own content is written against this API. If something the base
game does cannot be done through it, that is a bug in the API, not a reason for a
private hook — see `mods/base-items` and `mods/base-hazards`, which are ordinary
mods with no special access.

This document describes what is implemented today. The full intended surface is in
[DESIGN.md §6](DESIGN.md); anything listed there and not here is not built yet.

## A mod

```
mods/
  my-mod/            <- folder name is the mod id: lowercase, digits, dashes
    mod.lua          <- manifest (required)
    scripts/
      init.lua       <- entry point (required)
```

```lua
-- mod.lua
return {
  id          = "my-mod",      -- must match the folder name
  name        = "My Mod",
  version     = "1.0.0",
  api_version = 1,             -- refused if it does not match this build
  entry       = "scripts/init.lua",
  dependencies = { { id = "base-items", version = ">=1.0.0" } },
  load_after  = { "some-other-mod" },   -- soft: no error if absent
  priority    = 0,             -- higher sorts earlier among ties
}
```

The manifest is evaluated with **no libraries at all** — it must be pure data,
because the load order it feeds into has to be decided before any mod code runs.

**Load order** is a topological sort over `dependencies` ∪ `load_after`, ties broken
by `priority` (descending) then id (ascending). It is a total order and never
depends on filesystem enumeration, because it also decides event-handler order.
A missing dependency or a dependency cycle drops the mods involved and loads
everything else.

First-party mods use `priority = -100`, so a user mod overrides them by default.

## What a mod may use

Standard Lua, minus everything that could reach outside the sandbox:

| Available | Removed |
|---|---|
| `table`, `string`, `math`, `utf8`, `coroutine` | `io`, `debug`, `package`, `require`, `dofile`, `loadfile`, `load`, `print` |
| `pairs`, `ipairs`, `next`, `select`, `type`, `tostring`, `tonumber`, `pcall`, `xpcall`, `error`, `assert`, `setmetatable` | `string.dump`, `math.random`, `math.randomseed` |
| `os.clock` — returns **simulation** time, not wall time | the rest of `os` |
| `collectgarbage` — accepted but a no-op; the host controls GC | |

`math.random` is gone because a second unsynchronised source of randomness inside a
deterministic tick is a desync. Use `strikers.rng`.

## The API

### Identity and logging

```lua
strikers.mod.id()            --> "my-mod"
strikers.mod.version()       --> "1.0.0"
strikers.mod.api_version()   --> 1

strikers.log.info(msg)       -- prefixed with the mod id
strikers.log.warn(msg)
strikers.log.error(msg)
```

### Events

```lua
local id = strikers.events.subscribe("OnGoal", function(e)
  -- e mirrors the catalog payload with engine enums as strings and entity
  -- references as handles: e.team == "home", e.scorer == <handle> or nil
end)
strikers.events.unsubscribe(id)
```

Subscribing to an event that does not exist raises immediately rather than never
firing. Handlers run in load order, then in registration order within a mod.

Every event in the catalog is available; `footie-headless --list-events` prints
the current list.

### Reading the world

```lua
strikers.match.state()    --> { phase, period, clock_ticks, score = {h, a}, live }
strikers.match.players(team)  --> array of handles, sorted; team = 0 | 1 | nil

strikers.player.info(h)   --> { pos, vel, team, role, state, stunned, has_iframes,
                          --    is_captain, is_keeper, held_item, carrying }
strikers.player.stats(h)  --> { speed, power, defense }
strikers.ball.state()     --> { mode, pos, carrier, last_touch_team, perfect }
strikers.query.players_in_radius(pos, r)  --> array, nearest first
strikers.arena.info()     --> { id, half_extents, goal_half_width, goal_height, hazards }
strikers.arena.has_hazard("base-hazards/shocked")  --> bool
strikers.tuning.get("combat.knockdown_ticks")  --> number or nil
```

Handles are opaque integers packing an index and a generation. A handle to a
player who no longer exists **raises an error in the calling mod** rather than
silently resolving to whoever reused the slot.

Arrays are arrays, and they are sorted. Anything order-dependent that came back as
a hash map would desync.

### Changing the world

```lua
strikers.player.stun(h, "soft" | "knockdown" | "fence_slam", ticks)
strikers.player.apply_knockback(h, direction_vec3, strength)   -- strength 0..1
strikers.player.apply_status(h, "my-mod/slowed", {
    ticks = 120, speed_scale = 0.7, save_chance_scale = 1.0, prevents_action = false })
strikers.player.clear_status(h, id)
strikers.player.has_status(h, id)  --> bool
strikers.ball.force_loose()        --> knocks the ball out of any carry
```

`strength` is 0..1 across the engine's own soft-to-hard knockback range rather than
a raw speed, so a mod cannot invent a hit bigger than the game has a reaction for.
Everything routes through the same helpers a tackle uses.

A player has **four status slots**. Re-applying a status refreshes it instead of
stacking a second copy.

### Spawning

```lua
local h = strikers.spawn.item_pickup("my-mod/bomb", pos)

strikers.spawn.projectile{
    kind = "bomb",           -- a projectile this mod registered (see Content)
    owner = user_handle,     -- never hits its own thrower's team
    pos = ..., vel = ..., radius = 0.45, gravity = true, lifetime_ticks = 240,
}

strikers.entity.despawn(h)   -- only entities this mod spawned
```

What a projectile *does* is registered once, as content, not passed per spawn:

```lua
strikers.content.register_projectile{
    id = "bomb",             -- becomes "my-mod/bomb"
    on_hit_player = function(victim, hit) ... end,
    on_hit_ground = function(hit) ... end,
}
```

`hit` carries `pos`, `vel` and `owner` — everything a per-spawn closure used to
capture. It has to be this way round: callbacks in a closure were host state the
engine could not snapshot, so a rollback re-simulating a hit, or a peer rejoining
with a bomb mid-air, found a projectile with no meaning attached. A registered
kind is content, re-created whenever the mod loads, so both cases work without
the mod doing anything.

The simulation owns projectile motion and collision, because those decide matches;
the mod owns what contact *means*. Everything a mod spawns is tagged with its id
and removed when the mod is unloaded or reloaded — including a bomb still in the
air.

### Content

```lua
strikers.content.register_item{
    id = "bomb",              -- becomes "my-mod/bomb"
    name = "Cartoon Bomb",
    spawn_weight = 12,        -- relative weight in the item table
    on_use = function(user) ... end,
    ai_utility = function(user, ctx) return 0.8 end,
}
strikers.content.register_status{ id = "shocked", name = "Shocked" }

strikers.content.register_character{
    id = "dash", name = "Dash",
    stats = { speed = 9, power = 3, defense = 3, charge_rate = 5, mass = 3 },
    is_captain = false,   -- captaincy is the character's, not the squad slot's
    can_keep = false,
}

strikers.content.register_arena{
    id = "thunder-dome", name = "Thunder Dome",
    half_extents = { x = 19.0, y = 4.0, z = 12.0 },
    goal_half_width = 3.8, goal_height = 3.0, fence_restitution = 0.75,
    -- Named, not defined: what a hazard does belongs to the mod that registered
    -- it, and an arena only says which ones it wants.
    hazards = { "base-hazards/shocked" },
}

strikers.content.register_team_preset{
    id = "reds", name = "The Reds",
    -- keeper first, then the field: two defenders, a midfielder, a striker.
    -- Bare names resolve inside your own mod.
    characters = { "mitts", "tank", "moss", "pip", "ravi" },
}
strikers.content.disable("base-items/bomb")
```

`ai_utility` is consulted every time an AI is holding your item and deciding whether
to use it: return 0..1, where anything above 0.5 means "now". `ctx` currently carries
`enemy_carrier_dist` — the distance to the nearest opposing ball carrier, or 1000 when
nobody on the other team has it. An item without the hook still gets used, just on the
engine's cruder guess.

Item *cadence* — when and where pickups appear — stays with the engine, drawing
from the per-team award pool that off-ball tackles fill. Mods decide what is in the
table and what an item does, not how often the match hands them out.

### Timers and randomness

```lua
strikers.timer.after(ticks, fn)   --> id     -- fires one interval later
strikers.timer.every(ticks, fn)   --> id
strikers.timer.cancel(id)

strikers.rng.random()             -- [0, 1)
strikers.rng.range(lo, hi)        -- integer, inclusive

strikers.time.tick()              -- current simulation tick
strikers.time.seconds()
```

Timers are tick-based, never wall-clock. Each mod's RNG is a substream seeded from
the match seed and the mod id, so installing an unrelated mod cannot shift the
numbers yours draws — a replay reproduces regardless of what else is installed.

### `strikers.state` — the one place match-affecting state may live

```lua
strikers.state.charges = (strikers.state.charges or 0) + 1
strikers.state.targets = { "a", "b" }        -- plain data only
strikers.state.callback = function() end     -- error: not plain data
```

This store is owned by the host. It holds numbers, strings, booleans and tables of
those, up to 64 KB, and rejects anything else **at the write**.

That restriction is the rollback contract (DESIGN.md §6.10). Online play
re-simulates ticks, and a sim-side callback must be a deterministic function of its
event payload, API queries, `strikers.state` and `strikers.rng`. State kept in Lua
locals or upvalues is not snapshotted, so it survives a rollback when it should
not — which desyncs your mod specifically, and is the hardest class of bug to find.
Following the rule also gets you hot-reload survival for free.

Locals are fine for presentation-side callbacks and for caches recomputed inside a
single callback.

### Effects

```lua
strikers.fx.play(path, pos)
strikers.audio.play(path)
```

```lua
strikers.audio.play(path, { volume = 1.0, pitch = 1.0 })
strikers.audio.stinger(path)
```

Fire-and-forget command emitters. The simulation never reads their results, so
calling them cannot change a match: the call queues a command during the tick and
the app drains it after, which is also what will let rollback dedupe them.

Audio plays for real. There are no assets yet, so a path is matched onto the
built-in placeholder bank by substring — `sfx/boom` bangs, `sfx/zap` cracks,
anything unrecognised makes a neutral blip so a typo is audible rather than silent.
`fx.play` still only queues; the particle system is not built.

## Budgets and what happens when a mod misbehaves

| | Limit | Consequence |
|---|---|---|
| Memory | 64 MB per mod | allocation fails as an ordinary Lua error |
| Instructions | 200k per mod per tick | suspended for 60 ticks, one strike |
| Errors | — | that callback is cancelled, one strike |
| Strikes | 3 within 10 seconds | disabled until re-enabled |

Every callback runs under `pcall` with a traceback. One mod's error never reaches
another mod or the engine, and a mod stuck in an infinite loop is suspended while
the match carries on at 60 Hz.

## Hot reload

Editing a script reloads that mod in place while the match runs: the VM is
destroyed, its entities despawned, its subscriptions, timers and content
registrations dropped, and the entry point re-run. Anything in Lua locals is gone;
put what needs to survive in `strikers.state`.

## Not implemented yet

`strikers.hud`, `strikers.ipc`, `spawn.zone`, `register_hazard` as its own registration (hazards are currently a mod reacting to
events, gated on `arena.has_hazard`), asset loading and virtual paths. See DESIGN.md §6 for the intended shape of each.
