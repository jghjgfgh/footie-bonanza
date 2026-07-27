#include "footie/script/mod_manifest.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>

extern "C" {
#include <lauxlib.h>
#include <lua.h>
}

#include "footie/core/log.h"

namespace fb {
namespace {

namespace fs = std::filesystem;

// Reads a string field, leaving `out` untouched when absent.
void readString(lua_State* L, const char* key, std::string& out) {
    lua_getfield(L, -1, key);
    if (lua_isstring(L, -1)) out = lua_tostring(L, -1);
    lua_pop(L, 1);
}

void readInt(lua_State* L, const char* key, int& out) {
    lua_getfield(L, -1, key);
    if (lua_isnumber(L, -1)) out = static_cast<int>(lua_tointeger(L, -1));
    lua_pop(L, 1);
}

void readStringArray(lua_State* L, const char* key, std::vector<std::string>& out) {
    lua_getfield(L, -1, key);
    if (lua_istable(L, -1)) {
        const auto count = static_cast<int>(lua_rawlen(L, -1));
        for (int i = 1; i <= count; ++i) {
            lua_rawgeti(L, -1, i);
            if (lua_isstring(L, -1)) out.emplace_back(lua_tostring(L, -1));
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
}

void readDependencies(lua_State* L, std::vector<ModDependency>& out) {
    lua_getfield(L, -1, "dependencies");
    if (lua_istable(L, -1)) {
        const auto count = static_cast<int>(lua_rawlen(L, -1));
        for (int i = 1; i <= count; ++i) {
            lua_rawgeti(L, -1, i);
            ModDependency dependency;
            if (lua_istable(L, -1)) {
                readString(L, "id", dependency.id);
                readString(L, "version", dependency.version);
            } else if (lua_isstring(L, -1)) {
                // A bare string is a dependency with no version requirement, which
                // is what most of them are.
                dependency.id = lua_tostring(L, -1);
            }
            if (!dependency.id.empty()) out.push_back(std::move(dependency));
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
}

bool isValidModId(const std::string& id) {
    if (id.empty() || id.size() > 64) return false;
    for (const char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
        if (!ok) return false;
    }
    return id.front() != '-' && id.back() != '-';
}

std::array<int, 3> parseVersion(const std::string& text) {
    std::array<int, 3> parts{0, 0, 0};
    std::size_t index = 0;
    std::size_t cursor = 0;
    while (index < parts.size() && cursor <= text.size()) {
        std::size_t next = text.find('.', cursor);
        if (next == std::string::npos) next = text.size();
        try {
            parts[index] = std::stoi(text.substr(cursor, next - cursor));
        } catch (...) {
            parts[index] = 0;
        }
        cursor = next + 1;
        ++index;
    }
    return parts;
}

}  // namespace

bool versionSatisfies(const std::string& version, const std::string& requirement) {
    if (requirement.empty()) return true;

    std::string comparator = "==";
    std::string wanted = requirement;
    for (const char* op : {">=", "<=", ">", "<", "=="}) {
        if (requirement.rfind(op, 0) == 0) {
            comparator = op;
            wanted = requirement.substr(std::string(op).size());
            break;
        }
    }
    // Trim, since ">= 1.0.0" is the natural way to write it.
    while (!wanted.empty() && std::isspace(static_cast<unsigned char>(wanted.front()))) {
        wanted.erase(wanted.begin());
    }

    const std::array<int, 3> have = parseVersion(version);
    const std::array<int, 3> need = parseVersion(wanted);

    if (comparator == "==") return have == need;
    if (comparator == ">=") return have >= need;
    if (comparator == "<=") return have <= need;
    if (comparator == ">") return have > need;
    return have < need;
}

namespace {

bool holdsMods(const fs::path& directory) {
    std::error_code ec;
    if (!fs::is_directory(directory, ec)) return false;
    for (const auto& entry : fs::directory_iterator(directory, ec)) {
        if (entry.is_directory() && fs::is_regular_file(entry.path() / "mod.lua", ec)) {
            return true;
        }
    }
    return false;
}

}  // namespace

std::string resolveModsDirectory(const std::string& compiledPath,
                                 const std::string& executableDir) {
    std::vector<fs::path> candidates;
    if (!compiledPath.empty()) candidates.emplace_back(compiledPath);
    candidates.emplace_back("mods");

    if (!executableDir.empty()) {
        fs::path base = fs::path(executableDir);
        for (int up = 0; up < 4 && !base.empty(); ++up) {
            candidates.push_back(base / "mods");
            const fs::path parent = base.parent_path();
            if (parent == base) break;
            base = parent;
        }
    }

    for (const fs::path& candidate : candidates) {
        if (!holdsMods(candidate)) continue;
        std::error_code ec;
        const fs::path absolute = fs::absolute(candidate, ec);
        return ec ? candidate.string() : absolute.lexically_normal().string();
    }
    return compiledPath;
}

bool parseModManifest(const std::string& path, ModManifest& out, std::string& error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        error = path + ": cannot be opened";
        return false;
    }
    std::ostringstream buffer;
    buffer << file.rdbuf();
    const std::string source = buffer.str();

    // A bare state with no libraries at all: a manifest must be data, and nothing
    // here should be able to compute, let alone reach outside.
    lua_State* L = luaL_newstate();
    if (!L) {
        error = path + ": out of memory";
        return false;
    }
    struct Guard {
        lua_State* state;
        ~Guard() { lua_close(state); }
    } guard{L};

    if (luaL_loadbufferx(L, source.data(), source.size(), path.c_str(), "t") != LUA_OK) {
        error = lua_tostring(L, -1) ? lua_tostring(L, -1) : "syntax error";
        return false;
    }
    if (lua_pcall(L, 0, 1, 0) != LUA_OK) {
        error = lua_tostring(L, -1) ? lua_tostring(L, -1) : "failed to evaluate";
        return false;
    }
    if (!lua_istable(L, -1)) {
        error = path + ": expected the manifest to return a table";
        return false;
    }

    ModManifest manifest;
    manifest.directory = fs::path(path).parent_path().string();

    readString(L, "id", manifest.id);
    readString(L, "name", manifest.name);
    readString(L, "version", manifest.version);
    readInt(L, "api_version", manifest.apiVersion);
    readString(L, "author", manifest.author);
    readString(L, "entry", manifest.entry);
    readDependencies(L, manifest.dependencies);
    readStringArray(L, "load_after", manifest.loadAfter);
    readInt(L, "priority", manifest.priority);
    readStringArray(L, "provides", manifest.provides);

    if (!isValidModId(manifest.id)) {
        error = path + ": id must be lowercase letters, digits and dashes";
        return false;
    }
    // The folder name is the id. Anything else and two mods could claim the same
    // id from different folders, and override chains stop being decidable.
    const std::string folder = fs::path(manifest.directory).filename().string();
    if (folder != manifest.id) {
        error = path + ": id '" + manifest.id + "' does not match folder '" + folder + "'";
        return false;
    }
    if (manifest.apiVersion != kModApiVersion) {
        error = path + ": targets API version " + std::to_string(manifest.apiVersion) +
                ", this build implements " + std::to_string(kModApiVersion);
        return false;
    }
    if (manifest.entry.empty()) {
        error = path + ": entry must name a script";
        return false;
    }
    // Entry paths are resolved inside the mod, so anything that could climb out is
    // rejected here rather than being sanitised into something surprising.
    if (manifest.entry.find("..") != std::string::npos || manifest.entry.front() == '/') {
        error = path + ": entry must be a path inside the mod";
        return false;
    }
    if (manifest.name.empty()) manifest.name = manifest.id;

    out = std::move(manifest);
    return true;
}

ModDiscovery discoverMods(const std::string& directory) {
    ModDiscovery discovery;

    std::error_code ec;
    if (!fs::is_directory(directory, ec)) return discovery;

    // Sorted, because the load order must not depend on how a filesystem happens
    // to enumerate. resolveLoadOrder sorts again, but starting from a stable list
    // keeps the *rejected* list stable too.
    std::vector<fs::path> candidates;
    for (const auto& entry : fs::directory_iterator(directory, ec)) {
        if (!entry.is_directory()) continue;
        fs::path manifest = entry.path() / "mod.lua";
        if (fs::is_regular_file(manifest, ec)) candidates.push_back(std::move(manifest));
    }
    std::sort(candidates.begin(), candidates.end());

    for (const fs::path& path : candidates) {
        ModManifest manifest;
        std::string error;
        if (parseModManifest(path.string(), manifest, error)) {
            discovery.manifests.push_back(std::move(manifest));
        } else {
            discovery.errors.push_back(error);
        }
    }
    return discovery;
}

ModLoadOrder resolveLoadOrder(std::vector<ModManifest> manifests) {
    ModLoadOrder result;

    // Stable starting order: priority first (so a mod can ask to sort earlier),
    // then id. Everything below only reorders where dependencies demand it.
    std::sort(manifests.begin(), manifests.end(), [](const ModManifest& a, const ModManifest& b) {
        if (a.priority != b.priority) return a.priority > b.priority;
        return a.id < b.id;
    });

    std::map<std::string, const ModManifest*> byId;
    for (const ModManifest& manifest : manifests) byId[manifest.id] = &manifest;

    // Hard dependencies first: a mod whose dependency is missing or too old never
    // enters the graph, and neither does anything depending on it.
    std::vector<const ModManifest*> pending;
    for (const ModManifest& manifest : manifests) pending.push_back(&manifest);

    bool changed = true;
    while (changed) {
        changed = false;
        for (auto it = pending.begin(); it != pending.end();) {
            const ModManifest& manifest = **it;
            std::string reason;
            for (const ModDependency& dependency : manifest.dependencies) {
                auto found = byId.find(dependency.id);
                if (found == byId.end()) {
                    reason = "missing dependency '" + dependency.id + "'";
                    break;
                }
                if (!versionSatisfies(found->second->version, dependency.version)) {
                    reason = "dependency '" + dependency.id + "' is version " +
                             found->second->version + ", needs " + dependency.version;
                    break;
                }
            }
            if (reason.empty()) {
                ++it;
                continue;
            }
            result.rejected.emplace_back(manifest.id, reason);
            byId.erase(manifest.id);
            it = pending.erase(it);
            changed = true;
        }
    }

    // Depth-first topological sort over dependencies ∪ load_after. Visiting in the
    // priority/id order above is what makes the output a total order rather than
    // merely a valid one.
    enum class Mark { None, Visiting, Done };
    std::map<std::string, Mark> marks;
    std::vector<const ModManifest*> ordered;

    // Written iteratively: a mod list is user input, and a deep dependency chain
    // should not be able to overflow the stack.
    struct Frame {
        const ModManifest* manifest;
        std::size_t next = 0;
    };

    for (const ModManifest* root : pending) {
        if (marks[root->id] == Mark::Done) continue;

        std::vector<Frame> stack{{root, 0}};
        marks[root->id] = Mark::Visiting;

        while (!stack.empty()) {
            Frame& frame = stack.back();

            // Dependencies then load_after, as one list.
            std::vector<std::string> edges;
            edges.reserve(frame.manifest->dependencies.size() + frame.manifest->loadAfter.size());
            for (const ModDependency& dependency : frame.manifest->dependencies) {
                edges.push_back(dependency.id);
            }
            for (const std::string& soft : frame.manifest->loadAfter) edges.push_back(soft);

            bool descended = false;
            while (frame.next < edges.size()) {
                const std::string& edge = edges[frame.next++];
                auto found = byId.find(edge);
                if (found == byId.end()) continue;  // soft edge to something absent

                const Mark mark = marks[edge];
                if (mark == Mark::Done) continue;
                if (mark == Mark::Visiting) {
                    // A cycle. Both ends are rejected: picking a winner would be
                    // arbitrary, and loading half a cycle is worse than loading
                    // neither.
                    result.rejected.emplace_back(
                        frame.manifest->id, "dependency cycle involving '" + edge + "'");
                    continue;
                }
                marks[edge] = Mark::Visiting;
                stack.push_back({found->second, 0});
                descended = true;
                break;
            }
            if (descended) continue;

            marks[frame.manifest->id] = Mark::Done;
            ordered.push_back(frame.manifest);
            stack.pop_back();
        }
    }

    // Anything named in a cycle is dropped, along with the mods that depend on it.
    std::vector<std::string> rejectedIds;
    for (const auto& [id, reason] : result.rejected) rejectedIds.push_back(id);

    for (const ModManifest* manifest : ordered) {
        if (std::find(rejectedIds.begin(), rejectedIds.end(), manifest->id) != rejectedIds.end()) {
            continue;
        }
        result.ordered.push_back(*manifest);
    }
    return result;
}

}  // namespace fb
