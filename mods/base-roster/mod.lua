-- The base game's characters, shipped as a mod (DESIGN.md 6.8).
--
-- Two squads of five plus the robot team, written against the same
-- register_character and register_team_preset any mod gets. If a first-party
-- roster needed something private, that would be the API's bug rather than a
-- reason for a private hook.
return {
    id          = "base-roster",
    name        = "Base Roster",
    version     = "1.0.0",
    api_version = 1,
    author      = "footie-bonanza",
    entry       = "scripts/init.lua",
    priority    = -100,
    provides    = { "characters", "team-presets" },
}
