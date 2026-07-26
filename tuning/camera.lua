-- Match camera (DESIGN.md 5.1).
--
-- Framing is something you judge by looking at it, so all of it reloads live.
-- The camera follows the play rather than showing the whole arena: it centres on
-- a weighted blend of the ball, whoever is carrying it, and the players you
-- control, and pulls back as those spread apart.

return {
    pitch_degrees = 36.0,
    fov_y = 45.0,

    -- Space kept around everything being framed, so nothing important sits flush
    -- against the screen edge.
    margin = 1.25,

    -- Zoom range. Too close and a scramble fills the screen with capsules; too
    -- far and players become specks.
    min_distance = 26.0,
    max_distance = 52.0,

    -- Time to close most of the gap to the target. Position tracks faster than
    -- zoom: a camera lagging the ball reads as broken, a zoom lagging reads as
    -- deliberate.
    position_smoothing = 0.18,
    zoom_smoothing = 0.45,

    -- Lead the ball by this much of its velocity so a shot does not outrun the
    -- frame.
    look_ahead = 0.35,

    -- Players this close to the ball are kept on screen. Without it the camera
    -- frames only the ball and its carrier, and the teammate you are trying to
    -- pass to is off the edge.
    include_players_within = 17.0,

    -- How far the view may stray from centre, as a fraction of the arena. Stops
    -- the camera drifting off the end of the pitch when play reaches a corner.
    target_clamp_x = 0.55,
    target_clamp_z = 0.35,
}
