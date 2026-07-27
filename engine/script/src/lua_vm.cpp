#include "footie/script/lua_vm.h"

#include <cstdlib>
#include <cstring>
#include <memory>

extern "C" {
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>
}

#include "footie/core/det_math.h"
#include "footie/core/log.h"

namespace fb {
namespace {

// Where the budget state lives. Kept in the registry rather than in a C++ side
// table keyed by lua_State*, so it travels with the state and cannot be lost.
constexpr const char* kBudgetKey = "footie.budget";

struct BudgetState {
    int limit = 0;
    bool tripped = false;
};

BudgetState* budgetOf(lua_State* L) {
    lua_getfield(L, LUA_REGISTRYINDEX, kBudgetKey);
    auto* budget = static_cast<BudgetState*>(lua_touserdata(L, -1));
    lua_pop(L, 1);
    return budget;
}

void countHook(lua_State* L, lua_Debug*) {
    BudgetState* budget = budgetOf(L);
    if (budget) budget->tripped = true;
    // Clearing the hook matters: the error below unwinds through Lua, and a hook
    // that fires again mid-unwind turns one overrun into a confusing cascade.
    lua_sethook(L, nullptr, 0, 0);
    luaL_error(L, "instruction budget exceeded");
}

// The error handler installed under every protected call. Runs *before* the stack
// unwinds, which is the only moment a traceback can still be taken.
int tracebackHandler(lua_State* L) {
    const char* message = lua_tostring(L, 1);
    luaL_traceback(L, L, message ? message : "(non-string error)", 1);
    return 1;
}

// Removes one field from the table on the stack top.
void removeField(lua_State* L, const char* field) {
    lua_pushnil(L);
    lua_setfield(L, -2, field);
}

int noopCollectGarbage(lua_State* L) {
    // Shimmed rather than removed: mods call collectgarbage("count") for
    // diagnostics, and erroring on it would be gratuitous. The host owns when
    // collection actually happens (DESIGN.md 6.6).
    const char* option = luaL_optstring(L, 1, "collect");
    if (std::strcmp(option, "count") == 0) {
        lua_pushnumber(L, 0.0);
        return 1;
    }
    lua_pushinteger(L, 0);
    return 1;
}

}  // namespace

// Tracks every byte the state holds, and refuses to grow past the quota. Lua
// treats a null return as a normal out-of-memory, so a mod that blows its quota
// raises an ordinary Lua error rather than taking the process down.
struct LuaVm::Allocator {
    std::size_t used = 0;
    std::size_t limit = 0;

    static void* alloc(void* ud, void* ptr, std::size_t osize, std::size_t nsize) {
        auto* self = static_cast<Allocator*>(ud);

        if (nsize == 0) {
            self->used -= ptr ? osize : 0;
            std::free(ptr);
            return nullptr;
        }

        const std::size_t previous = ptr ? osize : 0;
        if (self->used - previous + nsize > self->limit) return nullptr;

        void* fresh = std::realloc(ptr, nsize);
        if (!fresh) return nullptr;
        self->used = self->used - previous + nsize;
        return fresh;
    }
};

LuaVm::LuaVm() = default;

LuaVm::~LuaVm() { close(); }

bool LuaVm::open(const VmLimits& limits) {
    close();
    limits_ = limits;

    allocator_ = std::make_unique<Allocator>();
    allocator_->limit = limits.memoryBytes;

    state_ = lua_newstate(&Allocator::alloc, allocator_.get());
    if (!state_) {
        allocator_.reset();
        return false;
    }

    // Budget state is owned by the registry so the hook can find it from any
    // coroutine of this state.
    auto* budget = static_cast<BudgetState*>(lua_newuserdatauv(state_, sizeof(BudgetState), 0));
    new (budget) BudgetState{};
    lua_setfield(state_, LUA_REGISTRYINDEX, kBudgetKey);

    installSandbox();
    return true;
}

void LuaVm::close() {
    if (state_) {
        lua_close(state_);
        state_ = nullptr;
    }
    allocator_.reset();
}

void LuaVm::installSandbox() {
    lua_State* L = state_;

    // Opened individually. luaL_openlibs would bring in io, os, debug and
    // package, and a blocklist applied afterwards is one Lua release away from
    // being incomplete.
    static const luaL_Reg kSafeLibs[] = {
        {LUA_GNAME, luaopen_base},       {LUA_TABLIBNAME, luaopen_table},
        {LUA_STRLIBNAME, luaopen_string}, {LUA_MATHLIBNAME, luaopen_math},
        {LUA_UTF8LIBNAME, luaopen_utf8}, {LUA_COLIBNAME, luaopen_coroutine},
    };
    for (const luaL_Reg& lib : kSafeLibs) {
        luaL_requiref(L, lib.name, lib.func, 1);
        lua_pop(L, 1);
    }

    // Base library: every route back to the filesystem or to arbitrary bytecode.
    // `load` matters as much as `dofile` — string.dump is gone, but a crafted
    // bytecode string handed to load is a straight path out of the sandbox.
    lua_pushglobaltable(L);
    for (const char* name : {"dofile", "loadfile", "load", "loadstring", "require", "print"}) {
        removeField(L, name);
    }
    lua_pushcfunction(L, noopCollectGarbage);
    lua_setfield(L, -2, "collectgarbage");
    lua_pop(L, 1);

    // string.dump produces bytecode, and the Lua bytecode verifier is not a
    // security boundary.
    lua_getglobal(L, LUA_STRLIBNAME);
    removeField(L, "dump");
    lua_pop(L, 1);

    // math.random would be a second, unsynchronised source of randomness inside a
    // deterministic tick. strikers.rng replaces it with a seeded substream.
    lua_getglobal(L, LUA_MATHLIBNAME);
    removeField(L, "random");
    removeField(L, "randomseed");

    // The trigonometry goes too, replaced by the engine's own. Lua's math library
    // is a thin wrapper over the C library, and the C library's answers differ
    // between machines: glibc 2.39 and 2.43 disagree about atan2 on one input in
    // six. A mod that turned a projectile to face its velocity would desync a match
    // between two players on different distributions, and the mod would be correct
    // — which is the worst kind of bug to hand somebody.
    //
    // Doubles in, doubles out, to keep Lua's number type, but the answer comes from
    // the same approximations the simulation uses.
    const auto install = [L](const char* name, lua_CFunction fn) {
        lua_pushcfunction(L, fn);
        lua_setfield(L, -2, name);
    };
    install("sin", [](lua_State* s) {
        lua_pushnumber(s, detSin(static_cast<float>(luaL_checknumber(s, 1))));
        return 1;
    });
    install("cos", [](lua_State* s) {
        lua_pushnumber(s, detCos(static_cast<float>(luaL_checknumber(s, 1))));
        return 1;
    });
    install("asin", [](lua_State* s) {
        lua_pushnumber(s, detAsin(static_cast<float>(luaL_checknumber(s, 1))));
        return 1;
    });
    install("acos", [](lua_State* s) {
        lua_pushnumber(s, detAcos(static_cast<float>(luaL_checknumber(s, 1))));
        return 1;
    });
    install("atan", [](lua_State* s) {
        // Lua's atan takes an optional second argument and is really atan2.
        const auto y = static_cast<float>(luaL_checknumber(s, 1));
        const auto x = static_cast<float>(luaL_optnumber(s, 2, 1.0));
        lua_pushnumber(s, detAtan2(y, x));
        return 1;
    });
    // tan, exp and log have no deterministic replacement yet, and a mod reaching
    // for one would be a desync nobody could see. Removed rather than left as a
    // trap; strikers.rng and the trigonometry above cover what content has needed.
    removeField(L, "tan");
    removeField(L, "exp");
    removeField(L, "log");
    lua_pop(L, 1);

    // Nothing should be able to reach the C registry or another state's internals.
    lua_pushnil(L);
    lua_setglobal(L, "package");

    // _G points at the globals table, which is the sandbox itself; leaving it is
    // fine and mods rely on it, but the loaded-modules table must not be reachable.
    lua_pushnil(L);
    lua_setglobal(L, "arg");
}

void LuaVm::resetBudget() {
    if (!state_) return;
    BudgetState* budget = budgetOf(state_);
    if (!budget) return;
    budget->limit = limits_.instructionBudget;
    budget->tripped = false;
    if (limits_.instructionBudget > 0) {
        lua_sethook(state_, countHook, LUA_MASKCOUNT, limits_.instructionBudget);
    } else {
        lua_sethook(state_, nullptr, 0, 0);
    }
}

void LuaVm::stepGc() {
    if (state_) lua_gc(state_, LUA_GCSTEP, limits_.gcStepKb);
}

std::size_t LuaVm::bytesInUse() const { return allocator_ ? allocator_->used : 0; }

VmResult LuaVm::callProtected(int argCount) {
    lua_State* L = state_;
    if (!L) return {VmError::Runtime, "vm is closed"};

    // The handler goes *below* the function and its arguments, which is what
    // lua_pcall's msgh index means.
    const int handlerIndex = lua_gettop(L) - argCount;
    lua_pushcfunction(L, tracebackHandler);
    lua_insert(L, handlerIndex);

    const int status = lua_pcall(L, argCount, 0, handlerIndex);
    lua_remove(L, handlerIndex);

    if (status == LUA_OK) return {};

    BudgetState* budget = budgetOf(L);
    const bool overran = budget && budget->tripped;
    if (budget) budget->tripped = false;

    std::string message = lua_tostring(L, -1) ? lua_tostring(L, -1) : "unknown error";
    lua_pop(L, 1);

    if (overran) return {VmError::BudgetExceeded, std::move(message)};
    if (status == LUA_ERRMEM) return {VmError::OutOfMemory, std::move(message)};
    return {VmError::Runtime, std::move(message)};
}

VmResult LuaVm::run(const std::string& source, const std::string& chunkName) {
    lua_State* L = state_;
    if (!L) return {VmError::Runtime, "vm is closed"};

    resetBudget();

    // "t" only: text chunks. Loading binary chunks would accept precompiled
    // bytecode, which bypasses every restriction above.
    const int loadStatus =
        luaL_loadbufferx(L, source.data(), source.size(), chunkName.c_str(), "t");
    if (loadStatus != LUA_OK) {
        std::string message = lua_tostring(L, -1) ? lua_tostring(L, -1) : "load failed";
        lua_pop(L, 1);
        return {loadStatus == LUA_ERRMEM ? VmError::OutOfMemory : VmError::Runtime,
                std::move(message)};
    }

    return callProtected(0);
}

}  // namespace fb
