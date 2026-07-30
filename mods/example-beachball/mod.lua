-- The copy-me mod (docs/modding-tutorial.md walks through building this).
--
-- Every field here is required except priority, provides, dependencies and
-- load_after. The folder name must match the id — the folder is the truth, and
-- a manifest claiming to be somebody else is refused at load.
return {
    id          = "example-beachball",
    name        = "Beach Day",
    version     = "1.0.0",

    -- The API major version this mod targets. A build implementing a different
    -- one refuses the mod instead of running it and hoping.
    api_version = 1,

    author      = "you, in about half an hour",
    entry       = "scripts/init.lua",

    -- 0 is the default. Base content loads at -100 so that anything you write
    -- overrides it in ties; leave this alone unless you need to win one.
    priority    = 0,
    provides    = { "items" },
}
