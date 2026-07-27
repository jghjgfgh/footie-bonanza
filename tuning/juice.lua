-- Feel (DESIGN.md 5.2).
--
-- Everything here is presentation-side: screen shake, flashes, slow-motion depths,
-- particle counts. None of it can change a match — the simulation never reads any
-- of it — which is exactly why it belongs in a file you can edit while the game is
-- running, like ball feel. It was hardcoded in the renderer, which meant the
-- numbers you most want to tune by eye were the only ones needing a rebuild.

return {
    -- Screen shake is trauma: added on impact, *squared* when applied, decayed
    -- continuously. Squaring is what lets one knob make a small knock subtle and a
    -- big one violent — linear shake either buzzes constantly or does nothing.
    trauma_tackle = 0.35,
    trauma_knockdown = 0.25,
    trauma_fence_slam = 0.8,
    trauma_goal = 1.0,
    trauma_save = 0.3,
    trauma_decay_per_second = 1.6,
    shake_max_offset = 0.55,      -- metres of camera displacement at full trauma

    -- Slow motion, in real seconds and depth, applied in the outer loop only.
    -- Deliberately not on ordinary passes: emphasis that happens constantly stops
    -- being emphasis.
    super_slow_mo_seconds = 1.1,
    super_slow_mo_scale = 0.25,
    perfect_shot_slow_mo_seconds = 0.45,
    perfect_shot_slow_mo_scale = 0.4,
    charged_shot_slow_mo_seconds = 0.3,
    charged_shot_slow_mo_scale = 0.55,
    goal_slow_mo_seconds = 0.5,
    goal_slow_mo_scale = 0.45,

    goal_flash_seconds = 0.35,
    hitstop_flash_seconds = 0.06,

    -- Particles, per event. Short-lived on purpose: a pitch still littered three
    -- seconds after a tackle reads as a bug rather than as impact.
    dust_per_tackle = 14,
    dust_per_slide = 20,
    sparks_per_fence_slam = 26,
    confetti_per_goal = 90,

    particle_gravity = -14.0,        -- gentler than the ball: debris should hang
    particle_drag_per_second = 1.8,
    dust_life_seconds = 0.5,
    spark_life_seconds = 0.7,
    confetti_life_seconds = 2.2,
    max_particles = 1200,
}
