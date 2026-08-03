#include "footie/render/renderer.h"

#include <algorithm>
#include <filesystem>
#include <cmath>
#include <iterator>

#include <raylib.h>
#include <rlgl.h>

#include "footie/core/log.h"
#include "footie/core/super_meter.h"
#include "footie/sim/ball_trajectory.h"
#include "footie/sim/rules.h"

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

const char* ballModeName(BallMode mode) {
    switch (mode) {
        case BallMode::Free:         return "Free";
        case BallMode::Carried:      return "Carried";
        case BallMode::PassInFlight: return "PassInFlight";
        case BallMode::ShotInFlight: return "ShotInFlight";
    }
    return "?";
}

Color teamColor(TeamId team) {
    switch (team) {
        case 0: return kTeamA;
        case 1: return kTeamB;
        default: return kNeutral;
    }
}

}  // namespace

namespace {

// Held slow-motion settings, cycled with F8. 10% is the one that makes a Super
// Strike meter practisable; 5% is there for reading a single frame of a tackle.
constexpr float kDebugTimeScales[] = {1.0f, 0.5f, 0.25f, 0.1f, 0.05f};

}  // namespace

float Renderer::debugTimeScale() const {
    return kDebugTimeScales[debugTimeScaleIndex_];
}

float Renderer::cycleDebugTimeScale() {
    debugTimeScaleIndex_ =
        (debugTimeScaleIndex_ + 1) % static_cast<int>(std::size(kDebugTimeScales));
    return debugTimeScale();
}

double Renderer::timeScale() const {
    // The two compose: a goal still gets its dip while the world is held at 10%,
    // rather than the dip cancelling the setting or the other way round.
    const double juice = slowMoRemaining_ > 0.0f ? static_cast<double>(slowMoScale_) : 1.0;
    return juice * static_cast<double>(debugTimeScale());
}

void Renderer::subscribeJuice(World& world) {
    // Presentation lane only. The simulation has already decided what happened;
    // this decides how it feels, and cannot alter the outcome.
    //
    // Every number comes from world.tuning.juice, read when the event arrives
    // rather than captured now, so editing tuning/juice.lua mid-match changes the
    // next tackle — which was the whole reason for moving them out of here.
    World* w = &world;

    world.bus.subscribePresentation<OnTackle>([this, w](const OnTackle& e) {
        if (!e.hit) return;
        const JuiceTuning& j = w->tuning.juice;
        trauma_ = std::min(1.0f, trauma_ + j.traumaTackle);

        const entt::entity victim = World::fromId(e.victim);
        if (!w->registry.valid(victim)) return;
        const Vec3 at = w->registry.get<CTransform>(victim).pos;

        // Dust thrown away from the tackler, so a challenge has a direction.
        Vec3 away{0.0f, 1.0f, 0.0f};
        const entt::entity tackler = World::fromId(e.tackler);
        if (w->registry.valid(tackler)) {
            const Vec3 delta = at - w->registry.get<CTransform>(tackler).pos;
            away = Vec3{delta.x, 1.2f, delta.z};
        }
        particles_.burst(ParticleKind::Dust, Vec3{at.x, 0.1f, at.z},
                         e.kind == TackleKind::Slide ? j.dustPerSlide : j.dustPerTackle, j, away);
    });
    world.bus.subscribePresentation<OnKnockdown>([this, w](const OnKnockdown& e) {
        const JuiceTuning& j = w->tuning.juice;
        trauma_ = std::min(1.0f, trauma_ + j.traumaKnockdown);

        const entt::entity victim = World::fromId(e.victim);
        if (!w->registry.valid(victim)) return;
        const Vec3 at = w->registry.get<CTransform>(victim).pos;
        particles_.burst(ParticleKind::Dust, Vec3{at.x, 0.1f, at.z}, j.dustPerTackle / 2, j);
    });
    world.bus.subscribePresentation<OnFenceSlam>([this, w](const OnFenceSlam& e) {
        // The biggest hit in the game gets the biggest shake, and the only sparks.
        const JuiceTuning& j = w->tuning.juice;
        trauma_ = std::min(1.0f, trauma_ + j.traumaFenceSlam);

        const entt::entity victim = World::fromId(e.victim);
        if (!w->registry.valid(victim)) return;
        const Vec3 at = w->registry.get<CTransform>(victim).pos;

        // Sparks come back off whichever wall they hit, which is the nearer one.
        const Vec3 half = w->arena.halfExtents;
        Vec3 inward{0.0f, 0.6f, 0.0f};
        if (std::abs(std::abs(at.x) - half.x) < std::abs(std::abs(at.z) - half.z)) {
            inward.x = at.x > 0.0f ? -1.0f : 1.0f;
        } else {
            inward.z = at.z > 0.0f ? -1.0f : 1.0f;
        }
        particles_.burst(ParticleKind::Spark, Vec3{at.x, 1.0f, at.z}, j.sparksPerFenceSlam, j,
                         inward);
    });
    // Slow motion on the shots that are meant to feel like events. Deliberately
    // not on ordinary passes or taps, or it stops reading as emphasis.
    world.bus.subscribePresentation<OnShot>([this, w](const OnShot& e) {
        const JuiceTuning& j = w->tuning.juice;
        if (e.kind == ShotKind::Super) {
            slowMoRemaining_ = j.superSlowMoSeconds;
            slowMoScale_ = j.superSlowMoScale;
        } else if (e.kind == ShotKind::OneTimer && e.perfect) {
            slowMoRemaining_ = j.perfectShotSlowMoSeconds;
            slowMoScale_ = j.perfectShotSlowMoScale;
        } else if (e.kind == ShotKind::Charged && e.charge > 0.75f) {
            slowMoRemaining_ = j.chargedShotSlowMoSeconds;
            slowMoScale_ = j.chargedShotSlowMoScale;
        }
    });
    world.bus.subscribePresentation<OnGoal>([this, w](const OnGoal&) {
        const JuiceTuning& j = w->tuning.juice;
        trauma_ = j.traumaGoal;
        flashRemaining_ = j.goalFlashSeconds;
        flashR_ = 255; flashG_ = 240; flashB_ = 190;
        // A goal ends the phase anyway, so the dip is pure punctuation.
        slowMoRemaining_ = j.goalSlowMoSeconds;
        slowMoScale_ = j.goalSlowMoScale;

        // Confetti over the pitch, falling. Bursting it at the goalmouths put it
        // at the edges of a camera that frames the play, where nobody saw it.
        particles_.burst(ParticleKind::Confetti, Vec3{0.0f, 7.0f, 0.0f}, j.confettiPerGoal, j);
    });
    world.bus.subscribePresentation<OnSave>([this, w](const OnSave&) {
        trauma_ = std::min(1.0f, trauma_ + w->tuning.juice.traumaSave);
    });
    world.bus.subscribePresentation<OnParry>([this, w](const OnParry&) {
        trauma_ = std::min(1.0f, trauma_ + w->tuning.juice.traumaSave);
    });
    world.bus.subscribePresentation<OnHitstop>([this, w](const OnHitstop&) {
        // Paired with the sim-side freeze so the two land together.
        flashRemaining_ = w->tuning.juice.hitstopFlashSeconds;
        flashR_ = 255; flashG_ = 255; flashB_ = 255;
    });
    world.bus.subscribePresentation<OnOffBallTackle>([this](const OnOffBallTackle& e) {
        // The player needs to know they just funded the opposition, since there
        // is no referee to tell them.
        offBallAwardTeam_ = e.awardedTeam;
        offBallAwardShownFor_ = 1.6f;
    });
}

bool Renderer::init(int width, int height, const char* title) {
    // Hidden by default: the list is long enough to cover a third of the pitch,
    // and once there is a real match to watch that matters more than
    // discoverability. The stats overlay carries an "F2 controls" hint, and the
    // README has the full table.
    showControls_ = false;
    (void)height;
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
    // Everything GPU-side goes first, while there is still a context. Anything
    // released after CloseWindow is released into nothing, and raylib's unload
    // calls do not check.
    type_.unload();
    characterModel_.unload();
    particles_.clear();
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
    // Far wall (-Z) and the two ends.
    DrawCubeV(Vector3{0.0f, fenceHeight * 0.5f, -halfZ},
              Vector3{halfX * 2.0f, fenceHeight, 0.15f}, kFenceBlue);
    for (const float side : {-1.0f, 1.0f}) {
        DrawCubeV(Vector3{side * halfX, fenceHeight * 0.5f, 0.0f},
                  Vector3{0.15f, fenceHeight, halfZ * 2.0f}, kFenceBlue);
    }
    // The near wall (+Z) is the camera-side one.
    if (showNearFence_) {
        DrawCubeV(Vector3{0.0f, fenceHeight * 0.5f, halfZ},
                  Vector3{halfX * 2.0f, fenceHeight, 0.15f}, Color{70, 130, 200, 70});
    }
    rlEnableBackfaceCulling();

    // Outline the full volume so the near boundary is still readable even with
    // its wall hidden.
    DrawCubeWiresV(Vector3{0.0f, fenceHeight * 0.5f, 0.0f},
                   Vector3{halfX * 2.0f, fenceHeight, halfZ * 2.0f}, Color{120, 180, 240, 200});
}

bool Renderer::loadCharacterModel(const std::string& assetsDirectory) {
    const std::filesystem::path assets(assetsDirectory);
    return characterModel_.load((assets / "characters" / "test_human.glb").string(),
                                (assets / "characters" / "skeleton.ozz").string());
}

namespace {

// Twenty simulation states, nine poses. The mapping lives here rather than in the
// animation layer because this is the boundary that knows both: the snapshot
// carries the character state as a plain byte precisely so engine/anim never has
// to include the simulation's FSM (DESIGN.md 5.3).
PoseKind poseKindFor(std::uint8_t rawState) {
    switch (static_cast<CharState>(rawState)) {
        case CharState::Stunned:
        case CharState::KnockedDown:
        case CharState::FenceSlammed: return PoseKind::Down;
        case CharState::GetUp:        return PoseKind::Rising;
        case CharState::SlideTackle:  return PoseKind::Slide;
        case CharState::TackleHeavy:
        case CharState::Dodge:        return PoseKind::Lunge;
        case CharState::Charge:
        case CharState::SuperWindup:
        case CharState::SuperMeter:   return PoseKind::WindUp;
        case CharState::Pass:
        case CharState::Lob:
        case CharState::Shoot:        return PoseKind::Kick;
        case CharState::Trapping:
        case CharState::Receiving:
        case CharState::Recover:      return PoseKind::Braced;
        case CharState::Celebrate:    return PoseKind::Celebrate;
        default:                      return PoseKind::Locomotion;
    }
}

}  // namespace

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
                const float yaw = 2.0f * std::atan2(e.rot.y, e.rot.w);
                bool drewModel = false;

                // Markers sit above the head, so they have to come down with it.
                // A crown hanging at standing height over a body lying flat reads
                // as a detached halo, which is worse than no crown at all.
                const PoseKind poseKind = poseKindFor(e.charState);
                const float markerLift =
                    poseKind == PoseKind::Down    ? 0.22f
                    : poseKind == PoseKind::Rising ? 0.55f
                    : poseKind == PoseKind::Slide  ? 0.5f
                                                   : 1.0f;

                if (characterModel_.ready() && e.kind == RenderKind::Character) {
                    // Gait is advanced by distance covered rather than by time, so
                    // legs move at the speed the character actually moves and stop
                    // when it stops. Cheap, and it is the difference between a walk
                    // and an ice rink.
                    GaitState& gait = gaits_[e.id];
                    float speed = 0.0f;
                    if (gait.seen) {
                        const Vec3 delta = e.pos - gait.lastPos;
                        const float travelled = length(Vec3{delta.x, 0.0f, delta.z});
                        speed = travelled / std::max(1e-4f, GetFrameTime());
                        gait.phase += travelled * 0.55f;
                        gait.phase -= std::floor(gait.phase);
                    }
                    gait.lastPos = e.pos;
                    gait.seen = true;

                    // Blend into the new pose rather than snapping to it. A hard
                    // cut between standing and prone reads as a rendering glitch;
                    // the same cut with an eighth of a second of blend reads as
                    // falling over.
                    const PoseKind kind = poseKindFor(e.charState);
                    if (kind != gait.kind) {
                        gait.previousKind = gait.kind;
                        gait.kind = kind;
                        gait.blend = 0.0f;
                    }
                    gait.blend = std::min(1.0f, gait.blend + GetFrameTime() / 0.13f);

                    PoseInput pose;
                    pose.speed = speed;
                    pose.phase = gait.phase;
                    pose.kind = gait.kind;
                    pose.previousKind = gait.previousKind;
                    pose.blend = gait.blend;
                    // Ticks, not seconds, is what the snapshot carries — the poses
                    // that are progressions need to know where they are in a state
                    // and deriving it here would drift under rollback.
                    pose.stateSeconds = static_cast<float>(e.charStateTicks) / 60.0f;

                    characterModel_.pose(pose);
                    // The source rig is a unit tall; the simulation's characters are
                    // 1.8m, and the two have to agree or feet leave the ground.
                    const float scale = height / std::max(0.01f, characterModel_.sourceHeight());
                    characterModel_.draw(e.pos, yaw, scale, color.r, color.g, color.b);
                    drewModel = true;
                }

                if (!drewModel) {
                    const Vec3 base = e.pos + Vec3{0.0f, radius, 0.0f};
                    const Vec3 top = e.pos + Vec3{0.0f, height - radius, 0.0f};
                    DrawCapsule(toRay(base), toRay(top), radius, 12, 8, color);
                    DrawCapsuleWires(toRay(base), toRay(top), radius, 12, 8,
                                     Color{20, 20, 20, 120});
                }

                // Facing marker. Redundant once a model is facing where it runs, so
                // it is kept for the capsule fallback only — on a capsule, rotation
                // is otherwise invisible and yaw bugs go unnoticed.
                if (!drewModel) {
                    const Vec3 forward{std::sin(yaw), 0.0f, std::cos(yaw)};
                    DrawLine3D(toRay(e.pos + Vec3{0.0f, 0.05f, 0.0f}),
                               toRay(e.pos + forward * 1.2f + Vec3{0.0f, 0.05f, 0.0f}), YELLOW);
                }

                // An active status wears its colour: a pulsing ring underfoot and
                // a drift of particles. The engine draws the same aura for every
                // status — which one it is stays the content's business, told
                // through the colour it declared when it applied the status.
                if (e.auraColor != 0) {
                    const Color aura{static_cast<unsigned char>(e.auraColor >> 16),
                                     static_cast<unsigned char>(e.auraColor >> 8),
                                     static_cast<unsigned char>(e.auraColor), 230};
                    const float time = static_cast<float>(GetTime());
                    const float pulse = 0.55f + 0.10f * std::sin(time * 6.0f);
                    DrawCircle3D(toRay(Vec3{e.pos.x, 0.06f, e.pos.z}), pulse,
                                 Vector3{1.0f, 0.0f, 0.0f}, 90.0f, aura);
                    DrawCircle3D(toRay(Vec3{e.pos.x, 0.10f, e.pos.z}), pulse * 0.65f,
                                 Vector3{1.0f, 0.0f, 0.0f}, 90.0f,
                                 Color{aura.r, aura.g, aura.b, 150});
                    // A trickle, not a burst: phase-offset per entity so a crowd
                    // of statuses does not strobe in unison.
                    if (std::fmod(time * 4.0f + static_cast<float>(e.id % 16u) * 0.37f, 1.0f) <
                        0.06f) {
                        particles_.burstColored(e.pos + Vec3{0.0f, 1.1f, 0.0f}, 2, aura.r,
                                                aura.g, aura.b, world.tuning.juice);
                    }
                }


                // Captains: who they are decides who can Super Strike and who
                // gets the Perfect Pass bonus, so it has to be readable at a
                // glance. Deliberately unlike the control marker (a ground ring
                // plus one pip) — this is a floating crown of spikes above the
                // head, which survives capsules overlapping and does not change
                // when control switches.
                if (e.has(SnapshotFlag::Captain)) {
                    const Color gold{255, 205, 70, 255};
                    // Slow spin, presentation-only: motion is what separates it
                    // from a static pip in peripheral vision.
                    const float spin = static_cast<float>(GetTime()) * 1.1f;
                    const float crownY = (height + 0.34f) * markerLift;
                    constexpr int kSpikes = 6;
                    constexpr float kCrownRadius = 0.40f;
                    for (int i = 0; i < kSpikes; ++i) {
                        const float a = spin + 2.0f * kPi * static_cast<float>(i) /
                                                        static_cast<float>(kSpikes);
                        const Vec3 at = e.pos + Vec3{std::cos(a) * kCrownRadius, crownY,
                                                     std::sin(a) * kCrownRadius};
                        DrawSphere(toRay(at), 0.11f, gold);
                        DrawLine3D(toRay(at), toRay(at + Vec3{0.0f, 0.26f, 0.0f}), gold);
                    }
                    // The band the spikes sit on, so the crown reads as one
                    // object rather than five dots.
                    for (const float band : {kCrownRadius, kCrownRadius - 0.04f}) {
                        DrawCircle3D(toRay(e.pos + Vec3{0.0f, crownY, 0.0f}), band,
                                     Vector3{1.0f, 0.0f, 0.0f}, 90.0f, gold);
                    }
                    // And a gold ring around the feet, for when the crown is behind
                    // the goal frame or off the top of a tight viewport. On a
                    // capsule this used to be a wire outline of the body; a skinned
                    // model has no such convenient silhouette to trace.
                    DrawCircle3D(toRay(Vec3{e.pos.x, 0.05f, e.pos.z}), 0.75f,
                                 Vector3{1.0f, 0.0f, 0.0f}, 90.0f,
                                 Color{255, 205, 70, 150});
                }
                break;
            }

            case RenderKind::ItemPickup: {
                // Bobbing and spinning, because a static grey box on a green pitch
                // is scenery. Everything here is presentation-side time: the pickup
                // itself does not move, so this cannot desync anything.
                const float time = static_cast<float>(GetTime());
                const float bob = 0.25f + std::sin(time * 2.5f) * 0.12f;
                const Vector3 at = toRay(e.pos + Vec3{0.0f, bob, 0.0f});
                const Color shell = teamColor(e.team);

                rlPushMatrix();
                rlTranslatef(at.x, at.y, at.z);
                rlRotatef(time * 90.0f, 0.0f, 1.0f, 0.0f);
                DrawCube(Vector3{0, 0, 0}, 0.45f, 0.45f, 0.45f,
                         Color{shell.r, shell.g, shell.b, 220});
                DrawCubeWires(Vector3{0, 0, 0}, 0.47f, 0.47f, 0.47f, RAYWHITE);
                rlPopMatrix();

                // A ring on the ground: the cube floats, and without this it is
                // hard to tell where it actually is.
                DrawCircle3D(toRay(Vec3{e.pos.x, 0.04f, e.pos.z}), 0.55f,
                             Vector3{1.0f, 0.0f, 0.0f}, 90.0f,
                             Color{255, 255, 255, 120});
                break;
            }

            case RenderKind::Marker: {
                // The literal yellow pyramid the playtest asked for, slowly
                // turning, in whatever colour the mod declared.
                const Color color{static_cast<unsigned char>(e.auraColor >> 16),
                                  static_cast<unsigned char>(e.auraColor >> 8),
                                  static_cast<unsigned char>(e.auraColor), 235};
                const float time = static_cast<float>(GetTime());
                rlPushMatrix();
                rlTranslatef(e.pos.x, 0.02f, e.pos.z);
                rlRotatef(time * 60.0f, 0.0f, 1.0f, 0.0f);
                DrawCylinder(Vector3{0, 0, 0}, 0.0f, 0.3f, 0.55f, 4, color);
                rlPopMatrix();
                DrawCircle3D(toRay(Vec3{e.pos.x, 0.04f, e.pos.z}), 0.5f,
                             Vector3{1.0f, 0.0f, 0.0f}, 90.0f,
                             Color{color.r, color.g, color.b, 140});
                break;
            }

            case RenderKind::Hazard: {
                // A mod projectile: a sphere in the colour the spawn declared —
                // bombs black, orbs ice — falling back to the thrower's team
                // colour for spawns that never said.
                const Color body = e.auraColor != 0
                                       ? Color{static_cast<unsigned char>(e.auraColor >> 16),
                                               static_cast<unsigned char>(e.auraColor >> 8),
                                               static_cast<unsigned char>(e.auraColor), 255}
                                       : teamColor(e.team);
                DrawSphere(toRay(e.pos), 0.28f, body);
                DrawSphereWires(toRay(e.pos), 0.29f, 6, 8,
                                Color{255, 255, 255, 70});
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

void Renderer::drawSuperMeter(const World& world) {
    // The Super Strike meter (DESIGN.md 4.4). A timing minigame is unplayable
    // without it, so this is HUD rather than debug.
    //
    // Three things have to be legible: where to click, that a click registered
    // and how good it was, and what the two clicks added up to. The first
    // version had only a cursor and coloured bands, which left the player
    // guessing at all three.
    const SuperTuning& st = world.tuning.super;
    const float dt = GetFrameTime();

    // Mirror the live meter, or run down the afterglow once it has closed.
    const CSuperMeter* live = nullptr;
    for (auto [entity, meter, state] : world.registry.view<CSuperMeter, CCharState>().each()) {
        if (state.state != CharState::SuperMeter) continue;
        live = &meter;
        break;
    }

    if (live) {
        // Only the sweeping cursor is polled: everything that happened is known
        // from events, which is what makes the completed meter drawable at all.
        superView_.valid = true;
        superView_.cursor = live->cursor;
        superView_.holdRemaining = 0.9f;
    } else if (superView_.valid) {
        superView_.holdRemaining -= dt;
        if (superView_.holdRemaining <= 0.0f) {
            superView_ = SuperMeterView{};
            return;
        }
    } else {
        return;
    }
    superView_.flashRemaining = std::max(0.0f, superView_.flashRemaining - dt);

    const SuperMeterView& view = superView_;
    const bool finished = live == nullptr;

    const float width = static_cast<float>(GetScreenWidth());
    const float height = static_cast<float>(GetScreenHeight());
    const float barWidth = width * 0.5f;
    const float barX = (width - barWidth) * 0.5f;
    const float barY = height * 0.72f;
    const float barHeight = std::max(18.0f, height * 0.035f);

    const auto gradeColour = [](SuperMeterResult grade) {
        switch (grade) {
            case SuperMeterResult::Perfect: return Color{255, 230, 120, 255};
            case SuperMeterResult::Good:    return Color{90, 210, 90, 255};
            case SuperMeterResult::Ok:      return Color{215, 165, 55, 255};
            case SuperMeterResult::Fail:    break;
        }
        return Color{230, 90, 80, 255};
    };
    const auto gradeName = [](SuperMeterResult grade) {
        switch (grade) {
            case SuperMeterResult::Perfect: return "PERFECT";
            case SuperMeterResult::Good:    return "GOOD";
            case SuperMeterResult::Ok:      return "OK";
            case SuperMeterResult::Fail:    break;
        }
        return "MISS";
    };

    DrawRectangle(static_cast<int>(barX) - 4, static_cast<int>(barY) - 4,
                  static_cast<int>(barWidth) + 8, static_cast<int>(barHeight) + 8,
                  Color{10, 12, 16, 220});

    // Bands drawn widest first, so the tighter windows sit on top.
    const auto band = [&](float halfWidth, Color colour) {
        const float from = (0.5f - halfWidth) * barWidth;
        DrawRectangle(static_cast<int>(barX + from), static_cast<int>(barY),
                      static_cast<int>(halfWidth * 2.0f * barWidth),
                      static_cast<int>(barHeight), colour);
    };
    DrawRectangle(static_cast<int>(barX), static_cast<int>(barY), static_cast<int>(barWidth),
                  static_cast<int>(barHeight), Color{60, 30, 30, 235});
    band(st.okWindow, Color{160, 120, 40, 235});
    band(st.goodWindow, Color{70, 160, 70, 235});
    band(st.perfectWindow, Color{255, 230, 120, 255});

    // The target, called out rather than left to be inferred from the colours: a
    // pulsing outline around the gold, and a hairline through its centre. Without
    // this the honest question is "where am I supposed to hit?".
    const float pulse = 0.55f + 0.45f * std::sin(static_cast<float>(GetTime()) * 7.0f);
    const float perfectFrom = barX + (0.5f - st.perfectWindow) * barWidth;
    const float perfectWide = st.perfectWindow * 2.0f * barWidth;
    for (int inset = 0; inset < 2; ++inset) {
        DrawRectangleLines(static_cast<int>(perfectFrom) - 3 - inset,
                           static_cast<int>(barY) - 3 - inset,
                           static_cast<int>(perfectWide) + 6 + inset * 2,
                           static_cast<int>(barHeight) + 6 + inset * 2,
                           Color{255, 255, 255, static_cast<unsigned char>(70.0f + 120.0f * pulse)});
    }
    DrawRectangle(static_cast<int>(barX + barWidth * 0.5f), static_cast<int>(barY) - 8, 1,
                  static_cast<int>(barHeight) + 16, Color{255, 255, 255, 150});

    // The most recent click lights its band up, which is the confirmation that
    // the press was even registered.
    if (view.flashRemaining > 0.0f && view.clicks > 0) {
        const int index = view.clicks - 1;
        const auto grade = static_cast<SuperMeterResult>(view.grades[index]);
        const float strength = view.flashRemaining / 0.45f;
        const auto alpha = static_cast<unsigned char>(60.0f + 195.0f * strength);
        const float halfWidth = grade == SuperMeterResult::Perfect ? st.perfectWindow
                                : grade == SuperMeterResult::Good  ? st.goodWindow
                                : grade == SuperMeterResult::Ok    ? st.okWindow
                                                                   : 0.5f;
        Color lit = gradeColour(grade);
        lit.a = alpha;
        band(halfWidth, lit);
        // And a bloom outside the bar, so it reads even if the eye is on the
        // cursor rather than the band.
        DrawRectangleLines(static_cast<int>(barX) - 6 - static_cast<int>(6.0f * strength),
                           static_cast<int>(barY) - 6 - static_cast<int>(6.0f * strength),
                           static_cast<int>(barWidth) + 12 + static_cast<int>(12.0f * strength),
                           static_cast<int>(barHeight) + 12 + static_cast<int>(12.0f * strength),
                           Color{lit.r, lit.g, lit.b, alpha});
    }

    // Where each click actually landed, kept on screen for the rest of the
    // attempt. Being told "GOOD" without being shown where teaches nothing.
    for (int i = 0; i < view.clicks && i < 2; ++i) {
        const auto grade = static_cast<SuperMeterResult>(view.grades[i]);
        const float markX = barX + view.clickAt[i] * barWidth;
        const Color colour = gradeColour(grade);
        DrawRectangle(static_cast<int>(markX) - 1, static_cast<int>(barY) - 10, 3,
                      static_cast<int>(barHeight) + 20, colour);
        DrawTriangle(Vector2{markX, barY - 12.0f}, Vector2{markX - 6.0f, barY - 22.0f},
                     Vector2{markX + 6.0f, barY - 22.0f}, colour);
    }

    // The cursor, hidden once the attempt is over so it cannot be mistaken for a
    // third click still being available.
    if (!finished) {
        const float cursorX = barX + view.cursor * barWidth;
        DrawRectangle(static_cast<int>(cursorX) - 2, static_cast<int>(barY) - 6, 5,
                      static_cast<int>(barHeight) + 12, RAYWHITE);
    }

    const float scale = height >= 1300 ? 1.5f : (height >= 760 ? 1.0f : 0.75f);
    const float fontSize = 26.0f * scale;
    const auto centred = [&](const char* text, float y, float size, Color colour) {
        // Display face: this is read in a hurry, mid-cinematic.
        return type_.drawCentred(TypeFace::Display, text, y, size, colour).y;
    };

    // Instruction above the bar; result below it, so the two never fight for the
    // same line. Shown through the cinematic windup as well as the meter itself —
    // that is the moment to tell someone what is about to be asked of them, and a
    // bare bar with no cursor and no caption reads like a bug.
    if (!view.fired) {
        centred(TextFormat("SUPER STRIKE   stop the cursor in the GOLD   (click %d of 2)",
                           std::min(view.clicks + 1, 2)),
                barY - fontSize - 30.0f, fontSize, Color{255, 230, 150, 255});
    }

    float y = barY + barHeight + 14.0f;
    if (view.clicks > 0) {
        const char* first = gradeName(static_cast<SuperMeterResult>(view.grades[0]));
        if (view.clicks >= 2) {
            const char* second = gradeName(static_cast<SuperMeterResult>(view.grades[1]));
            y += centred(TextFormat("%s  +  %s", first, second), y, fontSize, RAYWHITE) + 6.0f;
        } else {
            y += centred(first, y, fontSize * 1.4f,
                         gradeColour(static_cast<SuperMeterResult>(view.grades[0]))) +
                 6.0f;
        }
    }

    // What the two clicks added up to, and what it leaves the keeper — computed
    // from the same functions the simulation used, so the number on screen is the
    // number that decided the shot.
    if (view.clicks >= 2) {
        const float quality = superStrikeQuality(view.accuracy[0], view.accuracy[1], view.clicks);
        const Color colour = quality >= 1.0f  ? Color{255, 230, 120, 255}
                             : quality > 0.0f ? RAYWHITE
                                              : Color{230, 90, 80, 255};
        const char* keeperText = quality >= 1.0f  ? "UNSAVABLE"
                                 : quality <= 0.0f ? "the keeper takes it"
                                                   : TextFormat("keeper chance x%.2f",
                                                                static_cast<double>(
                                                                    superSaveScale(st, quality)));
        centred(TextFormat("STRIKE QUALITY %d%%   -   %s",
                           static_cast<int>(quality * 100.0f + 0.5f), keeperText),
                y, fontSize, colour);
    } else if (finished && view.fired) {
        // Fewer than two clicks and the shot still went: the meter timed out. A
        // super that was cancelled (the ball taken mid-cinematic) never fired, and
        // says nothing rather than claiming a verdict it did not reach.
        centred("METER MISSED   -   the keeper takes it", y, fontSize,
                Color{230, 90, 80, 255});
    }
}

void Renderer::modFxBurst(const std::string& path, Vec3 at, const JuiceTuning& juice) {
    struct NamedFx {
        const char* needle;
        std::uint8_t r, g, b;
        int count;
    };
    static constexpr NamedFx kTable[] = {
        {"explosion", 255, 150, 60, 26},
        {"freeze", 130, 205, 255, 20},
        {"boost", 255, 215, 90, 14},
        {"trap", 255, 215, 60, 12},
    };
    for (const NamedFx& fx : kTable) {
        if (path.find(fx.needle) != std::string::npos) {
            particles_.burstColored(at + Vec3{0.0f, 0.4f, 0.0f}, fx.count, fx.r, fx.g, fx.b,
                                    juice);
            return;
        }
    }
    // An effect nobody mapped still shows as *something*: white, small, and a
    // reminder in the pipeline that a name needs a look.
    particles_.burstColored(at + Vec3{0.0f, 0.4f, 0.0f}, 10, 230, 230, 230, juice);
}

void Renderer::drawMatchHud(const World& world) {
    // Score, clock and phase. Immediate-mode, laid out from the viewport so it
    // scales with the window like the rest of the UI (DESIGN.md 5.4).
    const MatchState& match = world.match;
    if (match.phase == MatchPhase::Boot) return;  // practice scene: nothing to show

    const int viewport = GetScreenHeight();
    const float scale = viewport >= 1300 ? 1.5f : (viewport >= 760 ? 1.0f : 0.75f);
    const float size = 56.0f * scale;
    const float width = static_cast<float>(GetScreenWidth());

    const TickCount seconds = match.clockRemaining / 60u;
    const char* scoreText = TextFormat("%u  -  %u", match.score[0], match.score[1]);
    const char* clockText = TextFormat("%u:%02u", seconds / 60u, seconds % 60u);

    // Display face for both: a score and a clock are glanced at, never read.
    const Vector2 scoreSize = type_.measure(TypeFace::Display, scoreText, size);
    const Vector2 clockSize = type_.measure(TypeFace::Display, clockText, size * 0.6f);

    const float plateWidth = std::max(scoreSize.x, clockSize.x) + size * 1.1f;
    const float plateHeight = scoreSize.y + clockSize.y + size * 0.12f;
    const float plateX = (width - plateWidth) * 0.5f;

    DrawRectangle(static_cast<int>(plateX), 0, static_cast<int>(plateWidth),
                  static_cast<int>(plateHeight), Color{10, 12, 16, 210});
    DrawRectangleLines(static_cast<int>(plateX), 0, static_cast<int>(plateWidth),
                       static_cast<int>(plateHeight), Color{90, 110, 140, 180});

    type_.draw(TypeFace::Display, scoreText, Vector2{(width - scoreSize.x) * 0.5f, 0.0f}, size,
               RAYWHITE);
    type_.draw(TypeFace::Display, clockText,
               Vector2{(width - clockSize.x) * 0.5f, scoreSize.y - size * 0.06f}, size * 0.6f,
               Color{170, 200, 230, 255});

    // Both team pockets, on the HUD proper: yours in the bottom-left corner,
    // the opposition's bottom-right. Always drawn — an empty pocket shows a
    // dash rather than nothing, because a feature whose indicator only exists
    // while it is already working cannot be discovered by anyone. (The first
    // version showed the *controlled character's* pocket: with auto-switch
    // hopping control around and AI teammates collecting, it was blank all
    // match, which is exactly how the powerups got reported missing twice.)
    {
        const float rowSize = size * 0.5f;
        const float margin = size * 0.35f;

        // "Yours" is the first live human's team; a pure spectator match keeps
        // team 0 on the left.
        TeamId myTeam = 0;
        for (auto [entity, human, memberTeam] :
             world.registry.view<CHumanControlled, CTeam>().each()) {
            if (!human.aiDriven && memberTeam.team < 2) {
                myTeam = memberTeam.team;
                break;
            }
        }

        for (const bool mine : {true, false}) {
            const TeamId team = mine ? myTeam : static_cast<TeamId>(1 - myTeam);
            const ItemPocket& pocket = world.teamItems[team];
            std::string label;
            if (pocket.count == 0) {
                label = "-";
            } else {
                label = world.contentName(pocket.activeItem());
                if (const auto slash = label.rfind('/'); slash != std::string::npos) {
                    label.erase(0, slash + 1);
                }
                if (pocket.count > 1) label += TextFormat("  +%d", pocket.count - 1);
            }

            const Vector2 extent = type_.measure(TypeFace::Display, label.c_str(), rowSize);
            const float rowHeight = extent.y + rowSize * 0.35f;
            const float y =
                static_cast<float>(GetScreenHeight()) - margin - rowHeight;
            // An empty pocket's dash measures a few pixels; without a floor the
            // plate shrinks to a speck that reads as nothing at all.
            const float plateWidth = std::max(extent.x + rowSize * 1.2f, rowSize * 3.5f);
            const float x = mine ? margin
                                 : static_cast<float>(GetScreenWidth()) - margin - plateWidth;

            DrawRectangle(static_cast<int>(x), static_cast<int>(y),
                          static_cast<int>(plateWidth), static_cast<int>(rowHeight),
                          Color{10, 12, 16, 210});
            DrawRectangle(static_cast<int>(mine ? x : x + plateWidth - rowSize * 0.16f),
                          static_cast<int>(y), static_cast<int>(rowSize * 0.16f),
                          static_cast<int>(rowHeight), teamColor(team));
            type_.draw(TypeFace::Display, label.c_str(),
                       Vector2{x + rowSize * 0.55f, y + rowSize * 0.18f}, rowSize,
                       pocket.count == 0 ? Color{200, 210, 220, 150} : RAYWHITE);
        }
    }

    // Anything that is not live play gets said out loud, since the player is
    // otherwise left wondering why their input does nothing.
    const char* banner = nullptr;
    switch (match.phase) {
        case MatchPhase::MatchIntro:        banner = "GET READY"; break;
        case MatchPhase::Kickoff:
        case MatchPhase::GoldenGoalKickoff: banner = "KICKOFF  -  Q TO PICK YOUR PLAYER"; break;
        case MatchPhase::GoalScored:
        case MatchPhase::GoalCelebration:   banner = "GOAL!"; break;
        case MatchPhase::HalfTime:          banner = "HALF TIME"; break;
        case MatchPhase::MatchEnd:          banner = "FULL TIME  -  F6 TO RESTART"; break;
        default:
            if (match.period == MatchPeriod::Overtime) banner = "GOLDEN GOAL";
            break;
    }
    if (!banner) return;

    const float bannerSize = size * 0.9f;
    const Vector2 bannerExtent = type_.measure(TypeFace::Display, banner, bannerSize);
    const float bannerY = static_cast<float>(GetScreenHeight()) * 0.32f;
    DrawRectangle(0, static_cast<int>(bannerY - bannerSize * 0.12f), GetScreenWidth(),
                  static_cast<int>(bannerExtent.y + bannerSize * 0.24f), Color{10, 12, 16, 195});
    type_.drawCentred(TypeFace::Display, banner, bannerY, bannerSize,
                      Color{255, 230, 150, 255});
}

void Renderer::drawDebugOverlay(const World& world, const RenderStats& stats) {
    // The feel-iteration instrument (DESIGN.md 7.3). Ball mode, character state
    // and the live tuning reload count are exactly what you stare at while
    // tuning a pass, so they belong on screen rather than in a log.
    if (!showDebug_) {
        type_.drawShadowed(TypeFace::Ui, "F3 debug", Vector2{14.0f, 12.0f}, 20.0f,
                           Color{255, 255, 255, 130});
        return;
    }

    // Sized from the viewport rather than in fixed pixels: the same panel swallowed
    // most of the pitch at 1024x768 and looked thin at 2560 wide.
    const int viewport = GetScreenHeight();
    const float scale = viewport >= 1300 ? 1.4f : (viewport >= 760 ? 1.0f : 0.8f);
    const float kFontSize = 18.0f * scale;
    const float kLineHeight = kFontSize * 1.3f;
    const float kPadding = 10.0f * scale;

    // Collected first, drawn second, so the panel behind them can be sized from
    // what is actually there. It was a hardcoded ten lines, and the overlay has
    // grown past that twice — most recently to fourteen, with the last four
    // hanging off the bottom of their own background.
    struct OverlayLine {
        std::string text;
        Color colour;
    };
    std::vector<OverlayLine> lines;
    const auto line = [&](const char* text, Color color = RAYWHITE) {
        lines.push_back({text, color});
    };

    line(TextFormat("fps %d   frame %.2f ms", GetFPS(), GetFrameTime() * 1000.0f));
    line(TextFormat("tick %llu   alpha %.3f", static_cast<unsigned long long>(world.tick),
                    static_cast<double>(stats.alpha)));
    line(TextFormat("sim ticks this frame %d%s", stats.simTicksThisFrame,
                    stats.clamped ? "  (CLAMPED)" : ""));
    line(TextFormat("entities drawn %d   view %dx%d", stats.entitiesDrawn,
                    GetScreenWidth(), GetScreenHeight()));
    line(TextFormat("state hash %016llx",
                    static_cast<unsigned long long>(world.stateHash())));

    if (stats.net.online) {
        line(TextFormat("net ping %d ms   advantage %+d   given back %d",
                        stats.net.roundTripMs, stats.net.frameAdvantage,
                        stats.net.ticksGivenBack));
        // Amber once rollback is eating real time: thirty re-simulated ticks a
        // second is half the frame budget spent repeating itself.
        line(TextFormat("net rollback %d ticks/s   deepest %d   stalls %d   ahead %u",
                        stats.net.rolledBackPerSecond, stats.net.deepestRollback,
                        stats.net.stalls, stats.net.confirmedBehind),
             stats.net.rolledBackPerSecond > 30 ? Color{235, 180, 90, 255} : RAYWHITE);
    }

    if (world.registry.valid(world.ball)) {
        const auto& ball = world.registry.get<CBall>(world.ball);
        line(TextFormat("ball %s%s  carrier %s  traj %u/%u",
                        ballModeName(ball.mode), ball.perfect ? " [PERFECT]" : "",
                        ball.carrier == kNoEntity ? "-" : TextFormat("%u", ball.carrier),
                        ball.trajTick, ball.trajectory.flightTicks));
    }

    // Follow the first human-controlled character: while tuning, that is the
    // one whose state and charge you are reading.
    for (auto [entity, state, charge, human] :
         world.registry.view<CCharState, CChargeMeter, CHumanControlled>().each()) {
        line(TextFormat("p%d %s (%u)  charge %.2f%s", human.slot, charStateName(state.state),
                        state.ticksInState, static_cast<double>(charge.charge),
                        charge.charging ? " charging" : ""));
        const bool hitstopped = world.registry.all_of<CHitstop>(entity);
        const auto* stun = world.registry.try_get<CStun>(entity);
        if (hitstopped || stun) {
            line(TextFormat("contact  %s%s", hitstopped ? "HITSTOP " : "",
                            stun ? (stun->kind == StunKind::FenceSlam ? "FENCE SLAM"
                                    : stun->kind == StunKind::Knockdown ? "knocked down"
                                                                        : "stunned")
                                 : ""),
                 Color{255, 170, 120, 255});
        }
        {
            // Both team pockets, active item first. Team state now, so the line
            // no longer depends on which character the slot happens to control.
            const auto pocketText = [&](TeamId team) {
                const ItemPocket& pocket = world.teamItems[team];
                if (pocket.count == 0) return std::string{"-"};
                std::string text{world.contentName(pocket.activeItem())};
                for (int i = 1; i < pocket.count; ++i) {
                    const int slot = (pocket.active + i) % pocket.count;
                    text += " | ";
                    text += world.contentName(pocket.items[static_cast<std::size_t>(slot)]);
                }
                return text;
            };
            line(TextFormat("items  t0 [%s]  t1 [%s]  (E uses, T switches)",
                            pocketText(0).c_str(), pocketText(1).c_str()),
                 Color{255, 230, 150, 255});
        }

        static constexpr const char* kModeNames[] = {"off", "on-pass", "full"};
        line(TextFormat("auto-switch %s   (F4 cycles)",
                        kModeNames[static_cast<int>(world.humanSlots[
                            static_cast<std::size_t>(human.slot)].mode)]));
        break;
    }

    line(TextFormat("match %s  clock %u", matchPhaseName(world.match.phase),
                    world.match.clockRemaining / 60u));
    if (world.tuning.difficulty.levelCount == 0) {
        // Distinguishable from a level actually named something: with no levels
        // loaded, F7 has nothing to cycle and the AI is on built-in behaviour.
        line("AI difficulty: no levels loaded (tuning/difficulty.lua)",
             Color{255, 150, 130, 255});
    } else {
        line(TextFormat("AI difficulty %s  (%d/%d, F7 cycles)",
                        world.tuning.difficulty.name(world.aiDifficulty),
                        std::clamp(world.aiDifficulty, 0,
                                   world.tuning.difficulty.levelCount - 1) + 1,
                        world.tuning.difficulty.levelCount),
             world.aiDifficulty == 0 ? Color{150, 255, 170, 255} : RAYWHITE);
    }
    line(TextFormat("items owed  team0 %u  team1 %u",
                    world.pendingItemAwards[0], world.pendingItemAwards[1]));
    if (debugTimeScale() < 1.0f) {
        line(TextFormat("TIME x%.2f   (F8 cycles)", static_cast<double>(debugTimeScale())),
             Color{150, 220, 255, 255});
    }
    if (slowMoRemaining_ > 0.0f) {
        line(TextFormat("SLOW-MO x%.2f  (%.2fs)", static_cast<double>(slowMoScale_),
                        static_cast<double>(slowMoRemaining_)),
             Color{255, 210, 120, 255});
    }
    line(TextFormat("tuning reloads %d   particles %d", stats.tuningReloads,
                    particles_.liveCount()));
    line(TextFormat("F1 fence [%s]  F2 controls [%s]  F3 debug",
                    showNearFence_ ? "on" : "off", showControls_ ? "on" : "off"),
         Color{150, 200, 255, 255});

    if (offBallAwardShownFor_ > 0.0f) {
        offBallAwardShownFor_ -= GetFrameTime();
        const char* text = TextFormat("OFF-BALL TACKLE  -  ITEM TO TEAM %u", offBallAwardTeam_);
        const Vector2 size = type_.measure(TypeFace::UiBold, text, kFontSize);
        const float x = (static_cast<float>(GetScreenWidth()) - size.x) * 0.5f;
        DrawRectangle(static_cast<int>(x) - 14, 96, static_cast<int>(size.x) + 28,
                      static_cast<int>(size.y) + 16, Color{120, 30, 20, 220});
        type_.draw(TypeFace::UiBold, text, Vector2{x, 104.0f}, kFontSize,
                   Color{255, 220, 200, 255});
    }

    // Now the panel, sized to the lines it holds, and then the lines.
    {
        float widest = 0.0f;
        for (const OverlayLine& entry : lines) {
            widest = std::max(widest, type_.measure(TypeFace::Ui, entry.text.c_str(), kFontSize).x);
        }
        const float panelHeight =
            kLineHeight * static_cast<float>(lines.size()) + kPadding * 2.0f;
        DrawRectangle(0, 0, static_cast<int>(widest + kPadding * 2.0f),
                      static_cast<int>(panelHeight), Color{10, 12, 16, 205});
        DrawRectangleLines(0, 0, static_cast<int>(widest + kPadding * 2.0f),
                           static_cast<int>(panelHeight), Color{90, 110, 140, 180});

        float lineY = kPadding;
        for (const OverlayLine& entry : lines) {
            type_.drawShadowed(TypeFace::Ui, entry.text.c_str(), Vector2{kPadding, lineY},
                               kFontSize, entry.colour);
            lineY += kLineHeight;
        }
    }

    if (!showControls_) return;

    // Built from the live bindings, not from a table of strings. It was a table,
    // and the moment controls became rebindable that table started lying: rebind
    // Pass to G and this panel still said J.
    const Bindings& binds = bindings_ ? *bindings_ : Bindings{};

    // Three measured columns rather than space padding: the font is proportional,
    // so padding by character count lined nothing up — "shoot along ground" ran
    // straight into "Space".
    struct ControlRow {
        std::string label;
        std::string key;
        std::string pad;
        bool heading = false;
        bool note = false;
    };
    std::vector<ControlRow> controls;

    const auto row = [&](std::string label, std::string key, std::string padButton) {
        controls.push_back({std::move(label), std::move(key), std::move(padButton), false, false});
    };
    const auto note = [&](const char* text) {
        controls.push_back({text, "", "", false, true});
    };

    controls.push_back({"CONTROLS", "rebind in the pause menu", "", true, false});
    controls.push_back({"", "keyboard", "pad", true, false});

    row("move",
        keyName(binds.moveKeys[0]) + keyName(binds.moveKeys[2]) + keyName(binds.moveKeys[1]) +
            keyName(binds.moveKeys[3]),
        "L stick");

    struct Listed {
        Button action;
        const char* label;
        const char* note;
    };
    static const Listed kListed[] = {
        {Button::Sprint, "sprint", nullptr},
        {Button::Pass, "pass", nullptr},
        {Button::Lob, "lob pass", nullptr},
        {Button::Shoot, "shoot along ground", nullptr},
        {Button::LobShot, "shoot lofted (chip)", "captain at full charge = SUPER STRIKE"},
        {Button::Dodge, "dodge", nullptr},
        {Button::Tackle, "heavy tackle", "knocks them down, ball spills loose"},
        {Button::Slide, "slide tackle", "takes the ball, a miss floors you"},
        {Button::UseItem, "use item", nullptr},
        {Button::Switch, "switch player", nullptr},
        {Button::CallKeeper, "call keeper", nullptr},
    };
    for (const Listed& listed : kListed) {
        const int index = buttonIndex(listed.action);
        row(listed.label, keyName(binds.keys[static_cast<std::size_t>(index)]),
            padButtonName(binds.pads[static_cast<std::size_t>(index)]));
        if (listed.note) note(listed.note);
    }

    // The debug keys are not bindings and never will be: they are development
    // affordances, and a player who rebinds them has broken their own tools.
    controls.push_back({"", "", "", false, false});
    row("pause menu", "esc", "start");
    row("auto-switch mode", "F4", "");
    row("AI difficulty", "F7", "");
    row("slow the game down", "F8", "");
    row("reset ball / restart", "F5 / F6", "");

    float labelColumn = 0.0f;
    float keyColumn = 0.0f;
    float padColumn = 0.0f;
    for (const ControlRow& entry : controls) {
        labelColumn = std::max(labelColumn, type_.measure(TypeFace::Ui, entry.label.c_str(),
                                                          kFontSize).x);
        keyColumn = std::max(keyColumn, type_.measure(TypeFace::Ui, entry.key.c_str(),
                                                      kFontSize).x);
        padColumn = std::max(padColumn, type_.measure(TypeFace::Ui, entry.pad.c_str(),
                                                      kFontSize).x);
    }

    const float gap = kFontSize * 0.9f;
    const float controlsWidth = labelColumn + gap + keyColumn + gap + padColumn + kPadding * 2.0f;
    const float panelHeight = kLineHeight * static_cast<float>(controls.size()) + kPadding * 2.0f;
    const float panelY = static_cast<float>(GetScreenHeight()) - panelHeight - kPadding;

    DrawRectangle(0, static_cast<int>(panelY), static_cast<int>(controlsWidth),
                  static_cast<int>(panelHeight), Color{10, 12, 16, 205});
    DrawRectangleLines(0, static_cast<int>(panelY), static_cast<int>(controlsWidth),
                       static_cast<int>(panelHeight), Color{90, 110, 140, 180});

    float controlsY = panelY + kPadding;
    for (const ControlRow& entry : controls) {
        const Color colour = entry.heading ? Color{150, 200, 255, 255}
                             : entry.note  ? Color{170, 180, 200, 255}
                                           : RAYWHITE;
        // Notes are indented under the row they belong to and span the whole width;
        // everything else lands on its column.
        if (entry.note) {
            type_.drawShadowed(TypeFace::Ui, ("  " + entry.label).c_str(),
                               Vector2{kPadding, controlsY}, kFontSize * 0.92f, colour);
        } else {
            type_.drawShadowed(TypeFace::Ui, entry.label.c_str(), Vector2{kPadding, controlsY},
                               kFontSize, colour);
            type_.drawShadowed(TypeFace::Ui, entry.key.c_str(),
                               Vector2{kPadding + labelColumn + gap, controlsY}, kFontSize,
                               entry.heading ? colour : Color{150, 190, 235, 255});
            type_.drawShadowed(TypeFace::Ui, entry.pad.c_str(),
                               Vector2{kPadding + labelColumn + gap + keyColumn + gap, controlsY},
                               kFontSize, entry.heading ? colour : Color{150, 190, 235, 255});
        }
        controlsY += kLineHeight;
    }
}

void Renderer::drawBallDebug(const World& world) {
    if (!showDebug_ || !world.registry.valid(world.ball)) return;

    const auto& ball = world.registry.get<CBall>(world.ball);
    const auto& transform = world.registry.get<CTransform>(world.ball);

    // The solved trajectory, drawn as the path it will actually take. Seeing
    // where a pass is going is most of what makes passing tunable.
    if (ball.mode == BallMode::PassInFlight || ball.mode == BallMode::ShotInFlight) {
        Vec3 previous = evaluateTrajectory(ball.trajectory, 0);
        for (TickCount t = 1; t <= ball.trajectory.flightTicks; ++t) {
            const Vec3 point = evaluateTrajectory(ball.trajectory, t);
            DrawLine3D(toRay(previous), toRay(point),
                       ball.perfect ? Color{255, 210, 80, 255} : Color{120, 220, 255, 200});
            previous = point;
        }
        DrawSphereWires(toRay(ball.trajectory.end), 0.3f, 6, 6, Color{255, 120, 120, 200});
    }

    // Capture radii: the possession magnet is invisible otherwise, and its size
    // is one of the most sensitive feel values in the game.
    const float captureRadius = world.tuning.ball.captureRadius;
    for (auto [entity, characterTransform, window] :
         world.registry.view<CTransform, CPerfectWindow>().each()) {
        DrawCircle3D(toRay(Vec3{characterTransform.pos.x, 0.05f, characterTransform.pos.z}),
                     captureRadius, Vector3{1.0f, 0.0f, 0.0f}, 90.0f,
                     Color{255, 255, 255, 60});

        // An open perfect-pass window is the game telling the player "here" —
        // it needs to be visible even in a debug build.
        if (window.active && world.tick <= window.expiresTick) {
            DrawCircle3D(toRay(Vec3{characterTransform.pos.x, 0.08f, characterTransform.pos.z}),
                         captureRadius * 1.4f, Vector3{1.0f, 0.0f, 0.0f}, 90.0f,
                         Color{255, 210, 80, 220});
            DrawLine3D(toRay(characterTransform.pos + Vec3{0.0f, 2.0f, 0.0f}),
                       toRay(characterTransform.pos + Vec3{0.0f, 3.0f, 0.0f}),
                       Color{255, 210, 80, 255});
        }
    }

    DrawSphereWires(toRay(transform.pos), world.tuning.ball.radius * 1.05f, 6, 6,
                    Color{255, 255, 255, 90});

    // The keeper's smother zone. Carry the ball in here and you get flattened,
    // so it has to be visible — an invisible punish zone is just an unfair
    // surprise.
    for (auto [entity, keeperTransform, keeper] :
         world.registry.view<CTransform, CKeeper>().each()) {
        const float radius = world.tuning.keeper.smotherRadius;
        const Color danger = keeper.smotherCooldown > 0 ? Color{120, 120, 130, 110}
                                                        : Color{255, 90, 70, 190};
        DrawCircle3D(toRay(Vec3{keeperTransform.pos.x, 0.07f, keeperTransform.pos.z}), radius,
                     Vector3{1.0f, 0.0f, 0.0f}, 90.0f, danger);
        DrawCircle3D(toRay(Vec3{keeperTransform.pos.x, 0.07f, keeperTransform.pos.z}),
                     radius * 0.96f, Vector3{1.0f, 0.0f, 0.0f}, 90.0f, danger);
    }

    // Mark the character the player currently controls. With auto-switch moving
    // control on every pass, "which one am I?" is the first question the player
    // has, and a capsule looks like every other capsule.
    for (auto [entity, characterTransform, human] :
         world.registry.view<CTransform, CHumanControlled>().each()) {
        const Color marker = human.slot == 0 ? Color{255, 240, 120, 255}
                                             : Color{120, 255, 180, 255};
        for (const float radius : {0.62f, 0.68f}) {
            DrawCircle3D(toRay(Vec3{characterTransform.pos.x, 0.06f, characterTransform.pos.z}),
                         radius, Vector3{1.0f, 0.0f, 0.0f}, 90.0f, marker);
        }
        // A pip above the head, readable when players overlap — and lowered with
        // them when they are on the floor, for the same reason as the crown.
        const auto* state = world.registry.try_get<CCharState>(entity);
        const bool down = state && (state->state == CharState::KnockedDown ||
                                    state->state == CharState::Stunned ||
                                    state->state == CharState::FenceSlammed);
        DrawSphere(toRay(characterTransform.pos + Vec3{0.0f, down ? 0.5f : 2.25f, 0.0f}), 0.14f,
                   marker);
    }
}

void Renderer::drawFrame(const World& world, float alpha, const RenderStats& stats) {
    if (IsKeyPressed(KEY_F1)) showNearFence_ = !showNearFence_;
    if (IsKeyPressed(KEY_F2)) showControls_ = !showControls_;
    if (IsKeyPressed(KEY_F3)) showDebug_ = !showDebug_;

    // Camera settings come from tuning so framing can be judged by eye while
    // playing rather than by rebuilding.
    const CameraTuning& ct = world.tuning.camera;
    const float pitchRad = ct.pitchDegrees * (kPi / 180.0f);

    // Decayed in real time rather than per tick: these are presentation, so slow
    // motion should stretch them like everything else visual.
    const JuiceTuning& juice = world.tuning.juice;
    const float realDt = GetFrameTime();
    trauma_ = std::max(0.0f, trauma_ - realDt * juice.traumaDecayPerSecond);
    slowMoRemaining_ = std::max(0.0f, slowMoRemaining_ - realDt);
    flashRemaining_ = std::max(0.0f, flashRemaining_ - realDt);
    const float shake = trauma_ * trauma_;

    // --- framing ------------------------------------------------------------
    // Follow the play rather than showing the whole arena. The framing target is
    // a weighted centroid — the ball matters most, then whoever is carrying it,
    // then the players a human is controlling (DESIGN.md 5.1) — and the zoom
    // comes from how spread out those same points are, so a tight scramble gets
    // close and a counter-attack pulls back.
    const float viewportWidth = static_cast<float>(GetScreenWidth());
    const float viewportHeight = static_cast<float>(GetScreenHeight());
    const float aspect = viewportHeight > 0.0f ? viewportWidth / viewportHeight : 1.777f;

    const float tanVertical = std::tan(ct.fovY * 0.5f * (kPi / 180.0f));
    const float tanHorizontal = tanVertical * aspect;

    framed_.clear();
    Vec3 weightedSum{};
    float totalWeight = 0.0f;

    const auto frame = [&](Vec3 point, float weight) {
        framed_.push_back(point);
        weightedSum += point * weight;
        totalWeight += weight;
    };

    if (world.registry.valid(world.ball)) {
        const Vec3 ballPos = world.registry.get<CTransform>(world.ball).pos;
        Vec3 lead{};
        if (world.physics) {
            const auto& ball = world.registry.get<CBall>(world.ball);
            if (ball.body != kNoBody) lead = world.physics->bodyVelocity(ball.body);
        }
        // Lead the ball so a shot does not outrun the frame.
        frame(ballPos + lead * ct.lookAhead, 3.0f);

        const auto& ball = world.registry.get<CBall>(world.ball);
        const entt::entity carrier = World::fromId(ball.carrier);
        if (world.registry.valid(carrier)) {
            frame(world.registry.get<CTransform>(carrier).pos, 2.0f);
        }
    }
    for (auto [entity, transform, human] :
         world.registry.view<CTransform, CHumanControlled>().each()) {
        frame(transform.pos, 1.0f);
    }

    // Players near the ball are kept visible but pull the centre only slightly:
    // they are pass options, and a pass target you cannot see is not an option.
    if (world.registry.valid(world.ball)) {
        const Vec3 ballPos = world.registry.get<CTransform>(world.ball).pos;
        for (auto [entity, transform, team] : world.registry.view<CTransform, CTeam>().each()) {
            if (distance(transform.pos, ballPos) > ct.includePlayersWithin) continue;
            frame(transform.pos, 0.15f);
        }
    }

    if (totalWeight <= 0.0f) {
        // Nothing to follow (an empty scene): fall back to the pitch centre.
        frame(Vec3{}, 1.0f);
    }

    const Vec3 wantTarget = weightedSum / std::max(totalWeight, 0.001f);

    // Distance that keeps every framed point on screen, found by bisection over
    // the actual projection. A closed form has to assume the points are centred
    // on the look-at, and with a tilted camera they are not.
    const auto framesAll = [&](float d, Vec3 at) {
        const Vec3 position = at + Vec3{0.0f, d * std::sin(pitchRad), d * std::cos(pitchRad)};
        const Vec3 forward = normalized(at - position);
        const Vec3 right = normalized(cross(forward, Vec3{0.0f, 1.0f, 0.0f}));
        const Vec3 up = normalized(cross(right, forward));

        for (const Vec3& point : framed_) {
            const Vec3 toPoint = point - position;
            const float along = dot(toPoint, forward);
            if (along <= 0.1f) return false;
            if (std::abs(dot(toPoint, right)) * ct.margin > along * tanHorizontal) return false;
            if (std::abs(dot(toPoint, up)) * ct.margin > along * tanVertical) return false;
        }
        return true;
    };

    float near = ct.minDistance;
    float far = ct.maxDistance;
    if (!framesAll(far, wantTarget)) {
        near = far;  // even fully zoomed out cannot hold it; accept the cap
    } else {
        for (int i = 0; i < 20; ++i) {
            const float mid = (near + far) * 0.5f;
            if (framesAll(mid, wantTarget)) {
                far = mid;
            } else {
                near = mid;
            }
        }
    }
    const float wantDistance = clampf(far, ct.minDistance, ct.maxDistance);

    // Exponential smoothing toward both targets, framerate independent so the
    // camera behaves the same at 30 and 240fps.
    const float dt = std::min(GetFrameTime(), 0.1f);
    const auto approach = [&](float current, float want, float smoothing) {
        const float rate = 1.0f - std::exp(-dt / std::max(smoothing, 0.001f));
        return current + (want - current) * rate;
    };
    camera_.target = Vec3{approach(camera_.target.x, wantTarget.x, ct.positionSmoothing), 0.0f,
                          approach(camera_.target.z, wantTarget.z, ct.positionSmoothing)};
    camera_.distance = approach(camera_.distance, wantDistance, ct.zoomSmoothing);

    // Keep the view inside the arena, or the camera drifts off the end of the
    // pitch when play reaches a corner and shows mostly empty space.
    const Vec3 arenaHalf = world.arena.halfExtents;
    camera_.target.x = clampf(camera_.target.x, -arenaHalf.x * ct.targetClampX,
                              arenaHalf.x * ct.targetClampX);
    camera_.target.z = clampf(camera_.target.z, -arenaHalf.z * ct.targetClampZ,
                              arenaHalf.z * ct.targetClampZ);

    const float fitDistance = camera_.distance;

    Camera3D cam{};
    // Side-on: the camera sits off the pitch's long side and never yaws, so the
    // playfield reads left-to-right the way Strikers framed it.
    //
    // It must stay on the +Z side. Looking along -Z is what makes world +X
    // appear on screen-right, which is the convention stickToWorld() encodes and
    // which the goal sides assume (team 0 attacks +X, i.e. the right-hand goal).
    // Flipping the camera to -Z silently inverts left/right for the player.
    cam.position = Vector3{camera_.target.x,
                           camera_.target.y + fitDistance * std::sin(pitchRad),
                           camera_.target.z + fitDistance * std::cos(pitchRad)};
    if (shake > 0.0f) {
        // Deterministic-looking wobble from the frame clock; presentation-only,
        // so it deliberately does not draw from the simulation's RNG.
        const float t = static_cast<float>(GetTime());
        const float amplitude = shake * juice.shakeMaxOffset;
        cam.position.x += std::sin(t * 47.0f) * amplitude;
        cam.position.y += std::sin(t * 61.0f) * amplitude * 0.6f;
    }

    cam.target = toRay(camera_.target);
    cam.up = Vector3{0.0f, 1.0f, 0.0f};
    cam.fovy = ct.fovY;
    cam.projection = CAMERA_PERSPECTIVE;

    BeginDrawing();
    ClearBackground(Color{18, 22, 28, 255});

    BeginMode3D(cam);
    drawArena(world.arena);
    drawEntities(world, alpha);

    // After the characters, so debris sits in front of them rather than being
    // hidden inside a body, and before the HUD, which is 2D and comes later.
    particles_.update(realDt, juice);
    particles_.draw();
    drawBallDebug(world);
    EndMode3D();

    // Impact flash, under the HUD so it never washes out the score.
    if (flashRemaining_ > 0.0f) {
        const float strength = clampf(flashRemaining_ * 3.0f, 0.0f, 1.0f);
        DrawRectangle(0, 0, GetScreenWidth(), GetScreenHeight(),
                      Color{flashR_, flashG_, flashB_,
                            static_cast<unsigned char>(70.0f * strength)});
    }

    // The HUD is hidden behind the menu rather than dimmed with it: a kickoff
    // banner reading through a list of keybinds is unreadable for both.
    const bool menuOpen = menu_ && menu_->isOpen();
    if (!menuOpen) {
        drawMatchHud(world);
        drawSuperMeter(world);
    }

    RenderStats withCount = stats;
    withCount.entitiesDrawn = static_cast<int>(interpolated_.size());
    drawDebugOverlay(world, withCount);
    drawNetworkStatus(withCount);

    // Last, so it covers the HUD as well as the pitch, and inside this frame
    // rather than a second one.
    if (menu_) menu_->draw(type_);

    EndDrawing();
}

void Renderer::drawNetworkStatus(const RenderStats& stats) {
    if (stats.netText.empty()) return;

    const float scale = static_cast<float>(GetScreenHeight()) / 720.0f;
    const float size = 20.0f * scale;
    const Vector2 extent = type_.measure(TypeFace::Ui, stats.netText.c_str(), size);
    const float pad = 10.0f * scale;
    const float x = static_cast<float>(GetScreenWidth()) - extent.x - pad * 2.0f - 12.0f * scale;
    const float y = 12.0f * scale;

    // Amber while waiting on the network, so a stall reads as "the connection",
    // not as the game having locked up. Everything else about a stall is invisible
    // by design: the simulation simply does not advance.
    const Color background = stats.netStalling ? Color{120, 70, 20, 200} : Color{20, 26, 38, 170};
    const Color foreground = stats.netStalling ? Color{255, 205, 130, 255}
                                               : Color{175, 195, 220, 255};
    DrawRectangleRounded(Rectangle{x, y, extent.x + pad * 2.0f, extent.y + pad}, 0.35f, 6,
                         background);
    type_.draw(TypeFace::Ui, stats.netText.c_str(), Vector2{x + pad, y + pad * 0.4f}, size,
               foreground);
}

}  // namespace fb
