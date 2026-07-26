#pragma once

// The presentation layer.
//
// Reads a SimSnapshot and the drained event queue; writes nothing back. That
// one-way flow (DESIGN.md 3.2) is why simulation and rendering can run at
// different rates, why the simulation builds headless, and why juice can never
// alter a match outcome.

#include <vector>

#include "footie/core/event_bus.h"
#include "footie/core/snapshot.h"
#include "footie/sim/world.h"

namespace fb {

// Fixed angled side-on view (DESIGN.md 5.1). Phase 5 adds ball-weighted framing,
// spring-damped zoom and look-ahead.
//
// The distance is *derived* from the viewport rather than fixed. A fixed distance
// only frames correctly at one aspect ratio: at anything wider or narrower the
// pitch corners fall outside the frustum, and the player simply cannot see part
// of the playfield.
struct MatchCamera {
    float pitchDegrees = 36.0f;   // downward tilt
    float fovY = 45.0f;
    Vec3 target{0.0f, 0.0f, 0.0f};

    // Fraction of the arena's half-extent kept visible beyond the fence, so the
    // boards are not flush against the screen edge.
    float margin = 1.12f;

    // Never pull closer than this, so a very wide window does not end up inside
    // the pitch.
    float minDistance = 18.0f;
};

struct RenderStats {
    int entitiesDrawn = 0;
    float alpha = 0.0f;
    int simTicksThisFrame = 0;
    bool clamped = false;
    int tuningReloads = 0;
};

class Renderer {
public:
    bool init(int width, int height, const char* title);
    void shutdown();

    bool shouldClose() const;

    // `alpha` is the interpolation factor from the fixed-timestep loop.
    void drawFrame(const World& world, float alpha, const RenderStats& stats);

    MatchCamera& camera() { return camera_; }

    // Subscribes the juice systems to the presentation lane. Called once after
    // the world exists; nothing here can write simulation state (DESIGN.md 5.2).
    void subscribeJuice(World& world);

private:
    void drawArena(const ArenaDesc& arena);
    void drawEntities(const World& world, float alpha);
    void drawDebugOverlay(const World& world, const RenderStats& stats);
    void drawBallDebug(const World& world);
    void drawMatchHud(const World& world);

    // Trauma-based shake: accumulate, square it, decay. Squaring makes small
    // knocks subtle and big ones violent, and accumulating means overlapping
    // events compose instead of one cancelling the other (DESIGN.md 5.2).
    float trauma_ = 0.0f;

    // Banner for the off-ball tackle penalty: with no referee, the game itself
    // has to say that a challenge just cost you something.
    float offBallAwardShownFor_ = 0.0f;
    TeamId offBallAwardTeam_ = kTeamNone;

    MatchCamera camera_;
    std::vector<EntitySnapshot> interpolated_;
    bool initialised_ = false;
    bool showNearFence_ = false;  // hidden by default; it occludes the pitch
    bool showDebug_ = true;       // on during Phase 2: this is the tuning instrument
    bool showControls_ = true;    // bindings are not rebindable yet, so show them
};

}  // namespace fb
