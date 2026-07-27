#pragma once

// Skinned characters (DESIGN.md 5.3).
//
// Presentation-side in its entirety. The simulation decides where a character is
// and what state it is in; this decides what that looks like, one frame late, and
// nothing here is ever read back. A missing model file costs you capsules, not a
// match.
//
// The model this was built against carries a rig and no animation clips, so there
// is nothing to sample. Poses are therefore *synthesised* from the character's
// speed and state — a placeholder in the same spirit as the synthesised audio bank,
// and replaced by ozz sampling the moment there are clips to sample.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "footie/core/math.h"
#include "footie/core/snapshot.h"

namespace fb {

// What a body is doing, as animation sees it. Deliberately not the simulation's
// character state: twenty states collapse to nine poses, because most of them
// differ in what the *simulation* does rather than in what a body looks like doing
// it. Presentation owns this mapping (DESIGN.md 5.3), which is also why the
// snapshot carries the character state as a plain byte.
enum class PoseKind : std::uint8_t {
    Locomotion,  // idle, run, sprint — the gait is the pose
    Down,        // stunned, knocked down, fence-slammed
    Rising,
    Slide,
    Lunge,       // heavy tackle, dodge
    WindUp,      // charging, and the Super Strike cinematic
    Kick,        // pass, lob, shot
    Braced,      // trapping, receiving, recovering
    Celebrate,
};

// What the pose generator needs to know about a character. Everything comes from
// the snapshot, so this never reaches into the registry.
struct PoseInput {
    float speed = 0.0f;        // metres per second, horizontal
    float phase = 0.0f;        // 0..1 gait cycle, advanced by the caller

    PoseKind kind = PoseKind::Locomotion;
    float stateSeconds = 0.0f;  // how far into it, for poses that are progressions

    // The pose being blended out of, and how far through that blend we are.
    // Snapping between poses reads worse than having no poses at all.
    PoseKind previousKind = PoseKind::Locomotion;
    float blend = 1.0f;         // 0 = entirely the previous pose, 1 = entirely the current
};

class SkinnedModel {
public:
    SkinnedModel();
    ~SkinnedModel();

    // Releases the GPU-side mesh and shader. Must be called while the graphics
    // context still exists — see the destructor.
    void unload();

    SkinnedModel(const SkinnedModel&) = delete;
    SkinnedModel& operator=(const SkinnedModel&) = delete;

    // Loads a glTF mesh and its ozz skeleton. False leaves the model unusable but
    // valid — callers fall back to capsules rather than failing to start.
    bool load(const std::string& gltfPath, const std::string& skeletonPath);
    bool ready() const { return ready_; }

    // Height of the source mesh in its own units, so the caller can scale it to
    // the character height the simulation actually uses.
    float sourceHeight() const { return sourceHeight_; }

    int jointCount() const;

    // Builds the skinning matrices for one character. Separate from draw() only so
    // the cost is obvious at the call site: this is the per-character work, and it
    // is where a real rig starts to cost something.
    //
    // Some poses move the whole body rather than its joints — lying down is a root
    // rotation, not a shoulder angle — so this also sets the root offsets that the
    // following draw() applies.
    void pose(const PoseInput& input);

    // Draws the posed model with a flat team tint. Texture is ignored on purpose
    // for now: two teams that read instantly matter more than a base colour map.
    void draw(Vec3 position, float yaw, float scale, unsigned char r, unsigned char g,
              unsigned char b);

private:
    struct Impl;

    bool ready_ = false;
    float sourceHeight_ = 1.0f;

    // Set by pose(), consumed by the draw() that follows it: poses that tip the
    // whole body cannot be expressed as joint rotations.
    float rootPitch_ = 0.0f;
    float rootLift_ = 0.0f;
    std::unique_ptr<Impl> impl_;
};

}  // namespace fb
