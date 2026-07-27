-- The base game's items, shipped as a mod like anyone else's (DESIGN.md 6.8).
--
-- Priority -100 so that a user mod registering the same ids overrides these by
-- default. Nothing here uses a private hook: if one of these items could not be
-- written against the public API, the API is what would have to grow.
return {
    id          = "base-items",
    name        = "Base Items",
    version     = "1.0.0",
    api_version = 1,
    author      = "footie-bonanza",
    entry       = "scripts/init.lua",
    priority    = -100,
    provides    = { "items" },
}
