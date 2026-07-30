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
        })
        strikers.fx.play("fx/boost", strikers.player.info(user).pos)
    end,

    ai_utility = function()
        return 0.5
    end,
}

strikers.log.info("base items registered: bomb, boots")
