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
            utility_noise = 0.0,
            aim_error = 0.0,
        },
        {
            name = "easy",
            chase_nearest = 0.8, chase_second = 0.15, chase_other = 0.0,
            press_nearest = 0.35, press_second = 0.0, press_other = 0.0,
            allow_tackle = true,
            tackle_cooldown_ticks = 150,
            keeper_smother_scale = 0.5,
            utility_noise = 0.45,
            aim_error = 2.5,
            reaction_delay_ticks = 22,
        },
        {
            name = "normal",
            chase_nearest = 1.1, chase_second = 0.35, chase_other = 0.05,
            press_nearest = 0.65, press_second = 0.2, press_other = 0.05,
            tackle_cooldown_ticks = 110,
            keeper_smother_scale = 0.8,
            utility_noise = 0.28,
            aim_error = 1.4,
            reaction_delay_ticks = 10,
        },
        {
            name = "hard",
            -- What the game has been developed against.
            chase_nearest = 1.35, chase_second = 0.55, chase_other = 0.10,
            press_nearest = 0.95, press_second = 0.35, press_other = 0.10,
            tackle_cooldown_ticks = 75,
            keeper_smother_scale = 1.0,
            utility_noise = 0.15,
            aim_error = 0.6,
            reaction_delay_ticks = 0,
        },
    },
}
