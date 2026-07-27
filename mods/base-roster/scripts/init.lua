-- Characters and squads.
--
-- Stats are the designer's 0..10 scale; the engine turns them into metres per
-- second and knockback through its own curves, so a 7 here means "fast for this
-- game" rather than any particular speed. Every character is a trade: the fastest
-- players are the lightest, the strongest are the slowest, and the sum is roughly
-- constant, which is what stops a roster having an obviously correct pick.
--
-- Captaincy is a property of the character, not of a squad slot. That is what
-- makes the robot team at the bottom of this file work with no engine support at
-- all: it is five characters that all happen to be captains.

local function character(id, name, stats, extra)
    extra = extra or {}
    return strikers.content.register_character{
        id = id,
        name = name,
        stats = stats,
        is_captain = extra.captain or false,
        can_keep = extra.keeper or false,
    }
end

-- --- keepers ---------------------------------------------------------------
-- Heavy and defensive, slow, and never captains: the keeper cannot be controlled
-- directly, so charge rate on one is wasted.
character("mitts", "Mitts", { speed = 3, power = 5, defense = 9, charge_rate = 2, mass = 8 },
          { keeper = true })
character("bolt-keeper", "Bolt Unit", { speed = 4, power = 6, defense = 8, charge_rate = 2, mass = 9 },
          { keeper = true })

-- --- captains --------------------------------------------------------------
-- Balanced and quick to charge, because the Super Strike is theirs to reach and a
-- captain who cannot survive long enough to charge is a captain in name only.
character("ravi", "Ravi", { speed = 7, power = 6, defense = 5, charge_rate = 8, mass = 5 },
          { captain = true })
character("juno", "Juno", { speed = 6, power = 8, defense = 5, charge_rate = 7, mass = 6 },
          { captain = true })

-- --- sidekicks -------------------------------------------------------------
-- Three archetypes, deliberately extreme enough that switching between them is
-- noticeable in the first ten seconds.
character("dash", "Dash", { speed = 9, power = 3, defense = 3, charge_rate = 5, mass = 3 })
character("tank", "Tank", { speed = 3, power = 9, defense = 8, charge_rate = 3, mass = 9 })
character("pip", "Pip", { speed = 7, power = 4, defense = 6, charge_rate = 6, mass = 4 })
character("moss", "Moss", { speed = 5, power = 6, defense = 7, charge_rate = 5, mass = 6 })
character("vex", "Vex", { speed = 8, power = 5, defense = 4, charge_rate = 6, mass = 4 })

-- --- squads ----------------------------------------------------------------
-- Keeper first, then the field in the order the engine places them: two
-- defenders, a midfielder, a striker.
strikers.content.register_team_preset{
    id = "reds",
    name = "The Reds",
    characters = { "mitts", "tank", "moss", "pip", "ravi" },
}

strikers.content.register_team_preset{
    id = "blues",
    name = "The Blues",
    characters = { "mitts", "moss", "vex", "dash", "juno" },
}

-- The homage to the original's Super Team: four identical super-capable units and
-- a robot keeper. It needs nothing from the engine that the other squads do not —
-- which is the point, and the reason captaincy lives on the character.
character("bolt", "Bolt Unit", { speed = 7, power = 7, defense = 7, charge_rate = 7, mass = 7 },
          { captain = true })

strikers.content.register_team_preset{
    id = "robots",
    name = "Robo Squad",
    characters = { "bolt-keeper", "bolt", "bolt", "bolt", "bolt" },
}

strikers.log.info("roster: 10 characters, 3 squads")
