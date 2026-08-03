-- Contact and combat tuning (DESIGN.md 4.3).
--
-- There are no fouls, so a tackle costs time rather than a penalty. These frame
-- counts are the entire risk/reward balance of committing to a challenge: a
-- whiffed slide should hurt because you are on the floor, not because a referee
-- said so.
--
-- Two challenges, on two buttons, doing two jobs. Which one you get is the button
-- you pressed — not your stats, and not whether you were sprinting.

return {
    -- Heavy (L / B): always knocks the victim down, and the ball spills loose
    -- into a scramble rather than arriving at your feet. Short reach and a long
    -- recovery: this is the committed read, and the answer to a charging captain.
    heavy_windup_ticks = 8,
    heavy_active_ticks = 8,
    heavy_recover_ticks = 22,
    -- The heavy is the long challenge now: it covers the ~4.1 m the slide used
    -- to (15.4 m/s across the whole 16-tick state), travelling as it swings.
    -- It launched 2.1 m and planted once; that read as a step next to the
    -- slide, and the two moves' ranges were the wrong way round for their
    -- jobs — the committed read should be the one that crosses the gap.
    heavy_speed = 15.4,
    heavy_lunge_ticks = 16,
    heavy_reach = 1.15,

    -- Light slide (O / d-pad up): takes the ball cleanly if it connects, and only
    -- staggers the victim. Reaches further and closes faster, paid for with the
    -- worst whiff in the game — you are on the floor while play carries on.
    slide_windup_ticks = 3,
    slide_active_ticks = 14,
    slide_recover_ticks = 30,
    -- ...but only for the miss. A slide that wins the ball is up almost at
    -- once, because taking it cleanly and then lying on it defeats the move.
    slide_recover_hit_ticks = 6,

    -- The cost of sprinting with the ball: run it into an opponent standing in
    -- your path and they take it — no button, no tackle. Keyed to the CARRIER's
    -- speed, so slowing to a run shields the ball through traffic; front_dot is
    -- how much "in the way" the defender must be (0 counts alongside, 1 demands
    -- head-on).
    sprint_steal_enabled = true,
    sprint_steal_radius = 1.1,
    sprint_steal_min_speed = 7.0,
    sprint_steal_front_dot = 0.5,
    sprint_steal_stagger_ticks = 12,
    sprint_steal_cooldown_ticks = 30,
    slide_speed = 14.5,
    -- The slide bursts hard but short: ~2.2 m (9 ticks of travel), about half
    -- what it used to cover and deliberately still a shade past the heavy's
    -- old 2.1 m. The active window stays the full 14 ticks — the leg is out
    -- and can win the ball after the travel has ground to a stop.
    slide_travel_ticks = 9,
    slide_reach = 1.6,
    -- How long a challenge takes the victim out of the game. These were 22 and 50,
    -- which including the get-up was under a second even for a knockdown: it read
    -- as a flinch, and a tackle whose victim barely loses anything is not worth
    -- making. Measured over AI-vs-AI matches, doubling them costs nothing — shots
    -- and goals both went slightly *up*, because a landed tackle now creates space
    -- — and players spend about 7% of the match on the floor rather than 4%.
    soft_stun_ticks = 50,      -- ~0.8s, plus the get-up
    knockdown_ticks = 100,     -- ~1.7s, plus the get-up
    -- The longest stun in the game. Open playtest question: hilarious or
    -- rage-inducing when it happens to you at 4v5?
    fence_slam_stun_ticks = 150,
    get_up_ticks = 22,
    -- Invulnerable briefly on rising, so being knocked down is not a death
    -- sentence against a crowd.
    get_up_iframes = 30,

    knockback_soft_speed = 4.0,
    knockback_hard_speed = 9.0,
    knockback_ticks = 14,
    -- Knockback still carrying this much speed when the controller is blocked is
    -- a fence slam rather than a shove into a wall.
    fence_slam_speed_threshold = 4.5,

    -- Hitstop is what makes a hit land rather than merely happen.
    hitstop_soft_ticks = 3,
    hitstop_hard_ticks = 6,

    loose_ball_pop_speed = 5.5,
    loose_ball_pop_lift = 2.5,

    -- Tackling a player who is not carrying gives the OTHER team an item. This
    -- is the original's stand-in for a referee: play never stops, but hacking
    -- down people off the ball funds your opponent's powerups. Without it,
    -- off-ball tackling is free and the optimal play is to tackle constantly.
    award_item_on_off_ball_tackle = true,
    -- Whether that also applies when the ball is loose. Literally it should, but
    -- contesting a free ball is not the same as fouling someone off the play.
    award_item_when_ball_loose = false,
}
