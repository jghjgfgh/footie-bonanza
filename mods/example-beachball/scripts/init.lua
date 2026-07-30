-- Beach Day: the example mod, commented far past the point of taste.
--
-- Three things live here, each the smallest honest version of a thing real mods
-- do: an item that throws a projectile, a cosmetic reaction to a match event,
-- and a hazard that waits for an arena to want it. Copy the folder, rename it,
-- and start deleting.
--
-- Two rules keep a mod out of trouble, and both exist because online play
-- re-simulates ticks (the engine calls it rollback):
--
--   1. Anything that affects the match and needs remembering goes in
--      `strikers.state`. That table is snapshotted, rolled back and restored
--      with the rest of the simulation; a Lua local is not, and a local that
--      steers play will eventually disagree with the other machine.
--   2. Randomness comes from `strikers.rng`. It is seeded per mod from the
--      match seed and snapshotted like everything else, so a re-simulated tick
--      draws the same numbers. `math.random` does not exist here for exactly
--      that reason.

-- --- the item ---------------------------------------------------------------
-- What a projectile *does* is registered once, as content, keyed by kind. The
-- engine owns its flight and its collisions; this mod only owns what contact
-- means. `hit` carries pos, vel and owner — everything about this particular
-- throw a handler could want.

strikers.content.register_projectile{
    id = "beachball",

    on_hit_player = function(victim, hit)
        -- A beachball is comedy, not power: the gentlest shove in the game,
        -- pointed the way the ball was already going.
        local length = math.sqrt(hit.vel.x * hit.vel.x + hit.vel.z * hit.vel.z)
        if length < 0.01 then length = 1.0 end
        strikers.player.apply_knockback(victim,
            { x = hit.vel.x / length, y = 0.0, z = hit.vel.z / length }, 0.2)
        strikers.audio.play("sfx/thud")
    end,

    on_hit_ground = function(hit)
        -- It pops. A projectile ends when it touches the ground; if you want
        -- bouncing, that is a feature request for the engine, not a loop here.
        strikers.fx.play("fx/dust", hit.pos)
        strikers.audio.play("sfx/fizzle")
    end,
}

strikers.content.register_item{
    id = "beachball",
    name = "Beachball",

    -- Relative to every other registered item: base items sit at 6-12, so 4 is
    -- "rare enough to be a treat".
    spawn_weight = 4,

    on_use = function(user)
        local info = strikers.player.info(user)
        if not info then return end   -- the user left the match this very tick

        -- Team 0 attacks +x. Lobbed high and slow, because watching it fall is
        -- the whole joke.
        local forward = info.team == 0 and 1.0 or -1.0
        strikers.spawn.projectile{
            kind = "beachball",             -- must be registered above, by this mod
            owner = user,                   -- never hits the thrower's own team
            pos = { x = info.pos.x + forward * 0.9, y = info.pos.y + 1.5, z = info.pos.z },
            vel = { x = forward * 8.0, y = 9.0, z = 0.0 },
            radius = 0.8,                   -- comically large
            gravity = true,
            lifetime_ticks = 300,           -- five seconds, then it despawns itself
        }
    end,

    -- The AI asks how much it wants to use this right now, 0 to 1. A beachball
    -- is never urgent.
    ai_utility = function()
        return 0.25
    end,
}

-- --- the cosmetic reaction --------------------------------------------------
-- Any mod may subscribe to any event in the catalog (the full list is in
-- docs/modding-api.md). Effects and audio are presentation: the simulation
-- never reads them back, so nothing here can desync a match — which is why this
-- is the safest place to start writing.

strikers.state.parties = 0

strikers.events.subscribe("OnGoal", function(e)
    -- e.team is "home" or "away"; e.scorer is a player handle or nil.
    local scorer = e.scorer and strikers.player.info(e.scorer)
    if scorer then
        strikers.fx.play("fx/confetti", scorer.pos)
    end
    strikers.audio.stinger("sfx/party-horn")

    -- Counted in strikers.state, not a local — see rule 1 at the top. A goal
    -- can be rolled back (the other machine knew something ours did not), and
    -- when the tick replays without the goal, this counter must unwind with it.
    strikers.state.parties = strikers.state.parties + 1
end)

-- --- the hazard -------------------------------------------------------------
-- A hazard is just a timer that asks whether the current arena wants it. No
-- shipped arena declares "example-beachball/sunshine", so this never fires in
-- the base game — an arena mod that lists it in its `hazards` table turns it
-- on with no change here. That is the whole coupling: a name.

strikers.timer.every(900, function()
    if not strikers.arena.has_hazard("example-beachball/sunshine") then return end

    -- Fifteen seconds of sunshine: everybody moves a little quicker, nobody is
    -- worse off, the beach remains a nice place.
    for _, handle in ipairs(strikers.match.players()) do
        strikers.player.apply_status(handle, "example-beachball/sunny", {
            ticks = 300,
            speed_scale = 1.1,
        })
    end
    strikers.audio.play("sfx/whistle")
end)

strikers.content.register_status{
    id = "sunny",
    name = "Sunshine",
}

strikers.log.info("beach day: ready")
