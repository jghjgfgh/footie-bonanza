#pragma once

// Mod manifests and load order (DESIGN.md 6.1–6.2).
//
// A manifest is evaluated in a VM with nothing in it — not even the modding API —
// so it can only be data. That is deliberate: the load order has to be decidable
// before any mod code runs, and a manifest that could run code would have to run
// before the order it helps decide exists.

#include <cstdint>
#include <string>
#include <vector>

namespace fb {

struct ModDependency {
    std::string id;
    std::string version;  // ">=1.0.0" style; empty means any
};

struct ModManifest {
    std::string id;
    std::string name;
    std::string version = "0.0.0";
    int apiVersion = 0;
    std::string author;
    std::string entry = "scripts/init.lua";
    std::vector<ModDependency> dependencies;
    std::vector<std::string> loadAfter;   // soft ordering; missing is not an error
    int priority = 0;                     // higher sorts earlier among ties
    std::vector<std::string> provides;

    // Where it was found. Not from the manifest itself — the folder is the truth,
    // and the id has to match it.
    std::string directory;
};

// The API major version this build implements. A mod that targets a different one
// is refused rather than run and hoped for.
inline constexpr int kModApiVersion = 1;

// Finds the mods directory at runtime, the same way tuning is found and for the
// same reason: the compiled-in path is a configure-time guess.
//
// Separate from resolveTuningDirectory rather than reusing it, because the two are
// looking for different shapes. A tuning directory *contains* .lua files; a mods
// directory contains folders that each contain a mod.lua. Reusing the tuning
// predicate matched `tuning/` itself — so the game loaded its mods from the tuning
// folder, found none, and quietly ran with no items in the table.
std::string resolveModsDirectory(const std::string& compiledPath,
                                 const std::string& executableDir);

// Parses one mod.lua. `error` is filled with something a modder can act on.
bool parseModManifest(const std::string& path, ModManifest& out, std::string& error);

// Finds every mods/<id>/mod.lua under `directory`, parses them, and reports the
// ones that failed rather than throwing the whole set away: one broken mod must
// not stop the rest from loading.
struct ModDiscovery {
    std::vector<ModManifest> manifests;
    std::vector<std::string> errors;
};

ModDiscovery discoverMods(const std::string& directory);

// Orders manifests for loading: dependencies first, then load_after, ties broken by
// priority (descending) then id (ascending).
//
// The result is *the* load order, and it decides more than sequencing — event
// subscriber order and asset override order both follow it — so it has to be a
// total order with no reliance on filesystem enumeration.
//
// Mods in a dependency cycle, or missing a hard dependency, are dropped into
// `rejected` with a reason; everything else still loads.
struct ModLoadOrder {
    std::vector<ModManifest> ordered;
    std::vector<std::pair<std::string, std::string>> rejected;  // id, reason
};

ModLoadOrder resolveLoadOrder(std::vector<ModManifest> manifests);

// True when `version` satisfies a ">=1.2.3" / "1.2.3" style requirement. Empty
// requirements are satisfied by anything.
bool versionSatisfies(const std::string& version, const std::string& requirement);

}  // namespace fb
