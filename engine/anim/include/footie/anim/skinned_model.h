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

#include <memory>
#include <string>
#include <vector>

#include "footie/core/math.h"
#include "footie/core/snapshot.h"

namespace fb {

// What the pose generator needs to know about a character. Everything comes from
// the snapshot, so this never reaches into the registry.
struct PoseInput {
    float speed = 0.0f;        // metres per second, horizontal
    float phase = 0.0f;        // 0..1 gait cycle, advanced by the caller
    std::uint8_t charState = 0;
    bool grounded = true;
};

class SkinnedModel {
public:
    SkinnedModel();
    ~SkinnedModel();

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

    // Builds the skinning matrices for one character and uploads them. Separate
    // from draw() only so the cost is obvious at the call site: this is the
    // per-character work, and it is where a real rig starts to cost something.
    void pose(const PoseInput& input);

    // Draws the posed model with a flat team tint. Texture is ignored on purpose
    // for now: two teams that read instantly matter more than a base colour map.
    void draw(Vec3 position, float yaw, float scale, unsigned char r, unsigned char g,
              unsigned char b);

private:
    struct Impl;

    bool ready_ = false;
    float sourceHeight_ = 1.0f;
    std::unique_ptr<Impl> impl_;
};

}  // namespace fb
