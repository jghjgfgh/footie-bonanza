-- Super Strike (DESIGN.md 4.4).
--
-- A captain who charges to full enters a cinematic windup, then a two-click
-- timing meter that decides how good the shot is — up to unsavable.
--
-- The defence against a super is preventing the charge, never reacting to the
-- meter: once the cinematic starts, everyone else is frozen. That is exactly why
-- charging is slow and vulnerable, and why interrupting a charge is always a
-- hard knockdown.

return {
    windup_ticks = 45,
    meter_timeout_ticks = 150,

    -- The cursor sweeps out and back; each sweep takes one click.
    cursor_speed = 1.6,

    -- Half-widths around the centre. Perfect is narrow enough to be a genuine
    -- skill test, and widening these is the main accessibility lever in the
    -- game — a player who cannot hit a 55-thousandth window can still play.
    perfect_window = 0.055,
    good_window = 0.14,
    ok_window = 0.28,

    -- What the keeper can do about it, as a multiplier on save chance.
    -- Perfect is 0: unsavable, the keeper goes into the net with the ball.
    perfect_save_scale = 0.0,
    good_save_scale = 0.18,
    ok_save_scale = 0.55,

    shot_speed = 46.0,
    -- Botching the meter is punished: the shot fizzles and you are left flat.
    fail_stun_ticks = 30,

    -- Ticks before the same team may attempt another. Zero by default; the open
    -- question is whether an all-captain team (the robot squad) needs this as a
    -- governor once four players can all do it.
    team_cooldown_ticks = 0,
}
