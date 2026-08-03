#pragma once

// The presentation layer.
//
// Reads a SimSnapshot and the drained event queue; writes nothing back. That
// one-way flow (DESIGN.md 3.2) is why simulation and rendering can run at
// different rates, why the simulation builds headless, and why juice can never
// alter a match outcome.

#include <cstdint>
#include <string>
#include <unordered_map>

#include "footie/anim/skinned_model.h"
#include "footie/render/menu.h"
#include "footie/render/particles.h"
#include "footie/render/typography.h"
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

    // Where the camera is looking, and how far back it sits. Both are smoothed
    // toward their targets rather than snapped: an unsmoothed camera on a ball
    // that changes hands every second is unwatchable.
    Vec3 target{0.0f, 0.0f, 0.0f};
    float distance = 34.0f;

    // Fraction of margin kept around the framed actors, so nothing important
    // sits flush against the screen edge.
    float margin = 1.25f;

    // Zoom range. The lower bound stops the camera ending up inside the play on
    // a tight scramble; the upper bound stops it retreating so far that
    // characters become specks.
    float minDistance = 22.0f;
    float maxDistance = 46.0f;

    // Critically damped smoothing, expressed as the time to close most of the
    // gap. Position tracks faster than zoom, because a camera that lags the ball
    // reads as broken while a zoom that lags reads as deliberate.
    float positionSmoothing = 0.18f;
    float zoomSmoothing = 0.45f;

    // Seconds of ball velocity to lead by, so a shot does not outrun the frame.
    float lookAhead = 0.35f;
};

struct RenderStats {
    int entitiesDrawn = 0;
    float alpha = 0.0f;
    int simTicksThisFrame = 0;
    bool clamped = false;
    int tuningReloads = 0;

    // Online status, drawn as a connection indicator. Empty means a local match and
    // nothing is drawn at all — a permanent "offline" badge on a couch game is
    // noise. `netStalling` is the state the design insists on making visible: the
    // simulation waiting for input rather than mispredicting further, which without
    // an indicator reads as the game having frozen (DESIGN.md 3.7).
    std::string netText;
    bool netStalling = false;

    // The online numbers for the debug overlay (DESIGN.md 3.7: connection
    // quality and a rollback meter in debug builds). Filled only when a session
    // is live; `online` gates the whole block so a couch match draws none of it.
    struct NetDebug {
        bool online = false;
        int roundTripMs = -1;
        int frameAdvantage = 0;
        int ticksGivenBack = 0;
        // The meter proper: how many ticks of re-simulation the last second cost.
        // The cumulative totals say a session was rough; the rate says it is rough
        // *now*, which is the thing worth glancing at mid-match.
        int rolledBackPerSecond = 0;
        int deepestRollback = 0;
        int stalls = 0;
        Tick confirmedBehind = 0;   // how far the sim runs ahead of certainty
    };
    NetDebug net;
};

class Renderer {
public:
    bool init(int width, int height, const char* title);

    // Loads fonts from an assets directory. Missing files fall back to raylib's
    // built-in face, which is ugly but legible enough to say what went wrong.
    bool loadFonts(const std::string& assetsDirectory) { return type_.load(assetsDirectory); }

    const Typography& type() const { return type_; }

    // Loads the character model from an assets directory. Optional: without it the
    // game draws capsules, which is exactly what it did before there was a model.
    bool loadCharacterModel(const std::string& assetsDirectory);
    void shutdown();

    bool shouldClose() const;

    // `alpha` is the interpolation factor from the fixed-timestep loop.
    void drawFrame(const World& world, float alpha, const RenderStats& stats);

    MatchCamera& camera() { return camera_; }

    // The menu is drawn inside drawFrame, over the HUD, rather than in a second
    // BeginDrawing pair — that would present the buffer twice a frame. Pointed at
    // rather than owned: what is paused is the application's business.
    void setPauseMenu(const PauseMenu* menu) { menu_ = menu; }

    // A mod's fx.play made visible: the effect name picks a colour and a size,
    // the burst happens at the position the mod gave. Placeholder-grade on
    // purpose — the point is that using an item visibly does something.
    void modFxBurst(const std::string& path, Vec3 at, const JuiceTuning& juice);

    // The controls panel prints what the keys currently are, so it needs to see
    // them. Non-owning; the device layer outlives the renderer's frame.
    void setBindings(const Bindings* bindings) { bindings_ = bindings; }

    // Subscribes the juice systems to the presentation lane. Called once after
    // the world exists; nothing here can write simulation state (DESIGN.md 5.2).
    void subscribeJuice(World& world);

    // How fast wall-clock time should feed the fixed-timestep accumulator this
    // frame. Slow motion lives in the outer loop, never in the simulation: it
    // stretches how long a tick takes in real time without altering the tick
    // sequence, which is why it cannot desync a replay (DESIGN.md 3.1).
    double timeScale() const;

    // Steps the debug time scale to the next setting and returns it, for the log
    // line: a 10% world with no feedback looks like the game has hung.
    float cycleDebugTimeScale();
    float debugTimeScale() const;

private:
    void drawArena(const ArenaDesc& arena);
    void drawEntities(const World& world, float alpha);
    void drawDebugOverlay(const World& world, const RenderStats& stats);
    void drawBallDebug(const World& world);
    void drawMatchHud(const World& world);
    void drawNetworkStatus(const RenderStats& stats);
    void drawSuperMeter(const World& world);

    // Trauma-based shake: accumulate, square it, decay. Squaring makes small
    // knocks subtle and big ones violent, and accumulating means overlapping
    // events compose instead of one cancelling the other (DESIGN.md 5.2).
    float trauma_ = 0.0f;

    // Debris. Presentation-only, and fed from the same drained event queue as the
    // rest of the juice.
    ParticleSystem particles_;

    // The Super Strike meter, mirrored presentation-side.
    //
    // Two things need it that the live component cannot provide. A click has to
    // *confirm* itself — the band lighting up is how the player learns where the
    // target was — and the meter closes on the tick of the second click, so
    // without an afterglow the result is gone before anyone reads it. Both are
    // pure presentation: sim state is copied out, never written back.
    struct SuperMeterView {
        bool valid = false;
        float cursor = 0.0f;
        int clicks = 0;
        float clickAt[2]{};
        float accuracy[2]{};
        std::uint8_t grades[2]{};   // SuperMeterResult, kept raw to spare this header
        bool fired = false;           // a super shot actually left the boot
        float holdRemaining = 0.0f;   // afterglow once the meter itself is gone
        float flashRemaining = 0.0f;  // band light-up on the newest click
    };
    SuperMeterView superView_;

    // Banner for the off-ball tackle penalty: with no referee, the game itself
    // has to say that a challenge just cost you something.
    float offBallAwardShownFor_ = 0.0f;
    TeamId offBallAwardTeam_ = kTeamNone;

    // Slow-motion, as remaining real seconds and how deep the dip goes.
    float slowMoRemaining_ = 0.0f;
    float slowMoScale_ = 1.0f;

    // A held-down slow motion for practising timing (F8 cycles). Separate from the
    // juice slow-mo above because it is a debug instrument rather than emphasis:
    // it persists until changed, and it composes with the juice dip rather than
    // being overwritten by the next goal. Like all time scaling this lives in the
    // outer loop, so it changes how much real time feeds the accumulator and can
    // never affect the simulation itself (DESIGN.md 3.1).
    int debugTimeScaleIndex_ = 0;
    // Flash overlay for impacts and goals. Stored as plain bytes rather than a
    // raylib Color so this header stays free of raylib, which keeps it usable
    // from anywhere that only wants the interface.
    float flashRemaining_ = 0.0f;
    std::uint8_t flashR_ = 255;
    std::uint8_t flashG_ = 255;
    std::uint8_t flashB_ = 255;

    // Characters, when a model is available. Falls back to capsules when it is
    // not: a missing asset should cost you looks, not a game.
    SkinnedModel characterModel_;
    Typography type_;
    const PauseMenu* menu_ = nullptr;
    const Bindings* bindings_ = nullptr;

    // Gait phase per character, advanced by how far they actually moved. Keyed by
    // entity id and living entirely on this side — the simulation neither knows
    // nor cares what phase a leg is at.
    struct GaitState {
        float phase = 0.0f;
        Vec3 lastPos{};
        bool seen = false;

        // Which pose they are in and which they are coming out of, so a state
        // change blends instead of cutting.
        PoseKind kind = PoseKind::Locomotion;
        PoseKind previousKind = PoseKind::Locomotion;
        float blend = 1.0f;
    };
    std::unordered_map<EntityId, GaitState> gaits_;

    MatchCamera camera_;
    std::vector<EntitySnapshot> interpolated_;
    std::vector<Vec3> framed_;   // points the camera must keep on screen
    bool initialised_ = false;
    bool showNearFence_ = false;  // hidden by default; it occludes the pitch
    bool showDebug_ = true;       // on during Phase 2: this is the tuning instrument
    bool showControls_ = false;   // long enough to cover a third of the pitch (F2)
};

}  // namespace fb
