-- Match rules (DESIGN.md 4.7).
--
-- No fouls, no offside, no out of bounds — the arena is fully walled. What is
-- left is the shape of a match: kickoff, goals, halves, and golden goal.

return {
    -- Two halves. Short, because arena soccer is meant to be frantic.
    half_length_ticks = 10800,   -- 3:00 at 60Hz
    kickoff_countdown_ticks = 100,

    -- Celebration length is a pacing decision, not an animation length: the goal
    -- has already been scored, this is how long the game dwells on it.
    goal_celebration_ticks = 200,
    half_time_ticks = 120,
    match_intro_ticks = 90,

    -- How many power-ups the TEAM pocket holds; the switch-item button cycles
    -- them. Items are team state, as in the original — per-character pockets
    -- plus auto-switch meant the player was forever walking away from their own
    -- items. Two is one in hand and one in reserve, which is as much choice as
    -- an arcade match has time for. The struct holds four, so this can be
    -- turned up without a rebuild.
    max_held_items = 2,

    -- A completed Perfect Pass pays the passing team an item. The other tap of
    -- the item pool is off-ball fouls, and a solo player against a clean AI
    -- would otherwise never see a powerup; this one rewards the pass the game
    -- is built around instead of a timer.
    award_item_on_perfect_pass = true,

    -- Goal dimensions are arena geometry, not rules tuning: collision, goal
    -- detection and rendering all read them from the arena so they cannot
    -- disagree. Phase 7 sources them from arena content.
}
