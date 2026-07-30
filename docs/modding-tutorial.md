# Your first mod, in under half an hour

By the end of this page you will have an item of your own spawning in a real
match. Everything the base game does — every item, hazard, arena and character —
goes through the same API you are about to use, at the same privilege level: if
you find something the base content can do and you cannot, that is a bug in the
game, not a limit of modding.

The finished shape of everything below already exists in
`mods/example-beachball/`, commented far past the point of taste. Copy it and
start deleting, or build from nothing with this page. The full API reference is
`docs/modding-api.md`.

## Minutes 0–5: a folder that loads

A mod is a folder in `mods/` whose name is its id. Make one:

```
mods/
  hot-potato/
    mod.lua
    scripts/
      init.lua
```

`mod.lua` is the manifest:

```lua
return {
    id          = "hot-potato",     -- must match the folder name
    name        = "Hot Potato",
    version     = "0.1.0",
    api_version = 1,
    author      = "you",
    entry       = "scripts/init.lua",
}
```

`scripts/init.lua`, for now:

```lua
strikers.log.info("hot potato: alive")
```

Start the game. The log says your mod loaded. From here on, **leave the game
running**: mods hot-reload when their scripts change on disk, so the loop is
edit, save, look — no restart. A mod that errors on reload says so in the log
and sits out; fix the script and save again.

## Minutes 5–15: an item that does something

Replace `init.lua`:

```lua
strikers.content.register_status{
    id = "scalded",          -- becomes "hot-potato/scalded"
    name = "Scalded",
}

strikers.content.register_item{
    id = "potato",           -- becomes "hot-potato/potato"
    name = "Hot Potato",
    spawn_weight = 10,       -- base items sit at 6-12

    on_use = function(user)
        -- Scald yourself, briefly and hilariously.
        strikers.player.apply_status(user, "hot-potato/scalded", {
            ticks = 120,             -- two seconds, at 60 ticks a second
            speed_scale = 1.5,       -- panic is fast
        })
        strikers.audio.play("sfx/fizzle")
    end,

    ai_utility = function()
        return 0.3               -- how much the AI wants this, 0 to 1
    end,
}
```

Save. Play a match (the practice difficulty is good for this — nobody will
tackle you while you experiment). Items are funded by knocking opponents down
off the ball, so pick a fight and a pickup will appear; walk over it and press
use. You have shipped gameplay.

## Minutes 15–25: a projectile

What a projectile does is registered once, as content; each throw then names the
kind. Add:

```lua
strikers.content.register_projectile{
    id = "potato-shot",

    on_hit_player = function(victim, hit)
        -- `hit` carries pos, vel and owner — everything about this particular
        -- throw. Direction from the velocity, so every potato knows its way.
        strikers.player.stun(victim, "soft", 40)
        strikers.audio.play("sfx/thud")
    end,

    on_hit_ground = function(hit)
        strikers.fx.play("fx/dust", hit.pos)
    end,
}
```

and change `on_use` to throw it:

```lua
    on_use = function(user)
        local info = strikers.player.info(user)
        if not info then return end
        local forward = info.team == 0 and 1.0 or -1.0   -- team 0 attacks +x
        strikers.spawn.projectile{
            kind = "potato-shot",
            owner = user,            -- never hits the thrower's own team
            pos = { x = info.pos.x + forward * 0.9, y = info.pos.y + 1.0, z = info.pos.z },
            vel = { x = forward * 18.0, y = 6.0, z = 0.0 },
            radius = 0.45,
            gravity = true,
            lifetime_ticks = 240,
        }
    end,
```

The engine owns the flight and the collision — those decide matches. Your mod
owns what contact means.

## Minutes 25–30: react to the match

Any mod can subscribe to any event in the catalog (the list is in the API
reference):

```lua
strikers.events.subscribe("OnGoal", function(e)
    strikers.audio.stinger("sfx/party-horn")
    strikers.state.goals_seen = (strikers.state.goals_seen or 0) + 1
end)
```

Done. That is a custom item, a projectile and a match reaction, and nothing you
wrote could crash the game: a mod that errors loses its callback and takes a
strike, a mod that loops is suspended, and the match plays on either way.

## The three rules that keep you honest online

The game re-simulates ticks during online play (rollback), and two machines run
your mod side by side. Three rules make that invisible to you:

1. **Match-affecting memory lives in `strikers.state`.** That table is
   snapshotted and rolled back with the simulation. A Lua local survives a
   rollback that should have undone it, and the two machines quietly stop
   agreeing. Cosmetics (fx, audio) are exempt — the simulation never reads them.
2. **Randomness comes from `strikers.rng`.** Seeded per mod from the match
   seed, snapshotted like everything else, so a re-simulated tick draws the
   same numbers. `math.random` does not exist here.
3. **Time is `strikers.time.tick()`.** There is no wall clock in the sandbox;
   `os.clock` is shimmed to simulation time so you cannot observe one by
   accident.

Follow those and online play needs nothing from you at all: both machines hash
your scripts during the handshake, the lobby shows your mod on both cards, and
a version mismatch is refused by name — "hot-potato is 0.1.0 on the host and
0.2.0 on the joiner" — before it can become a desync.

## Where to go from here

- `docs/modding-api.md` — every function, every event payload, the sandbox
  rules and the budgets.
- `mods/example-beachball/` — this tutorial's ideas as a living, over-commented
  mod, including the hazard pattern: a timer gated on
  `strikers.arena.has_hazard`, switched on by any arena that declares your
  hazard's name.
- `mods/base-*/` — the whole base game, written against the same API, at the
  same privilege. Read it the way you would read anybody's mod.
