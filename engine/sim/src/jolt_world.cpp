#include "footie/sim/jolt_world.h"

#include <Jolt/Jolt.h>

#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/StateRecorderImpl.h>
#include <Jolt/RegisterTypes.h>

#include <cstdarg>
#include <cstdio>
#include <unordered_map>
#include <vector>

#include "footie/core/log.h"
#include "footie/sim/world.h"

JPH_SUPPRESS_WARNINGS

namespace fb {
namespace {

JPH::Vec3 toJolt(Vec3 v) { return JPH::Vec3(v.x, v.y, v.z); }
Vec3 fromJolt(JPH::Vec3 v) { return Vec3{v.GetX(), v.GetY(), v.GetZ()}; }

// In a double-precision Jolt build RVec3 is a distinct type; in the
// single-precision build we use, it is an alias for Vec3 and a second overload
// would be a redefinition.
#ifdef JPH_DOUBLE_PRECISION
Vec3 fromJolt(JPH::RVec3 v) {
    return Vec3{static_cast<float>(v.GetX()), static_cast<float>(v.GetY()),
                static_cast<float>(v.GetZ())};
}
#endif

// Jolt's global state (allocator, factory, type registration) is process-wide,
// but tests construct and destroy many worlds. Refcount it rather than leaking
// or double-registering.
int g_joltRefCount = 0;

void traceImpl(const char* format, ...) {
    va_list list;
    va_start(list, format);
    char buffer[1024];
    std::vsnprintf(buffer, sizeof(buffer), format, list);
    va_end(list);
    logDebug("jolt: {}", buffer);
}

#ifdef JPH_ENABLE_ASSERTS
bool assertFailedImpl(const char* expression, const char* message, const char* file,
                      JPH::uint line) {
    logError("jolt assert: {}:{} ({}) {}", file, line, expression, message ? message : "");
    return true;
}
#endif

void acquireJolt() {
    if (g_joltRefCount++ > 0) return;
    JPH::RegisterDefaultAllocator();
    JPH::Trace = traceImpl;
    JPH_IF_ENABLE_ASSERTS(JPH::AssertFailed = assertFailedImpl;)
    JPH::Factory::sInstance = new JPH::Factory();
    JPH::RegisterTypes();
}

void releaseJolt() {
    if (--g_joltRefCount > 0) return;
    JPH::UnregisterTypes();
    delete JPH::Factory::sInstance;
    JPH::Factory::sInstance = nullptr;
}

namespace BroadPhaseLayers {
inline constexpr JPH::BroadPhaseLayer kStatic(0);
inline constexpr JPH::BroadPhaseLayer kMoving(1);
inline constexpr JPH::uint kCount = 2;
}  // namespace BroadPhaseLayers

class BroadPhaseLayerInterfaceImpl final : public JPH::BroadPhaseLayerInterface {
public:
    JPH::uint GetNumBroadPhaseLayers() const override { return BroadPhaseLayers::kCount; }

    JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer layer) const override {
        return layer == Layers::kStatic ? BroadPhaseLayers::kStatic : BroadPhaseLayers::kMoving;
    }

#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer layer) const override {
        return layer == BroadPhaseLayers::kStatic ? "static" : "moving";
    }
#endif
};

class ObjectVsBroadPhaseFilterImpl final : public JPH::ObjectVsBroadPhaseLayerFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer layer, JPH::BroadPhaseLayer broadPhase) const override {
        // Static geometry never needs testing against other static geometry.
        if (layer == Layers::kStatic) return broadPhase == BroadPhaseLayers::kMoving;
        return true;
    }
};

class ObjectLayerPairFilterImpl final : public JPH::ObjectLayerPairFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override {
        return a == Layers::kMoving || b == Layers::kMoving;
    }
};

// Excludes one body from a query. Used so a ball in flight ignores the player
// who released it.
class IgnoreBodyFilter final : public JPH::BodyFilter {
public:
    explicit IgnoreBodyFilter(JPH::BodyID ignore) : ignore_(ignore) {}
    bool ShouldCollide(const JPH::BodyID& id) const { return id != ignore_; }
    bool ShouldCollideLocked(const JPH::Body& body) const override {
        return body.GetID() != ignore_;
    }

private:
    JPH::BodyID ignore_;
};

}  // namespace

struct JoltWorld::Impl {
    // Sized for this game: 10 characters, a ball, a handful of items and
    // hazards, plus arena geometry. Jolt pre-allocates from these numbers.
    static constexpr JPH::uint kMaxBodies = 512;
    static constexpr JPH::uint kNumBodyMutexes = 0;  // 0 = Jolt picks a default
    static constexpr JPH::uint kMaxBodyPairs = 1024;
    static constexpr JPH::uint kMaxContactConstraints = 512;

    BroadPhaseLayerInterfaceImpl broadPhaseLayers;
    ObjectVsBroadPhaseFilterImpl objectVsBroadPhase;
    ObjectLayerPairFilterImpl objectLayerPairs;

    JPH::PhysicsSystem physics;
    JPH::TempAllocatorImpl tempAllocator{8 * 1024 * 1024};
    // Single-threaded on purpose: Jolt is deterministic across runs with a
    // fixed thread count, but a single thread removes the question entirely and
    // this simulation is far too small to need the parallelism.
    JPH::JobSystemSingleThreaded jobSystem{JPH::cMaxPhysicsJobs};

    std::vector<JPH::Ref<JPH::CharacterVirtual>> characters;
    JPH::Ref<JPH::Shape> characterShape;

    // CharacterVirtual is not a body, so it collides with the world but NOT with
    // other virtual characters unless they are explicitly introduced to each
    // other. Without this every player walks straight through every other
    // player: tackles pass through their target, and there is no such thing as
    // shielding the ball or being blocked off.
    JPH::CharacterVsCharacterCollisionSimple characterVsCharacter;

    Impl() {
        physics.Init(kMaxBodies, kNumBodyMutexes, kMaxBodyPairs, kMaxContactConstraints,
                     broadPhaseLayers, objectVsBroadPhase, objectLayerPairs);
    }
};

JoltWorld::JoltWorld() {
    acquireJolt();
    impl_ = std::make_unique<Impl>();
}

JoltWorld::~JoltWorld() {
    impl_.reset();
    releaseJolt();
}

void JoltWorld::buildArena(const ArenaDesc& arena) {
    JPH::BodyInterface& bodies = impl_->physics.GetBodyInterface();

    const float halfX = arena.halfExtents.x;
    const float halfY = arena.halfExtents.y;
    const float halfZ = arena.halfExtents.z;
    constexpr float kWallThickness = 0.5f;

    // Bodies are created in a fixed order so their ids are stable run to run,
    // which the determinism hash depends on.
    struct Slab {
        Vec3 center;
        Vec3 halfExtent;
    };
    const float goalHalf = arena.goalHalfWidth;
    const float goalHeight = arena.goalHeight;
    const float goalDepth = arena.goalDepth;
    // Width of end wall either side of the goal mouth.
    const float sidePanel = (halfZ - goalHalf) * 0.5f;

    std::vector<Slab> slabs = {
        // Floor, extended behind each goal so the recess has something to roll
        // on, sunk so its top surface sits at y = 0.
        {{0.0f, -kWallThickness, 0.0f}, {halfX + goalDepth, kWallThickness, halfZ}},
        // Side fences. There is no out of bounds (DESIGN.md assumption 3).
        {{0.0f, halfY, -halfZ - kWallThickness}, {halfX, halfY, kWallThickness}},
        {{0.0f, halfY, halfZ + kWallThickness}, {halfX, halfY, kWallThickness}},
    };

    // Each end wall has an opening for the goal, or the ball could never cross
    // the line and no goal could ever be scored. The opening is boxed in behind
    // so the ball still cannot leave the world.
    for (const float side : {-1.0f, 1.0f}) {
        const float x = side * (halfX + kWallThickness);
        // Panels either side of the mouth.
        for (const float across : {-1.0f, 1.0f}) {
            slabs.push_back({{x, halfY, across * (goalHalf + sidePanel)},
                             {kWallThickness, halfY, sidePanel}});
        }
        // Crossbar span above the mouth.
        slabs.push_back({{x, (halfY + goalHeight) * 0.5f + goalHeight * 0.5f, 0.0f},
                         {kWallThickness, (halfY - goalHeight) * 0.5f, goalHalf}});
        // Back of the net, and its two sides.
        slabs.push_back({{side * (halfX + goalDepth + kWallThickness), goalHeight * 0.5f, 0.0f},
                         {kWallThickness, goalHeight * 0.5f, goalHalf}});
        for (const float across : {-1.0f, 1.0f}) {
            slabs.push_back({{side * (halfX + goalDepth * 0.5f), goalHeight * 0.5f,
                              across * (goalHalf + kWallThickness)},
                             {goalDepth * 0.5f, goalHeight * 0.5f, kWallThickness}});
        }
        // Roof over the recess, so a lofted shot cannot leave through the top.
        slabs.push_back({{side * (halfX + goalDepth * 0.5f), goalHeight + kWallThickness, 0.0f},
                         {goalDepth * 0.5f, kWallThickness, goalHalf}});
    }

    for (const Slab& slab : slabs) {
        JPH::BodyCreationSettings settings(
            new JPH::BoxShape(toJolt(slab.halfExtent)), JPH::RVec3(toJolt(slab.center)),
            JPH::Quat::sIdentity(), JPH::EMotionType::Static, Layers::kStatic);
        settings.mRestitution = arena.fenceRestitution;
        settings.mFriction = 0.4f;
        bodies.CreateAndAddBody(settings, JPH::EActivation::DontActivate);
    }

    impl_->physics.OptimizeBroadPhase();
}

void JoltWorld::step() {
    // Exactly one collision step of exactly one tick. Both halves matter:
    // a variable step or multiple sub-steps would make results depend on
    // scheduling rather than only on inputs.
    impl_->physics.Update(kTickDtF, 1, &impl_->tempAllocator, &impl_->jobSystem);
}

BodyHandle JoltWorld::createBall(Vec3 position, float radius, float restitution, float friction) {
    JPH::BodyInterface& bodies = impl_->physics.GetBodyInterface();

    JPH::BodyCreationSettings settings(new JPH::SphereShape(radius),
                                       JPH::RVec3(toJolt(position)), JPH::Quat::sIdentity(),
                                       JPH::EMotionType::Dynamic, Layers::kMoving);
    settings.mRestitution = restitution;
    settings.mFriction = friction;
    settings.mLinearDamping = 0.15f;
    settings.mAngularDamping = 0.4f;
    // The ball is small and fast; without continuous detection a hard shot
    // tunnels through the fence.
    settings.mMotionQuality = JPH::EMotionQuality::LinearCast;

    const JPH::BodyID id = bodies.CreateAndAddBody(settings, JPH::EActivation::Activate);
    return id.GetIndexAndSequenceNumber();
}

void JoltWorld::syncBallMotion(BodyHandle body, bool simulated) {
    if (body == kNoBody) return;
    JPH::BodyInterface& bodies = impl_->physics.GetBodyInterface();
    const JPH::EMotionType want =
        simulated ? JPH::EMotionType::Dynamic : JPH::EMotionType::Kinematic;
    const JPH::BodyID id(body);
    if (bodies.GetMotionType(id) == want) return;

    // The motion type only. Not setBallSimulated: that activates the body, and
    // whether the ball is awake is state Jolt has *already* restored a few lines
    // earlier. Waking it here made a ball asleep on the centre spot start being
    // solved again after a rollback, and a resting contact resolved without its
    // warm-start impulse moves the ball by about a ten-millionth of a metre —
    // which is a desync just as surely as a goal is.
    bodies.SetMotionType(id, want, JPH::EActivation::DontActivate);
}

void JoltWorld::setBallSimulated(BodyHandle body, bool simulated) {
    if (body == kNoBody) return;
    JPH::BodyInterface& bodies = impl_->physics.GetBodyInterface();
    const JPH::BodyID id(body);

    if (simulated) {
        bodies.SetMotionType(id, JPH::EMotionType::Dynamic, JPH::EActivation::Activate);
    } else {
        // Kinematic while a trajectory owns it: still present for queries, but
        // Jolt no longer integrates it.
        bodies.SetMotionType(id, JPH::EMotionType::Kinematic, JPH::EActivation::DontActivate);
        bodies.SetLinearVelocity(id, JPH::Vec3::sZero());
        bodies.SetAngularVelocity(id, JPH::Vec3::sZero());
    }
}

void JoltWorld::teleportBody(BodyHandle body, Vec3 position, Vec3 linearVelocity) {
    if (body == kNoBody) return;
    JPH::BodyInterface& bodies = impl_->physics.GetBodyInterface();
    const JPH::BodyID id(body);
    bodies.SetPosition(id, JPH::RVec3(toJolt(position)), JPH::EActivation::Activate);
    bodies.SetLinearVelocity(id, toJolt(linearVelocity));
}

Vec3 JoltWorld::bodyPosition(BodyHandle body) const {
    if (body == kNoBody) return Vec3{};
    return fromJolt(impl_->physics.GetBodyInterface().GetPosition(JPH::BodyID(body)));
}

Vec3 JoltWorld::bodyVelocity(BodyHandle body) const {
    if (body == kNoBody) return Vec3{};
    return fromJolt(impl_->physics.GetBodyInterface().GetLinearVelocity(JPH::BodyID(body)));
}

void JoltWorld::setGravity(float gravityY) {
    impl_->physics.SetGravity(JPH::Vec3(0.0f, gravityY, 0.0f));
}

BodyHandle JoltWorld::createCharacter(Vec3 position, float radius, float height) {
    if (!impl_->characterShape) {
        // Rotated and translated so the capsule's origin sits at the feet,
        // which is what gameplay code reasons about.
        const float cylinderHalf = (height - 2.0f * radius) * 0.5f;
        impl_->characterShape = JPH::RotatedTranslatedShapeSettings(
                                    JPH::Vec3(0.0f, cylinderHalf + radius, 0.0f),
                                    JPH::Quat::sIdentity(),
                                    new JPH::CapsuleShape(cylinderHalf, radius))
                                    .Create()
                                    .Get();
    }

    JPH::Ref<JPH::CharacterVirtualSettings> settings = new JPH::CharacterVirtualSettings();
    settings->mShape = impl_->characterShape;
    settings->mMaxSlopeAngle = JPH::DegreesToRadians(50.0f);
    settings->mMass = 80.0f;
    // The pitch is flat, so the controller never needs to step up onto
    // anything; keeping this at zero avoids surprise vertical pops.
    settings->mSupportingVolume = JPH::Plane(JPH::Vec3::sAxisY(), -radius);

    JPH::Ref<JPH::CharacterVirtual> character = new JPH::CharacterVirtual(
        settings, JPH::RVec3(toJolt(position)), JPH::Quat::sIdentity(), &impl_->physics);

    // Register both ways round: the new character must see the existing ones and
    // they must see it.
    character->SetCharacterVsCharacterCollision(&impl_->characterVsCharacter);
    impl_->characterVsCharacter.Add(character);

    impl_->characters.push_back(character);
    return static_cast<BodyHandle>(impl_->characters.size() - 1);
}

void JoltWorld::destroyCharacter(BodyHandle character) {
    // Slots are not reused: an index remains stable for the life of the match,
    // so a stale handle can never silently address a different character.
    if (character >= impl_->characters.size() || !impl_->characters[character]) return;
    impl_->characterVsCharacter.Remove(impl_->characters[character]);
    impl_->characters[character] = nullptr;
}

bool JoltWorld::moveCharacter(BodyHandle character, Vec3 velocity, bool& hitWall) {
    hitWall = false;
    if (character >= impl_->characters.size() || !impl_->characters[character]) return false;

    JPH::CharacterVirtual& c = *impl_->characters[character];
    const JPH::RVec3 before = c.GetPosition();

    c.SetLinearVelocity(toJolt(velocity));

    // Recompute the contact list from where the character actually is, every tick,
    // before the update reads it.
    //
    // This is a rollback requirement, not a physics preference. CharacterVirtual
    // carries its contacts from the previous step into this one, and its SaveState
    // writes out only the contacts that actually collided — so a restore produces a
    // character with a *different* contact list than the one that was saved. The
    // state hash cannot see it, physics saveState cannot see it, and the effect is
    // one tick of slightly different velocity cancellation on a slope or against a
    // fence. Peers that rolled back at different moments therefore played different
    // matches, roughly nine seconds in, every single time.
    //
    // Refreshing unconditionally makes the contact list a function of position
    // rather than of history, which is what a snapshot is able to restore. Jolt
    // documents this call for characters that have teleported; a rollback is a
    // teleport backwards in time. It costs one extra character query per tick.
    c.RefreshContacts(impl_->physics.GetDefaultBroadPhaseLayerFilter(Layers::kMoving),
                      impl_->physics.GetDefaultLayerFilter(Layers::kMoving), {}, {},
                      impl_->tempAllocator);

    JPH::CharacterVirtual::ExtendedUpdateSettings updateSettings;
    // Walking into another player should stop you rather than slide you around
    // them, so the character is not treated as pushable here; the tackle system
    // decides what contact means.
    c.ExtendedUpdate(kTickDtF, JPH::Vec3(0.0f, -9.81f, 0.0f), updateSettings,
                     impl_->physics.GetDefaultBroadPhaseLayerFilter(Layers::kMoving),
                     impl_->physics.GetDefaultLayerFilter(Layers::kMoving), {}, {},
                     impl_->tempAllocator);

    // Compare the distance actually travelled against what was requested. A
    // large shortfall means something blocked us, which Phase 3 turns into a
    // fence slam when the blocked motion was knockback.
    const JPH::Vec3 requested = toJolt(velocity) * kTickDtF;
    const JPH::Vec3 achieved = JPH::Vec3(c.GetPosition() - before);
    const float requestedLen = requested.Length();
    if (requestedLen > 1e-4f) {
        const float achievedLen = achieved.Length();
        hitWall = achievedLen < requestedLen * 0.5f;
    }
    return hitWall;
}

Vec3 JoltWorld::characterPosition(BodyHandle character) const {
    if (character >= impl_->characters.size() || !impl_->characters[character]) return Vec3{};
    return fromJolt(impl_->characters[character]->GetPosition());
}

void JoltWorld::setCharacterPosition(BodyHandle character, Vec3 position) {
    if (character >= impl_->characters.size() || !impl_->characters[character]) return;
    impl_->characters[character]->SetPosition(JPH::RVec3(toJolt(position)));
}

ShapeCastHit JoltWorld::sweepSphere(Vec3 from, Vec3 to, float radius,
                                    BodyHandle ignoreBody) const {
    ShapeCastHit result;

    const Vec3 delta = to - from;
    if (lengthSq(delta) < 1e-8f) return result;

    const JPH::SphereShape shape(radius);
    const JPH::RShapeCast cast(&shape, JPH::Vec3::sReplicate(1.0f),
                               JPH::RMat44::sTranslation(JPH::RVec3(toJolt(from))),
                               toJolt(delta));

    JPH::ShapeCastSettings settings;
    settings.mReturnDeepestPoint = false;
    settings.mBackFaceModeTriangles = JPH::EBackFaceMode::IgnoreBackFaces;

    JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> collector;
    const IgnoreBodyFilter bodyFilter(ignoreBody == kNoBody ? JPH::BodyID()
                                                            : JPH::BodyID(ignoreBody));

    impl_->physics.GetNarrowPhaseQuery().CastShape(cast, settings, JPH::RVec3::sZero(),
                                                   collector, {}, {}, bodyFilter);

    if (!collector.HadHit()) return result;

    result.hit = true;
    result.fraction = collector.mHit.mFraction;
    result.position = from + delta * collector.mHit.mFraction;
    result.normal = fromJolt(-collector.mHit.mPenetrationAxis.Normalized());
    result.body = collector.mHit.mBodyID2.GetIndexAndSequenceNumber();
    return result;
}

void JoltWorld::saveState(std::vector<std::uint8_t>& out) const {
    JPH::StateRecorderImpl recorder;
    impl_->physics.SaveState(recorder);

    // Character controllers are not part of PhysicsSystem state — they are
    // virtual, not bodies — so they are saved alongside, in a fixed order.
    for (const auto& character : impl_->characters) {
        if (character) character->SaveState(recorder);
    }

    const std::string data = recorder.GetData();
    out.assign(data.begin(), data.end());
}

bool JoltWorld::restoreState(const std::vector<std::uint8_t>& in) {
    if (in.empty()) return false;

    JPH::StateRecorderImpl recorder;
    recorder.WriteBytes(in.data(), in.size());
    recorder.Rewind();

    if (!impl_->physics.RestoreState(recorder)) return false;

    for (const auto& character : impl_->characters) {
        if (character) character->RestoreState(recorder);
    }
    return !recorder.IsFailed();
}

}  // namespace fb
