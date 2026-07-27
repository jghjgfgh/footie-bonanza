-- The electrified fence, as content (DESIGN.md 4.3.2, 6.8).
--
-- The dogfooding centrepiece: the engine owns the slam, and the *shock* — the part
-- that is arena flavour rather than physics — is a mod reacting to an event. Delete
-- this folder and slams stop sparking while everything else plays identically.
return {
    id          = "base-hazards",
    name        = "Base Hazards",
    version     = "1.0.0",
    api_version = 1,
    author      = "footie-bonanza",
    entry       = "scripts/init.lua",
    priority    = -100,
    provides    = { "hazards" },
}
