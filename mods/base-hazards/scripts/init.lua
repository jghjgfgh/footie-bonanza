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

strikers.log.info("electric fence armed")
