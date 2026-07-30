-- Electric fence. The engine's fence slam already stuns and knocks down; this adds
-- the shock on top, which is exactly the split the design asked for: base slam is
-- engine, the electricity is content.

strikers.content.register_status{
    id = "shocked",
    name = "Shocked",
}

local SHOCK_TICKS = 90

strikers.events.subscribe("OnFenceSlam", function(e)
    if not e.victim then return end

    -- Only in an arena that asked for it. The engine owns the slam — being thrown
    -- into the fence hurts everywhere — and the *electricity* is this mod's, which
    -- is the split the design asked for. An arena that never declared the hazard
    -- gets a plain slam and no sparks.
    if not strikers.arena.has_hazard("base-hazards/shocked") then return end

    -- Slowed rather than stunned again: the slam has already put them down, and
    -- stacking another stun on top would be the engine's job, not ours.
    strikers.player.apply_status(e.victim, "base-hazards/shocked", {
        ticks = SHOCK_TICKS,
        speed_scale = 0.7,
    })

    local info = strikers.player.info(e.victim)
    if info then strikers.fx.play("fx/electric", info.pos) end
    strikers.audio.play("sfx/zap")

    strikers.state.shocks = (strikers.state.shocks or 0) + 1
end)

-- --- trapdoors --------------------------------------------------------------
-- Four fixed doors that cycle open on a schedule: a telegraph, a beat to react,
-- then anybody still standing there goes down. The spots are offsets from
-- centre, so any arena that declares the hazard gets doors that fit inside it.

local TRAPDOORS = {
    { x =  6.0, z =  3.5 },
    { x = -6.0, z =  3.5 },
    { x =  6.0, z = -3.5 },
    { x = -6.0, z = -3.5 },
}

strikers.state.next_door = 1

strikers.timer.every(240, function()
    if not strikers.arena.has_hazard("base-hazards/trapdoor") then return end

    local door = TRAPDOORS[strikers.state.next_door]
    strikers.state.next_door = (strikers.state.next_door % #TRAPDOORS) + 1

    local spot = { x = door.x, y = 0.0, z = door.z }
    strikers.fx.play("fx/warning", spot)
    strikers.audio.play("sfx/whistle")

    -- The beat between telegraph and drop is the whole mechanic: a trapdoor with
    -- no warning is a dice roll, and one with too much is scenery.
    strikers.timer.after(35, function()
        strikers.fx.play("fx/explosion", spot)
        for _, handle in ipairs(strikers.query.players_in_radius(spot, 1.5)) do
            strikers.player.stun(handle, "knockdown", 100)
        end
        strikers.audio.play("sfx/thud")
    end)
end)

-- --- lightning storm --------------------------------------------------------
-- Every nine seconds or so, a bolt aims at where somebody is standing. Aiming at
-- a player rather than a random patch of grass keeps every strike relevant, and
-- the victim is drawn from the mod's own rng — which the engine snapshots, so a
-- rolled-back strike lands on the same head twice.

strikers.timer.every(540, function()
    if not strikers.arena.has_hazard("base-hazards/lightning") then return end

    local everyone = strikers.match.players()
    if #everyone == 0 then return end
    local target = strikers.player.info(everyone[strikers.rng.range(1, #everyone)])
    if not target then return end

    -- The strike hits where they *were*: the telegraph is the chance to not be
    -- there when it lands.
    local spot = { x = target.pos.x, y = 0.0, z = target.pos.z }
    strikers.fx.play("fx/warning", spot)

    strikers.timer.after(45, function()
        strikers.fx.play("fx/electric", spot)
        strikers.audio.play("sfx/zap")
        for _, handle in ipairs(strikers.query.players_in_radius(spot, 2.2)) do
            strikers.player.apply_status(handle, "base-hazards/shocked", {
                ticks = SHOCK_TICKS,
                speed_scale = 0.7,
            })
            strikers.player.stun(handle, "soft", 50)
        end
    end)
end)

-- --- debris -----------------------------------------------------------------
-- Something heavy falls from above every seven seconds. The falling is the
-- engine's projectile physics; this mod only decides where and what landing
-- means. Aimed near a random player with a little scatter, for the same reason
-- the lightning is.

strikers.content.register_projectile{
    id = "debris",

    on_hit_player = function(victim)
        strikers.player.stun(victim, "soft", 60)
        strikers.audio.play("sfx/thud")
    end,

    on_hit_ground = function(hit)
        strikers.fx.play("fx/dust", hit.pos)
        strikers.audio.play("sfx/thud")
    end,
}

strikers.timer.every(420, function()
    if not strikers.arena.has_hazard("base-hazards/debris") then return end

    local everyone = strikers.match.players()
    if #everyone == 0 then return end
    local target = strikers.player.info(everyone[strikers.rng.range(1, #everyone)])
    if not target then return end

    local scatter_x = strikers.rng.range(-20, 20) / 10.0
    local scatter_z = strikers.rng.range(-20, 20) / 10.0
    strikers.spawn.projectile{
        kind = "debris",
        pos = { x = target.pos.x + scatter_x, y = 7.0, z = target.pos.z + scatter_z },
        vel = { x = 0.0, y = 0.0, z = 0.0 },
        radius = 0.5,
        gravity = true,
        lifetime_ticks = 300,
    }
end)

strikers.log.info("hazards armed: fence shock, trapdoors, lightning, debris")
