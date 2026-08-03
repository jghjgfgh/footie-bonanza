-- AI difficulty levels (DESIGN.md 4.8), easiest first.
--
-- Difficulty changes decision *quality* only: how eagerly the AI commits, how
-- noisy its scoring is, how well it aims. It never changes the rules, never
-- alters stats, and never gives the AI an ability a player lacks. A game that
-- cheats to be hard stops teaching you how to play it.
--
-- Any value a level omits falls back to the built-in default, so a level only
-- states what it changes.
--
-- The pressing numbers are nearly identical across the three playing levels, and
-- that is deliberate. Pressing turned out to dominate every other knob: at 0.32
-- nobody closes a captain down and the AI scores nineteen Super Strikes a match,
-- at 0.95 nothing but scrambles happen and the average team keeps the ball for
-- seven tenths of a second. It is the wrong dial to build a difficulty ladder
-- out of, because it does not make the AI *better*, it makes the match a
-- different game. So the gradient lives in the decision knobs below it —
-- reaction delay, aim error, scoring noise, how often it lunges, and how well it
-- reads a first-time shot or a moment to wind up — and pressing stays where the
-- match plays best.
--
-- Every number here was measured rather than guessed, with
-- `footie-headless --match-stats --matches 12 --difficulty N`.
--
-- "practice" exists as much for development as for players. With pressing,
-- tackling and keeper smothering switched off you can actually rehearse a Super
-- Strike — against a competent defence the charge is interrupted long before it
-- completes, which is intended in a match but useless when you are trying to
-- test the mechanic.

return {
    levels = {
        {
            name = "practice",
            -- Nobody comes for the ball and nobody challenges. An empty pitch
            -- with opponents standing in it.
            chase_nearest = 0.0, chase_second = 0.0, chase_other = 0.0,
            press_nearest = 0.0, press_second = 0.0, press_other = 0.0,
            allow_tackle = false,
            allow_sprint_steal = false,
            keeper_smother_scale = 0.0,
            -- Always winds up fully, so a Super Strike can actually be
            -- rehearsed. This is the level that exists to practise one.
            full_charge_chance = 1.0,
            one_timer_chance = 0.0,
            utility_noise = 0.0,
            aim_error = 0.0,
        },
        {
            name = "easy",
            chase_nearest = 0.9, chase_second = 0.25, chase_other = 0.0,
            press_nearest = 0.62, press_second = 0.16, press_other = 0.02,
            allow_tackle = true,
            tackle_cooldown_ticks = 320,
            keeper_smother_scale = 0.65,
            -- Rarely reads a first-time shot, and rarely spots the moment to
            -- wind up. Both are judgement, which is what a weak level lacks.
            one_timer_chance = 0.02,
            full_charge_chance = 0.25,
            utility_noise = 0.45,
            aim_error = 2.5,
            reaction_delay_ticks = 22,
        },
        {
            name = "normal",
            chase_nearest = 1.1, chase_second = 0.35, chase_other = 0.05,
            press_nearest = 0.64, press_second = 0.17, press_other = 0.02,
            tackle_cooldown_ticks = 250,
            -- Occasionally flattens an open player, handing the victim's team
            -- an item — the AI funding your powerups, per the foul rule.
            off_ball_foul_chance = 0.01,
            keeper_smother_scale = 0.8,
            one_timer_chance = 0.07,
            -- Lower than hard's, and chosen by outcome rather than by intent: a
            -- level that lunges less often leaves a charging captain alone for
            -- longer, so the same appetite yields far more finished Super
            -- Strikes here than it does against a defence that punishes them.
            full_charge_chance = 0.14,
            utility_noise = 0.28,
            aim_error = 1.4,
            reaction_delay_ticks = 10,
        },
        {
            name = "hard",
            -- What the game has been developed against.
            chase_nearest = 1.35, chase_second = 0.55, chase_other = 0.10,
            press_nearest = 0.65, press_second = 0.18, press_other = 0.03,
            tackle_cooldown_ticks = 180,
            -- Fouls more than normal does: a hard match should have items in
            -- it, and this level is dirty enough to supply them.
            off_ball_foul_chance = 0.02,
            keeper_smother_scale = 1.0,
            one_timer_chance = 0.12,
            -- Always goes for it, and still lands about one Super Strike every
            -- four matches: at this level a heavy tackle arrives before the
            -- charge finishes, which is exactly what a heavy tackle is for.
            full_charge_chance = 1.0,
            utility_noise = 0.15,
            aim_error = 0.6,
            reaction_delay_ticks = 0,
        },
    },
}
