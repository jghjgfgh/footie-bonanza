-- Contact and combat tuning (DESIGN.md 4.3).
--
-- There are no fouls, so a tackle costs time rather than a penalty. These frame
-- counts are the entire risk/reward balance of committing to a challenge: a
-- whiffed slide should hurt because you are on the floor, not because a referee
-- said so.

return {
    -- Lunge: quick, short reach, cheap to miss.
    lunge_windup_ticks = 6,
    lunge_active_ticks = 8,
    lunge_recover_ticks = 10,
    lunge_speed = 11.0,
    lunge_reach = 1.15,

    -- Slide: reaches further and steals the ball outright, but a miss leaves you
    -- grounded long enough for the carrier to be gone.
    slide_windup_ticks = 3,
    slide_active_ticks = 14,
    slide_recover_ticks = 30,
    slide_speed = 14.5,
    slide_reach = 1.6,

    -- A challenge lands "hard" when power sufficiently outweighs defense, or
    -- when the victim was charging a shot. Interrupting a charge is deliberately
    -- brutal: charging is slow and vulnerable, and that has to be why.
    hard_hit_power_ratio = 1.25,
    soft_stun_ticks = 22,
    knockdown_ticks = 50,
    -- The longest stun in the game. Open playtest question: hilarious or
    -- rage-inducing when it happens to you at 4v5?
    fence_slam_stun_ticks = 90,
    get_up_ticks = 15,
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

    -- Sprinting into a carrier takes the ball off them without a tackle — the
    -- original's other route to winning it back, and what makes sprint a
    -- defensive tool rather than just a way to move faster.
    --
    -- Weaker than a tackle because it costs nothing: no commitment, no recovery.
    -- Possession changes hands, nobody goes down, and it needs genuine closing
    -- speed rather than a gentle lean.
    sprint_steal_enabled = true,
    sprint_steal_radius = 1.25,
    sprint_steal_min_speed = 7.0,
    sprint_steal_stagger_ticks = 12,
    sprint_steal_cooldown_ticks = 30,

    -- Tackling a player who is not carrying gives the OTHER team an item. This
    -- is the original's stand-in for a referee: play never stops, but hacking
    -- down people off the ball funds your opponent's powerups. Without it,
    -- off-ball tackling is free and the optimal play is to tackle constantly.
    award_item_on_off_ball_tackle = true,
    -- Whether that also applies when the ball is loose. Literally it should, but
    -- contesting a free ball is not the same as fouling someone off the play.
    award_item_when_ball_loose = false,
}
