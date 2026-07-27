#pragma once

// Installs the world-facing API onto a mod's VM. Split from the host so the two
// halves — machinery and surface — can be read separately.

namespace fb {

struct Mod;
class World;

struct WorldApiContext {
    // A pointer to the host's world pointer, not the world: the host outlives any
    // one match, and a mod that captured a dangling World& would find out during
    // the next kickoff.
    World** world = nullptr;
};

void installWorldApi(Mod& mod, WorldApiContext context);

}  // namespace fb
