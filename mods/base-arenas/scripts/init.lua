-- Two arenas: one that teaches, one that hurts.
--
-- An arena is geometry plus the hazards it declares. It does not define what a
-- hazard does — that belongs to whichever mod registered it — so the same fence
-- shock sits installed and silent in the Training Yard and fires in the Dome.

strikers.content.register_arena{
    id = "training-yard",
    name = "Training Yard",
    -- Slightly larger and deader than the Dome: more room to try a pass, a fence
    -- that absorbs rather than returns, and nothing on the pitch trying to hurt
    -- you.
    half_extents = { x = 21.0, y = 4.0, z = 14.0 },
    goal_half_width = 4.2,
    goal_height = 3.0,
    fence_restitution = 0.35,
    hazards = {},
}

strikers.content.register_arena{
    id = "thunder-dome",
    name = "Thunder Dome",
    -- Tighter, and the fence throws you back into play rather than swallowing the
    -- impact, which is what makes a slam worth setting up.
    half_extents = { x = 19.0, y = 4.0, z = 12.0 },
    goal_half_width = 3.8,
    goal_height = 3.0,
    fence_restitution = 0.75,
    hazards = { "base-hazards/shocked", "base-hazards/trapdoor",
                "base-hazards/lightning", "base-hazards/debris" },
}

strikers.log.info("arenas: training yard, thunder dome")
