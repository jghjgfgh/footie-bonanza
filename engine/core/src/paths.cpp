#include "footie/core/paths.h"

#include <vector>

namespace fb {
namespace {

namespace fs = std::filesystem;

}  // namespace

bool directoryHoldsFile(const fs::path& directory, const std::string& extension) {
    std::error_code ec;
    if (!fs::is_directory(directory, ec)) return false;
    for (const auto& entry : fs::directory_iterator(directory, ec)) {
        if (entry.is_regular_file() && entry.path().extension() == extension) return true;
    }
    return false;
}

bool directoryHolds(const fs::path& directory, const std::string& relativePath) {
    std::error_code ec;
    if (!fs::is_directory(directory, ec)) return false;
    return fs::exists(directory / relativePath, ec);
}

std::string resolveDataDirectory(
    const std::string& compiledPath, const std::string& executableDir,
    const std::string& folderName,
    const std::function<bool(const fs::path&)>& looksRight) {
    std::vector<fs::path> candidates;
    if (!compiledPath.empty()) candidates.emplace_back(compiledPath);
    candidates.emplace_back(folderName);

    if (!executableDir.empty()) {
        fs::path base = fs::path(executableDir);
        for (int up = 0; up < 4 && !base.empty(); ++up) {
            candidates.push_back(base / folderName);
            const fs::path parent = base.parent_path();
            if (parent == base) break;
            base = parent;
        }
    }

    for (const fs::path& candidate : candidates) {
        if (!looksRight(candidate)) continue;
        std::error_code ec;
        const fs::path absolute = fs::absolute(candidate, ec);
        return ec ? candidate.string() : absolute.lexically_normal().string();
    }
    return compiledPath;
}

}  // namespace fb
