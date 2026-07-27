#pragma once

// Finding the game's data directories at runtime.
//
// Every one of these — tuning, mods, assets — was originally a path baked in at
// configure time, and every one of them broke the same way: the build was
// configured from a directory that no longer holds what it points at, the game
// silently finds nothing, and the failure surfaces as an absence. No tuning is
// invisible because the defaults are close. No mods is invisible because the item
// table is simply empty. No model is invisible because capsules still draw.
//
// So the search lives in one place, and each caller supplies only the question
// "does this directory look like the one I want?" — because that part genuinely
// differs, and getting it wrong is how the mods directory came to be resolved with
// the tuning directory's test.

#include <filesystem>
#include <functional>
#include <string>

namespace fb {

// Candidate order: the compiled-in path, then `folderName` relative to the working
// directory, then beside the executable and up to three directories above it —
// which covers build/<config>/game/footie in a source tree as well as an install
// layout.
//
// Returns the compiled-in path when nothing matches, so a warning can still name a
// location the user can go and look at.
std::string resolveDataDirectory(const std::string& compiledPath,
                                 const std::string& executableDir,
                                 const std::string& folderName,
                                 const std::function<bool(const std::filesystem::path&)>& looksRight);

// True when the directory holds at least one file with `extension` (".lua").
bool directoryHoldsFile(const std::filesystem::path& directory, const std::string& extension);

// True when the directory holds `relativePath` (a file or a directory).
bool directoryHolds(const std::filesystem::path& directory, const std::string& relativePath);

}  // namespace fb
