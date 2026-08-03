-- Two items, chosen adversarially rather than for ease: a projectile with a hit
-- callback, and a timed status. Between them they exercise spawning, ownership,
-- contact resolution, statuses and expiry — the parts of the API most likely to
-- be missing something (DESIGN.md 6.8).

local BOMB_SPEED = 18.0
local BOMB_LIFT = 6.0

-- The projectile is content, registered once, like the item that throws it. It
-- used to be described per spawn, with its callbacks in a closure — and a closure
-- capturing spawn-time locals is state the engine cannot snapshot, which meant a
-- rollback or a rejoin could leave a bomb in the air with no meaning attached.
-- Everything the old closure captured (which way was this one thrown) now arrives
-- with the hit itself.
strikers.content.register_projectile{
    id = "bomb",

    on_hit_player = function(victim, hit)
        strikers.player.stun(victim, "knockdown", 90)
        local at = strikers.player.info(victim)
        if at then
            -- Knocked the way the bomb was travelling, read from the bomb: the
            -- callback is shared by every bomb in flight, so "which way" cannot
            -- be remembered from the throw.
            local forward = hit.vel.x >= 0 and 1.0 or -1.0
            strikers.player.apply_knockback(victim, { x = forward, y = 0, z = 0 }, 0.9)
            strikers.fx.play("fx/explosion", at.pos)
        end
        strikers.audio.play("sfx/boom")
    end,

    on_hit_ground = function()
        strikers.audio.play("sfx/fizzle")
    end,
}

strikers.content.register_item{
    id = "bomb",
    name = "Cartoon Bomb",
    spawn_weight = 12,

    on_use = function(user)
        local info = strikers.player.info(user)
        if not info then return end

        -- Thrown toward the opponents' goal, which is the direction the user is
        -- attacking. Team 0 attacks +x.
        local forward = info.team == 0 and 1.0 or -1.0
        local from = { x = info.pos.x + forward * 0.9, y = info.pos.y + 1.0, z = info.pos.z }

        strikers.spawn.projectile{
            kind = "bomb",
            owner = user,
            pos = from,
            vel = { x = forward * BOMB_SPEED, y = BOMB_LIFT, z = 0.0 },
            radius = 0.45,
            gravity = true,
            lifetime_ticks = 240,
            -- A cartoon bomb is black; the team-coloured sphere it used to be
            -- read as a lost ball.
            color = { r = 28, g = 28, b = 34 },
        }
    end,

    -- The AI asks how much it wants this right now. Cheap to answer, and the
    -- answer is the mod's opinion rather than the engine's.
    ai_utility = function(user, ctx)
        if ctx and ctx.enemy_carrier_dist and ctx.enemy_carrier_dist < 10.0 then
            return 0.85
        end
        return 0.15
    end,
}

strikers.content.register_status{
    id = "boosted",
    name = "Speed Boots",
}

strikers.content.register_item{
    id = "boots",
    name = "Speed Boots",
    spawn_weight = 10,

    on_use = function(user)
        strikers.player.apply_status(user, "base-items/boosted", {
            ticks = 420,
            speed_scale = 1.35,
            -- The aura the engine draws while the status runs: boots gold.
            color = { r = 255, g = 215, b = 90 },
        })
        strikers.fx.play("fx/boost", strikers.player.info(user).pos)
    end,

    ai_utility = function()
        return 0.5
    end,
}

-- --- stasis orb -------------------------------------------------------------
-- The second projectile, and deliberately the bomb's opposite: no knockdown, no
-- knockback, just a player rooted to the spot while play flows around them.
-- Freezing is a status the engine applies, not a state the mod invents.

strikers.content.register_status{
    id = "frozen",
    name = "Frozen",
}

strikers.content.register_projectile{
    id = "orb",

    on_hit_player = function(victim, hit)
        strikers.player.apply_status(victim, "base-items/frozen", {
            ticks = 150,
            speed_scale = 0.0,
            prevents_action = true,
            -- Ice blue, worn for the whole 2.5 seconds. Freezing the carrier
            -- also pops the ball loose — the engine's rule for any
            -- prevents_action status, not this mod's.
            color = { r = 130, g = 205, b = 255 },
        })
        local at = strikers.player.info(victim)
        if at then strikers.fx.play("fx/freeze", at.pos) end
        strikers.audio.play("sfx/zap")
    end,

    on_hit_ground = function()
        strikers.audio.play("sfx/fizzle")
    end,
}

strikers.content.register_item{
    id = "orb",
    name = "Stasis Orb",
    spawn_weight = 8,

    on_use = function(user)
        local info = strikers.player.info(user)
        if not info then return end
        local forward = info.team == 0 and 1.0 or -1.0
        strikers.spawn.projectile{
            kind = "orb",
            owner = user,
            -- Flatter and quicker than the bomb: an orb you can jog away from is
            -- an orb nobody fears.
            pos = { x = info.pos.x + forward * 0.9, y = info.pos.y + 1.2, z = info.pos.z },
            vel = { x = forward * 24.0, y = 2.0, z = 0.0 },
            radius = 0.4,
            gravity = true,
            lifetime_ticks = 180,
            color = { r = 140, g = 210, b = 255 },   -- ice, like the status it applies
        }
    end,

    ai_utility = function(user, ctx)
        if ctx and ctx.enemy_carrier_dist and ctx.enemy_carrier_dist < 12.0 then
            return 0.8
        end
        return 0.1
    end,
}

-- --- banana trap ------------------------------------------------------------
-- Placed, not thrown: the trap sits where it was dropped until an opponent steps
-- on it. There is no entity — the trap is two numbers and a team in
-- strikers.state, checked by a timer, which is exactly the shape the rollback
-- contract wants: everything the trap *is* lives where the snapshot can see it.

strikers.state.traps = {}

strikers.content.register_item{
    id = "banana",
    name = "Banana Trap",
    spawn_weight = 10,

    on_use = function(user)
        local info = strikers.player.info(user)
        if not info then return end
        -- Tossed a couple of metres ahead, the way you would actually lay one
        -- while running: dropping it underfoot mostly trapped the dropper's
        -- own teammates following the play. The trap's logic stays in mod
        -- state; the marker is how the pitch admits the trap exists.
        local at = {
            x = info.pos.x + info.facing.x * 2.4,
            y = 0.0,
            z = info.pos.z + info.facing.z * 2.4,
        }
        local marker = strikers.spawn.marker{
            pos = at,
            color = { r = 255, g = 215, b = 60 },
            radius = 0.35,
            lifetime_ticks = 1800,   -- composts with the trap
            -- Seen leaving the hand: the marker slides from the thrower to the
            -- landing spot instead of appearing there.
            slide_from = info.pos,
            slide_ticks = 20,
        }
        table.insert(strikers.state.traps, {
            x = at.x,
            z = at.z,
            team = info.team,
            armed_tick = strikers.time.tick() + 20,     -- live once it lands
            until_tick = strikers.time.tick() + 1800,   -- thirty seconds, then compost
            marker = marker,
        })
        strikers.fx.play("fx/trap", at)
    end,

    ai_utility = function()
        -- A trap is never urgent and never worthless: drop it when nothing better
        -- is happening, which is what a middling constant means.
        return 0.4
    end,
}

strikers.timer.every(3, function()
    local traps = strikers.state.traps
    if #traps == 0 then return end

    local now = strikers.time.tick()
    -- Walked backwards so removal cannot skip a neighbour.
    for i = #traps, 1, -1 do
        local trap = traps[i]
        if now >= trap.until_tick then
            if trap.marker then strikers.entity.despawn(trap.marker) end
            table.remove(traps, i)
        elseif trap.armed_tick and now < trap.armed_tick then
            -- Still flying: a banana cannot trip anyone mid-air.
        else
            local nearby = strikers.query.players_in_radius(
                { x = trap.x, y = 0.0, z = trap.z }, 0.9)
            for _, handle in ipairs(nearby) do
                local victim = strikers.player.info(handle)
                if victim and victim.team ~= trap.team and not victim.stunned then
                    strikers.player.stun(handle, "knockdown", 80)
                    strikers.fx.play("fx/trap", victim.pos)
                    strikers.audio.play("sfx/thud")
                    if trap.marker then strikers.entity.despawn(trap.marker) end
                    table.remove(traps, i)
                    break
                end
            end
        end
    end
end)

-- --- shockwave --------------------------------------------------------------
-- Everyone near the user is thrown outward. The mod computes nothing but the
-- direction; how far a body flies for a given strength is the engine's, so this
-- cannot hit harder than the game has a reaction for.

strikers.content.register_item{
    id = "shockwave",
    name = "Shockwave",
    spawn_weight = 8,

    on_use = function(user)
        local info = strikers.player.info(user)
        if not info then return end

        local caught = strikers.query.players_in_radius(info.pos, 4.5)
        for _, handle in ipairs(caught) do
            if handle ~= user then
                local victim = strikers.player.info(handle)
                if victim and victim.team ~= info.team then
                    local dx = victim.pos.x - info.pos.x
                    local dz = victim.pos.z - info.pos.z
                    local length = math.sqrt(dx * dx + dz * dz)
                    if length < 0.01 then dx, dz, length = 1.0, 0.0, 1.0 end
                    strikers.player.apply_knockback(handle,
                        { x = dx / length, y = 0.0, z = dz / length }, 0.7)
                    strikers.player.stun(handle, "soft", 40)
                end
            end
        end
        strikers.fx.play("fx/explosion", info.pos)
        strikers.audio.play("sfx/boom")
    end,

    ai_utility = function(user, ctx)
        -- Worth most when being swarmed, which is what a nearby enemy carrier
        -- usually means for the player holding an item.
        if ctx and ctx.enemy_carrier_dist and ctx.enemy_carrier_dist < 4.0 then
            return 0.9
        end
        return 0.2
    end,
}

-- --- keeper's wall ----------------------------------------------------------
-- The team buff: the user's own keeper saves better for ten seconds. Finding the
-- keeper is a query and a role check — the roster decides who keeps, the item
-- takes whoever that is.

strikers.content.register_status{
    id = "walled",
    name = "Keeper's Wall",
}

strikers.content.register_item{
    id = "wall",
    name = "Keeper's Wall",
    spawn_weight = 6,

    on_use = function(user)
        local info = strikers.player.info(user)
        if not info then return end
        for _, handle in ipairs(strikers.match.players(info.team)) do
            local mate = strikers.player.info(handle)
            if mate and mate.role == "keeper" then
                strikers.player.apply_status(handle, "base-items/walled", {
                    ticks = 600,
                    save_chance_scale = 1.6,
                    color = { r = 110, g = 255, b = 160 },
                })
                strikers.fx.play("fx/boost", mate.pos)
                break
            end
        end
        strikers.audio.play("sfx/whistle")
    end,

    ai_utility = function()
        return 0.35
    end,
}

strikers.log.info("base items registered: bomb, boots, orb, banana, shockwave, wall")
