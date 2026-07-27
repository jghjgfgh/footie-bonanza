-- The base game's arenas (DESIGN.md 6.8).
--
-- Depends on base-hazards, because Thunder Dome names its fence shock and a mod
-- that asks for a hazard nobody registered would be an arena with a promise it
-- cannot keep.
return {
    id           = "base-arenas",
    name         = "Base Arenas",
    version      = "1.0.0",
    api_version  = 1,
    author       = "footie-bonanza",
    entry        = "scripts/init.lua",
    priority     = -100,
    dependencies = { { id = "base-hazards", version = ">=1.0.0" } },
    provides     = { "arenas" },
}
