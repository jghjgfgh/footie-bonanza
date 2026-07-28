-- The goalkeeper (DESIGN.md 4.6).
--
-- Not a physics contest: the outcome of a shot is decided by a single roll at the
-- moment it is struck, and then played out. That is what lets the dive animation
-- commit — a keeper who has already lost dives and misses convincingly, where a
-- per-tick physical contest just flails.
--
-- These numbers decide how much of scoring is placement and pace versus luck.
-- Turn base_save_chance down and the game gets loose; turn it up and only
-- one-timers and charged shots go in.

return {
    -- Raised from 0.72 once the AI stopped being accidentally throttled. A bug
    -- in the AI's cooldowns had been suppressing its shooting, and this number
    -- had been chosen against that: with the throttle gone, forty shots a match
    -- arrive and half of them were going in.
    base_save_chance = 0.86,
    reach = 1.6,
    dive_reach = 3.6,

    -- Shots into the corners are harder than shots at the keeper: this is the
    -- multiplier at full stretch.
    corner_penalty = 0.55,
    speed_reference = 30.0,
    speed_penalty = 0.75,
    charge_penalty = 0.5,

    -- A first-time strike gives the keeper much less to work with, and one off a
    -- Perfect Pass less still. This is the payoff for the whole passing game.
    one_timer_penalty = 0.6,
    perfect_one_timer_penalty = 0.25,

    -- Sustained pressure tells, so parking behind a keeper does not hold a lead.
    -- Gentler than it was, and with a much higher floor, because at this shot
    -- volume the old numbers pinned every keeper to the floor permanently: more
    -- shots made a tireder keeper, which conceded more goals, which brought more
    -- shots. Fatigue should be a tell, not a spiral.
    fatigue_per_save = 0.06,
    fatigue_window_ticks = 300,
    fatigue_floor = 0.70,

    min_save_chance = 0.02,
    max_save_chance = 0.98,

    -- Positioning: hold an arc in front of goal, biased toward the ball rather
    -- than mirroring it, so a shot always has some angle available.
    arc_radius = 3.2,
    ball_bias = 0.55,
    speed = 7.0,

    -- Parries go wide, not back to the shooter's feet: a rebound straight to the
    -- striker is not really a save.
    parry_speed = 9.0,
    parry_wide_bias = 0.75,

    dive_ticks = 24,
    hold_ticks = 90,
    distribute_cooldown = 30,

    -- Smothering. Get too close with the ball and the keeper flattens you and
    -- takes it — the original's answer to walking the ball into the net.
    --
    -- Keep the radius small. A wide one does not punish getting too close, it
    -- denies attacking altogether: at 5.5m the keeper swallowed every attack and
    -- a whole match produced a single shot. This should be a zone you can see and
    -- deliberately shoot from outside of.
    smother_radius = 3.4,
    smother_max_distance = 7.0,
    smother_cooldown_ticks = 45,
    smother_lunge_speed = 12.0,
    -- A knockdown, matching an ordinary hard challenge (tuning/combat.lua) so
    -- that being flattened by a keeper is not the cheaper way to be hit.
    smother_stun_ticks = 100,
    smother_knockback_speed = 8.0,
}
