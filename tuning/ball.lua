-- Ball tuning: possession, passing, shooting, Perfect Passes.
--
-- This is the most feel-critical file in the project. Edit and save while the
-- game is running to iterate (DESIGN.md 7.3).

return {
    radius = 0.22,
    restitution = 0.55,
    rolling_friction = 0.55,
    -- Deliberately far stronger than real gravity: arcade arcs are short and
    -- punchy, and a realistic lob hangs long enough to feel floaty.
    gravity = -22.0,

    -- Possession magnet (DESIGN.md 4.1). capture_radius and the cone together
    -- decide how forgiving trapping is; widening them makes the game scrappier
    -- and less about positioning.
    capture_radius = 1.2,
    capture_cone_degrees = 120.0,
    trap_speed_threshold = 18.0,
    -- Cutting out a pass. Deliberately above pass_speed: when the two were
    -- the same number, no pass could ever be intercepted by anybody.
    intercept_speed_threshold = 26.0,
    trapping_ticks = 6,

    -- How far ahead of the carrier the ball rides, and how tightly it tracks.
    -- Spring/damping are cosmetic wobble only; the authoritative position is
    -- the offset itself, so possession never depends on the wobble.
    dribble_distance = 0.9,
    dribble_spring = 18.0,
    dribble_damping = 7.0,
    -- Stops a passer instantly re-capturing their own pass.
    possession_cooldown_ticks = 12,

    pass_speed = 18.0,
    pass_speed_per_power = 0.8,
    lob_apex_height = 3.2,
    lob_flight_seconds = 0.9,
    -- Perfect Passes travel faster and are correspondingly harder to cut out.
    perfect_pass_speed_scale = 1.35,

    shot_speed_min = 20.0,
    shot_speed_max = 38.0,
    shot_speed_per_power = 1.1,

    -- Releasing inside the sweet spot rewards timing over holding forever;
    -- overcharging past the window auto-releases weakly to punish greed.
    charge_sweet_spot_low = 0.80,
    charge_sweet_spot_high = 0.95,
    charge_sweet_spot_bonus = 1.15,
    charge_full_ticks = 50,
    overcharge_grace_ticks = 30,
    overcharge_release_charge = 0.7,

    -- One-timers and Perfect Passes (DESIGN.md 4.5). The windows here are the
    -- difference between "satisfying to hit" and "impossible"; open playtest
    -- question #14.
    one_timer_flight_window = 12,
    one_timer_trap_window = 10,

    -- The four pass/shot combinations. None of them trap the ball first; what
    -- differs is how soon it is playable for the shot you asked for.
    --   lob pass  -> chip   : struck high, almost immediate
    --   ground    -> drive  : struck low, immediate
    --   ground    -> chip   : scooped up off the deck
    --   lob pass  -> drive  : waits for the ball to drop to boot height
    one_timer_reach_height = 2.6,
    one_timer_flat_max_height = 1.3,
    -- Aerial strikes reach further than boot-height ones, which is what makes
    -- lob-into-chip the quickest finish available.
    one_timer_lofted_reach_scale = 1.9,
    one_timer_volley_power_scale = 0.85,
    one_timer_scoop_power_scale = 0.90,
    perfect_window_ticks = 45,
    perfect_rearm_ticks = 120,
    perfect_carry_decay_ticks = 30,
}
