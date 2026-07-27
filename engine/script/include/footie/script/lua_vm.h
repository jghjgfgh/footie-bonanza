#pragma once

// One sandboxed Lua VM per mod (DESIGN.md 6.6).
//
// One `lua_State` each rather than shared environments inside one state. It costs
// memory and forces cross-mod data to be copied, and it buys the three things that
// make a mod system survivable: a memory quota that is actually enforced (the
// allocator is per state), a mod that can be destroyed outright without picking
// through shared GC state, and budgets that cannot be gamed by leaving work in
// another mod's tables.
//
// The sandbox is subtractive from a *minimal* base: only the libraries a mod needs
// are opened at all, and the few dangerous members of those are then removed. The
// alternative — open everything and blocklist — fails the first time Lua grows a
// new escape hatch.

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

struct lua_State;

namespace fb {

// What a VM is allowed to consume before the host intervenes.
struct VmLimits {
    // Hard ceiling on the allocator. A mod that asks for more gets a normal Lua
    // out-of-memory error, which its own pcall boundary turns into a strike.
    std::size_t memoryBytes = 64u * 1024u * 1024u;

    // Instructions per callback batch, per tick. The count hook fires an error
    // into the running callback; the host suspends the mod (DESIGN.md 6.6).
    int instructionBudget = 200000;

    // Bytes of GC work to step per tick, keeping collection off the critical path
    // instead of letting it land as an occasional spike inside a tick.
    int gcStepKb = 8;
};

// Why a call failed, so the host can tell "your mod is broken" from "your mod is
// too slow" — they carry different consequences.
enum class VmError {
    None,
    Runtime,        // the mod raised, or hit a Lua error
    OutOfMemory,
    BudgetExceeded, // the instruction hook fired
};

struct VmResult {
    VmError error = VmError::None;
    std::string message;  // includes a traceback for Runtime errors

    explicit operator bool() const { return error == VmError::None; }
};

class LuaVm {
public:
    LuaVm();
    ~LuaVm();

    LuaVm(const LuaVm&) = delete;
    LuaVm& operator=(const LuaVm&) = delete;

    // Creates the state and installs the sandbox. False if the state could not be
    // created at all (only an allocation failure this early).
    bool open(const VmLimits& limits);
    void close();

    bool isOpen() const { return state_ != nullptr; }
    lua_State* state() { return state_; }

    // Runs a chunk under the sandbox with the budget hook armed, catching errors
    // and producing a traceback. `chunkName` is what appears in error messages,
    // so it should be the path a modder would recognise.
    VmResult run(const std::string& source, const std::string& chunkName);

    // Calls a function already on the stack top (popped), with `argCount`
    // arguments beneath it, under the same protection as run().
    VmResult callProtected(int argCount);

    // Arms the instruction budget for one batch of work. Called by the host at the
    // start of each tick's callbacks so a mod cannot spread an unbounded loop
    // across several callbacks in the same tick.
    void resetBudget();

    // A slice of garbage collection, sized by the limits.
    void stepGc();

    std::size_t bytesInUse() const;
    std::size_t memoryLimit() const { return limits_.memoryBytes; }

private:
    struct Allocator;

    void installSandbox();

    lua_State* state_ = nullptr;
    VmLimits limits_{};
    std::unique_ptr<Allocator> allocator_;
};

}  // namespace fb
