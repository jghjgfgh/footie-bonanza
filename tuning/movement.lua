-- Character movement tuning.
--
-- Edit and save while the game is running: values reload live (DESIGN.md 7.3).
-- Keys are optional — anything omitted keeps its built-in default.
--
-- Speeds are metres per second, accelerations metres per second squared,
-- durations in 60Hz ticks.

return {
    -- Base locomotion, quoted at stat 5. A character's actual speed is
    -- walk_speed + (stat - 5) * speed_per_stat_point.
    walk_speed = 6.0,
    sprint_speed = 9.0,
    speed_per_stat_point = 0.45,

    -- High acceleration is what makes an arcade sports game feel responsive;
    -- real inertia reads as sluggish at this camera distance.
    acceleration = 45.0,
    deceleration = 60.0,
    turn_rate_degrees = 720.0,

    -- Carrying the ball is slower than chasing it, so a defender always has a
    -- route back into the play. This single number governs how much pressure
    -- the defending team can apply.
    carrier_speed_scale = 0.92,

    -- Charging a shot slows you to a crawl, which is the risk half of the
    -- charge risk/reward loop (DESIGN.md 4.4).
    charge_speed_scale = 0.40,

    -- A pass is solved to where the receiver stood when it was played, so a
    -- receiver who runs moves out of their own pass. 0 pins them in place while
    -- the ball travels; raise it if holding still feels too rigid.
    receiving_move_scale = 0.0,

    dodge_ticks = 18,
    dodge_speed = 14.0,
    dodge_iframes = 10,
    dodge_cooldown_ticks = 24,
}
