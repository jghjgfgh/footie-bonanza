#include "footie/render/renderer.h"

#include <cmath>

#include <raylib.h>
#include <rlgl.h>

#include "footie/core/log.h"

namespace fb {
namespace {

constexpr Color kPitchGreen{34, 108, 52, 255};
constexpr Color kPitchStripe{40, 120, 60, 255};
constexpr Color kLineWhite{225, 235, 225, 255};
constexpr Color kFenceBlue{70, 130, 200, 140};
constexpr Color kTeamA{220, 70, 60, 255};
constexpr Color kTeamB{60, 110, 220, 255};
constexpr Color kNeutral{200, 200, 200, 255};

Vector3 toRay(Vec3 v) { return Vector3{v.x, v.y, v.z}; }

Color teamColor(TeamId team) {
    switch (team) {
        case 0: return kTeamA;
        case 1: return kTeamB;
        default: return kNeutral;
    }
}

}  // namespace

bool Renderer::init(int width, int height, const char* title) {
    SetConfigFlags(FLAG_MSAA_4X_HINT | FLAG_WINDOW_RESIZABLE);
    InitWindow(width, height, title);
    if (!IsWindowReady()) {
        logError("failed to create window");
        return false;
    }

    // The simulation is decoupled from the render rate, so the renderer is free
    // to run as fast as the display allows; the fixed-timestep loop absorbs the
    // difference (DESIGN.md 3.1).
    SetTargetFPS(0);
    initialised_ = true;
    logInfo("window {}x{} created", width, height);
    return true;
}

void Renderer::shutdown() {
    if (!initialised_) return;
    CloseWindow();
    initialised_ = false;
}

bool Renderer::shouldClose() const { return WindowShouldClose(); }

void Renderer::drawArena(const ArenaDesc& arena) {
    const float halfX = arena.halfExtents.x;
    const float halfZ = arena.halfExtents.z;
    const float fenceHeight = arena.halfExtents.y;

    DrawPlane(Vector3{0.0f, 0.0f, 0.0f}, Vector2{halfX * 2.0f, halfZ * 2.0f}, kPitchGreen);

    // Mowing stripes: cheap, but they give the interpolation something to read
    // motion against, which matters when judging whether the loop is smooth.
    constexpr int kStripes = 10;
    const float stripeWidth = (halfX * 2.0f) / static_cast<float>(kStripes);
    for (int i = 0; i < kStripes; i += 2) {
        const float x = -halfX + stripeWidth * (static_cast<float>(i) + 0.5f);
        DrawPlane(Vector3{x, 0.01f, 0.0f}, Vector2{stripeWidth, halfZ * 2.0f}, kPitchStripe);
    }

    // Halfway line and centre circle.
    DrawCubeV(Vector3{0.0f, 0.02f, 0.0f}, Vector3{0.2f, 0.01f, halfZ * 2.0f}, kLineWhite);
    DrawCircle3D(Vector3{0.0f, 0.02f, 0.0f}, 4.0f, Vector3{1.0f, 0.0f, 0.0f}, 90.0f, kLineWhite);

    // Goal mouths, drawn as markers only — no goal logic exists until Phase 4.
    constexpr float kGoalHalfWidth = 4.0f;
    for (const float side : {-1.0f, 1.0f}) {
        const float x = side * halfX;
        DrawCubeV(Vector3{x, 1.5f, 0.0f}, Vector3{0.3f, 3.0f, kGoalHalfWidth * 2.0f},
                  Color{240, 240, 240, 90});
    }

    // The electrified fence. Phase 3 gives it slam detection; Phase 7 makes the
    // shock itself first-party mod content.
    //
    // The camera-side segment is omitted: on a fixed side-on view it sits
    // between the camera and the entire pitch, and even at low alpha it washes
    // out the near half. Hiding the near wall is what the fixed-camera arena
    // sports do. F1 draws it anyway, for checking fence collision visually.
    rlDisableBackfaceCulling();
    DrawCubeV(Vector3{0.0f, fenceHeight * 0.5f, halfZ},
              Vector3{halfX * 2.0f, fenceHeight, 0.15f}, kFenceBlue);
    for (const float side : {-1.0f, 1.0f}) {
        DrawCubeV(Vector3{side * halfX, fenceHeight * 0.5f, 0.0f},
                  Vector3{0.15f, fenceHeight, halfZ * 2.0f}, kFenceBlue);
    }
    if (showNearFence_) {
        DrawCubeV(Vector3{0.0f, fenceHeight * 0.5f, -halfZ},
                  Vector3{halfX * 2.0f, fenceHeight, 0.15f}, Color{70, 130, 200, 70});
    }
    rlEnableBackfaceCulling();

    // Outline the full volume so the near boundary is still readable even with
    // its wall hidden.
    DrawCubeWiresV(Vector3{0.0f, fenceHeight * 0.5f, 0.0f},
                   Vector3{halfX * 2.0f, fenceHeight, halfZ * 2.0f}, Color{120, 180, 240, 200});
}

void Renderer::drawEntities(const World& world, float alpha) {
    world.snapshots.interpolate(alpha, interpolated_);

    for (const EntitySnapshot& e : interpolated_) {
        const Color color = teamColor(e.team);
        const float radius = 0.5f;
        const float height = 1.8f;

        switch (e.kind) {
            case RenderKind::Ball:
                DrawSphere(toRay(e.pos + Vec3{0.0f, 0.22f, 0.0f}), 0.22f, RAYWHITE);
                break;

            case RenderKind::Character:
            case RenderKind::DebugCapsule: {
                const Vec3 base = e.pos + Vec3{0.0f, radius, 0.0f};
                const Vec3 top = e.pos + Vec3{0.0f, height - radius, 0.0f};
                DrawCapsule(toRay(base), toRay(top), radius, 12, 8, color);
                DrawCapsuleWires(toRay(base), toRay(top), radius, 12, 8,
                                 Color{20, 20, 20, 120});

                // Facing marker: without it, rotation interpolation is invisible
                // on a capsule and yaw bugs go unnoticed.
                const float yaw = 2.0f * std::atan2(e.rot.y, e.rot.w);
                const Vec3 forward{std::sin(yaw), 0.0f, std::cos(yaw)};
                DrawLine3D(toRay(e.pos + Vec3{0.0f, 0.05f, 0.0f}),
                           toRay(e.pos + forward * 1.2f + Vec3{0.0f, 0.05f, 0.0f}), YELLOW);
                break;
            }

            default:
                DrawCube(toRay(e.pos), 0.6f, 0.6f, 0.6f, color);
                break;
        }

        // Blob shadow: a flat capsule reads as floating without one.
        DrawCircle3D(toRay(Vec3{e.pos.x, 0.03f, e.pos.z}), radius * 1.1f,
                     Vector3{1.0f, 0.0f, 0.0f}, 90.0f, Color{0, 0, 0, 90});
    }
}

void Renderer::drawDebugOverlay(const World& world, const RenderStats& stats) {
    // F3 overlay (DESIGN.md 7.3). Phase 2 grows this into the tuning inspector
    // that drives ball-feel iteration.
    int y = 10;
    const auto line = [&](const char* text) {
        DrawText(text, 10, y, 18, RAYWHITE);
        y += 20;
    };

    DrawRectangle(4, 4, 330, 152, Color{0, 0, 0, 140});
    line(TextFormat("fps %d   frame %.2f ms", GetFPS(), GetFrameTime() * 1000.0f));
    line(TextFormat("tick %llu   alpha %.3f", static_cast<unsigned long long>(world.tick),
                    static_cast<double>(stats.alpha)));
    line(TextFormat("sim ticks this frame %d%s", stats.simTicksThisFrame,
                    stats.clamped ? "  (CLAMPED)" : ""));
    line(TextFormat("entities drawn %d", stats.entitiesDrawn));
    line(TextFormat("state hash %016llx",
                    static_cast<unsigned long long>(world.stateHash())));
    line(TextFormat("F1 near fence [%s]   ESC quit", showNearFence_ ? "on" : "off"));
}

void Renderer::drawFrame(const World& world, float alpha, const RenderStats& stats) {
    if (IsKeyPressed(KEY_F1)) showNearFence_ = !showNearFence_;

    const float pitchRad = camera_.pitchDegrees * (kPi / 180.0f);

    Camera3D cam{};
    // Side-on: the camera sits off the pitch's long side and never yaws, so the
    // playfield reads left-to-right the way Strikers framed it.
    cam.position = Vector3{camera_.target.x,
                           camera_.target.y + camera_.height,
                           camera_.target.z - camera_.distance * std::cos(pitchRad)};
    cam.target = toRay(camera_.target);
    cam.up = Vector3{0.0f, 1.0f, 0.0f};
    cam.fovy = camera_.fovY;
    cam.projection = CAMERA_PERSPECTIVE;

    BeginDrawing();
    ClearBackground(Color{18, 22, 28, 255});

    BeginMode3D(cam);
    drawArena(world.arena);
    drawEntities(world, alpha);
    EndMode3D();

    RenderStats withCount = stats;
    withCount.entitiesDrawn = static_cast<int>(interpolated_.size());
    drawDebugOverlay(world, withCount);

    EndDrawing();
}

}  // namespace fb
