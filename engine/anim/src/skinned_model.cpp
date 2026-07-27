#include "footie/anim/skinned_model.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <map>
#include <vector>

#include <raylib.h>
#include <raymath.h>
#include <rlgl.h>

#include "footie/core/log.h"
#include "ozz/animation/runtime/local_to_model_job.h"
#include "ozz/animation/runtime/skeleton.h"
#include "ozz/base/containers/vector.h"
#include "ozz/base/io/archive.h"
#include "ozz/base/io/stream.h"
#include "ozz/base/maths/simd_math.h"
#include "ozz/base/maths/soa_transform.h"
#include "ozz/base/span.h"

namespace fb {
namespace {

// The shader's uniform array size. The test rig has 41 joints; 64 leaves room for
// a denser one without another shader variant.
constexpr int kMaxBones = 64;

Matrix toRaylib(const ozz::math::Float4x4& m) {
    float values[16];
    for (int column = 0; column < 4; ++column) {
        ozz::math::StorePtrU(m.cols[column], values + column * 4);
    }
    Matrix out;
    out.m0 = values[0];  out.m4 = values[1];  out.m8 = values[2];   out.m12 = values[3];
    out.m1 = values[4];  out.m5 = values[5];  out.m9 = values[6];   out.m13 = values[7];
    out.m2 = values[8];  out.m6 = values[9];  out.m10 = values[10]; out.m14 = values[11];
    out.m3 = values[12]; out.m7 = values[13]; out.m11 = values[14]; out.m15 = values[15];
    return MatrixTranspose(out);
}

const char* kVertexShader = R"GLSL(#version 330
in vec3 vertexPosition;
in vec3 vertexNormal;
in vec4 vertexBoneIds;
in vec4 vertexBoneWeights;

uniform mat4 mvp;
uniform mat4 matModel;
uniform mat4 boneMatrices[64];

out vec3 fragNormal;

void main() {
    mat4 skin = boneMatrices[int(vertexBoneIds.x)] * vertexBoneWeights.x +
                boneMatrices[int(vertexBoneIds.y)] * vertexBoneWeights.y +
                boneMatrices[int(vertexBoneIds.z)] * vertexBoneWeights.z +
                boneMatrices[int(vertexBoneIds.w)] * vertexBoneWeights.w;

    vec4 skinned = skin * vec4(vertexPosition, 1.0);
    fragNormal = normalize(mat3(matModel) * mat3(skin) * vertexNormal);
    gl_Position = mvp * skinned;
}
)GLSL";

const char* kFragmentShader = R"GLSL(#version 330
in vec3 fragNormal;
out vec4 finalColor;

uniform vec4 colDiffuse;

void main() {
    // Two lights, one warm from above and one cool fill, so a flat team colour
    // still reads as a body rather than a silhouette.
    vec3 n = normalize(fragNormal);
    float key = clamp(dot(n, normalize(vec3(0.35, 0.9, 0.25))), 0.0, 1.0);
    float fill = clamp(dot(n, normalize(vec3(-0.5, 0.2, -0.6))), 0.0, 1.0);
    vec3 lit = colDiffuse.rgb * (0.42 + 0.52 * key) + vec3(0.10, 0.12, 0.18) * fill;
    finalColor = vec4(lit, 1.0);
}
)GLSL";

// A pose is a short list of joint deltas from the rest pose, plus how the whole
// body sits. Deltas rather than absolute rotations, so poses can be blended by
// simply mixing the numbers before any of them is applied — mixing quaternions
// per joint would be more correct and much more code for a placeholder.
struct JointDelta {
    const char* joint;
    float pitch;   // about X: forward and back
    float roll;    // about Z: out to the side
};

struct Pose {
    // Up to eight joints is plenty for hand-authored poses; past that the answer is
    // real clips, not a longer table.
    std::array<JointDelta, 8> joints{};
    int jointCount = 0;
    float rootPitch = 0.0f;   // the whole body tipping, for lying down
    float rootLift = 0.0f;    // and dropping with it, as a fraction of height
    float gait = 1.0f;        // how much of the walk cycle survives this pose
};

Pose makePose(std::initializer_list<JointDelta> joints, float rootPitch = 0.0f,
              float rootLift = 0.0f, float gait = 1.0f) {
    Pose pose;
    pose.rootPitch = rootPitch;
    pose.rootLift = rootLift;
    pose.gait = gait;
    for (const JointDelta& delta : joints) {
        if (pose.jointCount >= static_cast<int>(pose.joints.size())) break;
        pose.joints[static_cast<std::size_t>(pose.jointCount++)] = delta;
    }
    return pose;
}

// The states that need distinct treatment, and nothing else. Twenty states collapse
// to nine poses because most of them differ in what the *simulation* does, not in
// what a body looks like doing it.
Pose poseFor(PoseKind kind, float stateSeconds) {
    constexpr float kDeg = 3.14159265f / 180.0f;

    switch (kind) {
        case PoseKind::Down: {
            // Flat on their back, limbs slack. The body tips over the first fifth of
            // a second rather than instantly: a knockdown that snaps prone reads as a
            // glitch, and the fall is most of what sells the hit.
            const float fall = std::clamp(stateSeconds / 0.2f, 0.0f, 1.0f);
            return makePose({{"L_Thigh", -20 * kDeg, 0}, {"R_Thigh", -12 * kDeg, 0},
                             {"L_Calf", 25 * kDeg, 0}, {"R_Calf", 18 * kDeg, 0},
                             {"L_Upperarm", -30 * kDeg, 25 * kDeg},
                             {"R_Upperarm", -25 * kDeg, -30 * kDeg},
                             {"Spine01", 10 * kDeg, 0}},
                            -88 * kDeg * fall, 0.42f * fall, 0.0f);
        }

        case PoseKind::Rising: {
            // The reverse, over the state's own length. Ends standing, so whatever
            // follows blends from upright rather than from the floor.
            const float rising = std::clamp(stateSeconds / 0.35f, 0.0f, 1.0f);
            const float down = 1.0f - rising;
            return makePose({{"L_Thigh", -55 * kDeg * down, 0},
                             {"R_Thigh", -35 * kDeg * down, 0},
                             {"L_Calf", 70 * kDeg * down, 0},
                             {"Spine01", 40 * kDeg * down, 0}},
                            -88 * kDeg * down, 0.42f * down, 0.0f);
        }

        case PoseKind::Slide:
            // Leaning back with the lead leg out. The root tips and drops, because a
            // slide happens at shin height and standing upright while sliding is the
            // single most obvious animation lie in a football game.
            return makePose({{"L_Thigh", 55 * kDeg, 0}, {"R_Thigh", -30 * kDeg, 0},
                             {"R_Calf", 60 * kDeg, 0},
                             {"L_Upperarm", -40 * kDeg, 35 * kDeg},
                             {"R_Upperarm", -40 * kDeg, -35 * kDeg},
                             {"Spine01", -25 * kDeg, 0}},
                            -55 * kDeg, 0.30f, 0.0f);

        case PoseKind::Lunge:
            // Committed forward, arms trailing. The lunge is the whole read.
            return makePose({{"Spine01", 28 * kDeg, 0}, {"L_Thigh", -25 * kDeg, 0},
                             {"R_Thigh", 35 * kDeg, 0}, {"L_Calf", 20 * kDeg, 0},
                             {"L_Upperarm", -55 * kDeg, 20 * kDeg},
                             {"R_Upperarm", -55 * kDeg, -20 * kDeg}},
                            0.0f, 0.0f, 0.25f);

        case PoseKind::WindUp:
            // Planted and leaning back, arms wide. Reads as "about to do something
            // enormous", which is exactly what the defence needs to see in time.
            return makePose({{"Spine01", -22 * kDeg, 0}, {"R_Thigh", -20 * kDeg, 0},
                             {"L_Thigh", 15 * kDeg, 0}, {"R_Calf", 30 * kDeg, 0},
                             {"L_Upperarm", 20 * kDeg, 45 * kDeg},
                             {"R_Upperarm", 20 * kDeg, -45 * kDeg}},
                            0.0f, 0.0f, 0.0f);

        case PoseKind::Kick: {
            // A leg swinging through, not a leg held out: the kick states last about
            // an eighth of a second, so the pose has to be a progression or it is
            // gone before it reads.
            const float swing = std::clamp(stateSeconds / 0.14f, 0.0f, 1.0f);
            const float through = std::sin(swing * 3.14159265f);
            return makePose({{"R_Thigh", 70 * kDeg * through, 0},
                             {"R_Calf", -45 * kDeg * through, 0},
                             {"L_Thigh", -20 * kDeg * through, 0},
                             {"Spine01", -12 * kDeg * through, 0},
                             {"L_Upperarm", -30 * kDeg * through, 20 * kDeg}},
                            0.0f, 0.0f, 0.2f);
        }

        case PoseKind::Braced:
            // Braced and low, weight ready to go somewhere.
            return makePose({{"Spine01", 18 * kDeg, 0}, {"L_Thigh", 18 * kDeg, 0},
                             {"R_Thigh", 18 * kDeg, 0}, {"L_Calf", -25 * kDeg, 0},
                             {"R_Calf", -25 * kDeg, 0},
                             {"L_Upperarm", -20 * kDeg, 15 * kDeg},
                             {"R_Upperarm", -20 * kDeg, -15 * kDeg}},
                            0.0f, 0.06f, 0.3f);

        case PoseKind::Celebrate:
            return makePose({{"L_Upperarm", 30 * kDeg, 150 * kDeg},
                             {"R_Upperarm", 30 * kDeg, -150 * kDeg},
                             {"Spine01", -15 * kDeg, 0}},
                            0.0f, 0.0f, 0.4f);

        case PoseKind::Locomotion:
            break;
    }

    // Locomotion: the gait is the pose, and there is nothing to add to it.
    return makePose({}, 0.0f, 0.0f, 1.0f);
}

}  // namespace

struct SkinnedModel::Impl {
    Mesh mesh{};
    Shader shader{};
    Material material{};
    bool uploaded = false;

    ozz::animation::Skeleton skeleton;
    ozz::vector<ozz::math::SoaTransform> locals;
    ozz::vector<ozz::math::Float4x4> models;
    ozz::vector<ozz::math::Float4x4> inverseBind;

    // glTF joint order is not ozz joint order — ozz sorts breadth-first — so the
    // mesh's indices are remapped once at load rather than per frame.
    std::map<std::string, int> jointByName;
};

SkinnedModel::SkinnedModel() : impl_(std::make_unique<Impl>()) {}

void SkinnedModel::unload() {
    if (!impl_->uploaded) return;
    UnloadMesh(impl_->mesh);
    UnloadShader(impl_->shader);
    impl_->uploaded = false;
}

SkinnedModel::~SkinnedModel() {
    // Deliberately not unloading here. These are GL calls, and by the time a
    // destructor at the end of main runs, the window — and the context — is gone;
    // the game segfaulted on exit for exactly that reason, after a clean shutdown
    // and a cheerful "Window closed successfully" in the log. Renderer::shutdown
    // releases this while there is still a context to release it into, and the
    // `uploaded` flag makes doing so twice harmless.
    if (impl_->uploaded) {
        logWarn("anim: skinned model still uploaded at teardown — "
                "Renderer::shutdown was not called");
    }
}

bool SkinnedModel::load(const std::string& gltfPath, const std::string& skeletonPath) {
    // --- skeleton -----------------------------------------------------------
    {
        ozz::io::File file(skeletonPath.c_str(), "rb");
        if (!file.opened()) {
            logWarn("anim: cannot open {}", skeletonPath);
            return false;
        }
        ozz::io::IArchive archive(&file);
        archive >> impl_->skeleton;
    }

    const int joints = impl_->skeleton.num_joints();
    if (joints <= 0 || joints > kMaxBones) {
        logWarn("anim: {} joints is outside what the shader handles ({})", joints, kMaxBones);
        return false;
    }
    for (int i = 0; i < joints; ++i) impl_->jointByName[impl_->skeleton.joint_names()[i]] = i;

    impl_->locals.resize(static_cast<std::size_t>(impl_->skeleton.num_soa_joints()));
    impl_->models.resize(static_cast<std::size_t>(joints));
    impl_->inverseBind.resize(static_cast<std::size_t>(joints));
    for (auto& m : impl_->inverseBind) m = ozz::math::Float4x4::identity();

    // --- mesh ---------------------------------------------------------------
    // raylib's own glTF loader rather than cgltf directly: raylib vendors cgltf
    // internally, so linking a second copy is a duplicate-symbol error at best.
    // It already fills in bone ids, weights and the bind pose, which is everything
    // needed here — the parts it does not do (a skeleton hierarchy, posing) are
    // exactly the parts ozz exists for.
    Model model = LoadModel(gltfPath.c_str());
    if (model.meshCount == 0 || model.boneCount == 0) {
        logWarn("anim: {} has no skinned mesh", gltfPath);
        UnloadModel(model);
        return false;
    }

    const Mesh& source = model.meshes[0];
    if (!source.boneIds || !source.boneWeights) {
        logWarn("anim: {} has no skinning weights", gltfPath);
        UnloadModel(model);
        return false;
    }

    // raylib's bone order is the file's; ozz sorts its own way. Remap once here by
    // name — an index that quietly means a different bone looks like bad weighting
    // and is miserable to chase.
    std::vector<int> toOzz(static_cast<std::size_t>(model.boneCount), 0);
    int matched = 0;
    for (int b = 0; b < model.boneCount; ++b) {
        const auto found = impl_->jointByName.find(model.bones[b].name);
        if (found == impl_->jointByName.end()) continue;
        toOzz[static_cast<std::size_t>(b)] = found->second;
        ++matched;
    }
    if (matched < model.boneCount) {
        logWarn("anim: {} of {} bones matched the skeleton by name", matched, model.boneCount);
    }

    Mesh& mesh = impl_->mesh;
    const int vertexCount = source.vertexCount;
    const int indexCount = source.triangleCount * 3;

    mesh.vertexCount = vertexCount;
    mesh.triangleCount = source.triangleCount;
    mesh.vertices = static_cast<float*>(MemAlloc(vertexCount * 3 * sizeof(float)));
    mesh.normals = static_cast<float*>(MemAlloc(vertexCount * 3 * sizeof(float)));
    mesh.boneIds = static_cast<unsigned char*>(MemAlloc(vertexCount * 4));
    mesh.boneWeights = static_cast<float*>(MemAlloc(vertexCount * 4 * sizeof(float)));
    mesh.indices = static_cast<unsigned short*>(MemAlloc(indexCount * sizeof(unsigned short)));
    mesh.boneCount = kMaxBones;
    mesh.boneMatrices = static_cast<Matrix*>(MemAlloc(kMaxBones * sizeof(Matrix)));
    for (int i = 0; i < kMaxBones; ++i) mesh.boneMatrices[i] = MatrixIdentity();

    std::memcpy(mesh.vertices, source.vertices, vertexCount * 3 * sizeof(float));
    if (source.normals) {
        std::memcpy(mesh.normals, source.normals, vertexCount * 3 * sizeof(float));
    }
    if (source.indices) {
        std::memcpy(mesh.indices, source.indices, indexCount * sizeof(unsigned short));
    } else {
        for (int i = 0; i < indexCount; ++i) mesh.indices[i] = static_cast<unsigned short>(i);
    }

    float minY = 1e9f;
    float maxY = -1e9f;
    for (int v = 0; v < vertexCount; ++v) {
        minY = std::min(minY, mesh.vertices[v * 3 + 1]);
        maxY = std::max(maxY, mesh.vertices[v * 3 + 1]);
        for (int i = 0; i < 4; ++i) {
            const int raylibBone = source.boneIds[v * 4 + i];
            const int ozzBone = raylibBone < model.boneCount
                                    ? toOzz[static_cast<std::size_t>(raylibBone)]
                                    : 0;
            mesh.boneIds[v * 4 + i] = static_cast<unsigned char>(ozzBone);
            mesh.boneWeights[v * 4 + i] = source.boneWeights[v * 4 + i];
        }
    }
    sourceHeight_ = maxY - minY;

    // Inverse bind from the file's own bind pose, not derived from the rest pose:
    // the bind pose is authored, and guessing shows up as a model turned inside out.
    for (int b = 0; b < model.boneCount; ++b) {
        const Transform& t = model.bindPose[b];
        Matrix bind = MatrixMultiply(
            MatrixMultiply(MatrixScale(t.scale.x, t.scale.y, t.scale.z),
                           QuaternionToMatrix(t.rotation)),
            MatrixTranslate(t.translation.x, t.translation.y, t.translation.z));
        const Matrix inverse = MatrixInvert(bind);

        // No transpose. raylib's Matrix *names* its fields row-first (m0, m4, m8,
        // m12 read as a row) but stores them column-major in memory — m12..m14 are
        // the translation, exactly where ozz keeps it — so the two layouts already
        // agree. Transposing here was what turned every torso into a balloon while
        // leaving the legs, whose chains happen to be shorter, looking almost fine.
        const float values[16] = {inverse.m0, inverse.m1, inverse.m2,  inverse.m3,
                                  inverse.m4, inverse.m5, inverse.m6,  inverse.m7,
                                  inverse.m8, inverse.m9, inverse.m10, inverse.m11,
                                  inverse.m12, inverse.m13, inverse.m14, inverse.m15};
        impl_->inverseBind[static_cast<std::size_t>(toOzz[static_cast<std::size_t>(b)])] =
            ozz::math::Float4x4{{ozz::math::simd_float4::LoadPtrU(values + 0),
                                 ozz::math::simd_float4::LoadPtrU(values + 4),
                                 ozz::math::simd_float4::LoadPtrU(values + 8),
                                 ozz::math::simd_float4::LoadPtrU(values + 12)}};
    }

    UnloadModel(model);

    UploadMesh(&mesh, false);
    impl_->shader = LoadShaderFromMemory(kVertexShader, kFragmentShader);
    impl_->material = LoadMaterialDefault();
    impl_->material.shader = impl_->shader;
    impl_->uploaded = true;

    ready_ = true;
    logInfo("anim: {} loaded ({} verts, {} tris, {} joints, {:.2f} units tall)", gltfPath,
            vertexCount, mesh.triangleCount, joints, static_cast<double>(sourceHeight_));
    return true;
}

int SkinnedModel::jointCount() const { return impl_->skeleton.num_joints(); }

void SkinnedModel::pose(const PoseInput& input) {
    if (!ready_) return;

    // Start from the rest pose every frame. With no clips in the file there is
    // nothing to sample, so the "animation" is a handful of joint rotations driven
    // by speed — a placeholder that at least moves the right limbs in the right
    // direction, and the first thing to delete when real clips arrive.
    const ozz::span<const ozz::math::SoaTransform> rest = impl_->skeleton.joint_rest_poses();
    std::copy(rest.begin(), rest.end(), impl_->locals.begin());

    // The two poses being blended between, mixed as numbers before anything is
    // applied. Mixing per-joint quaternions afterwards would be more correct and a
    // great deal more code for a placeholder.
    const Pose current = poseFor(input.kind, input.stateSeconds);
    const Pose previous = poseFor(input.previousKind, input.stateSeconds);
    const float t = std::clamp(input.blend, 0.0f, 1.0f);

    std::map<std::string, std::pair<float, float>> deltas;
    for (int i = 0; i < previous.jointCount; ++i) {
        const JointDelta& d = previous.joints[static_cast<std::size_t>(i)];
        auto& entry = deltas[d.joint];
        entry.first += d.pitch * (1.0f - t);
        entry.second += d.roll * (1.0f - t);
    }
    for (int i = 0; i < current.jointCount; ++i) {
        const JointDelta& d = current.joints[static_cast<std::size_t>(i)];
        auto& entry = deltas[d.joint];
        entry.first += d.pitch * t;
        entry.second += d.roll * t;
    }

    rootPitch_ = previous.rootPitch * (1.0f - t) + current.rootPitch * t;
    rootLift_ = previous.rootLift * (1.0f - t) + current.rootLift * t;
    const float gaitWeight = previous.gait * (1.0f - t) + current.gait * t;

    const float stride = std::clamp(input.speed / 7.0f, 0.0f, 1.4f) * gaitWeight;
    const float swing = stride * 0.9f;
    const float cycle = input.phase * 2.0f * 3.14159265f;

    const auto rotateJoint = [&](const char* name, float pitch, float roll) {
        if (std::abs(pitch) < 1e-5f && std::abs(roll) < 1e-5f) return;

        const auto found = impl_->jointByName.find(name);
        if (found == impl_->jointByName.end()) return;

        const int joint = found->second;
        const int soa = joint / 4;
        const int lane = joint % 4;

        // SoA layout: one transform's four components are spread across four
        // vectors. Read the lane, compose the rotation, write it back.
        ozz::math::SoaTransform& transform = impl_->locals[static_cast<std::size_t>(soa)];
        float x[4], y[4], z[4], w[4];
        ozz::math::StorePtrU(transform.rotation.x, x);
        ozz::math::StorePtrU(transform.rotation.y, y);
        ozz::math::StorePtrU(transform.rotation.z, z);
        ozz::math::StorePtrU(transform.rotation.w, w);

        const Quaternion base{x[lane], y[lane], z[lane], w[lane]};
        const Quaternion delta = QuaternionMultiply(QuaternionFromAxisAngle({1, 0, 0}, pitch),
                                                    QuaternionFromAxisAngle({0, 0, 1}, roll));
        const Quaternion composed = QuaternionMultiply(base, delta);

        x[lane] = composed.x;
        y[lane] = composed.y;
        z[lane] = composed.z;
        w[lane] = composed.w;
        transform.rotation.x = ozz::math::simd_float4::LoadPtrU(x);
        transform.rotation.y = ozz::math::simd_float4::LoadPtrU(y);
        transform.rotation.z = ozz::math::simd_float4::LoadPtrU(z);
        transform.rotation.w = ozz::math::simd_float4::LoadPtrU(w);
    };

    // Walk first, state pose on top: a player who is kicking while running should
    // still have the standing leg doing something.
    const float left = std::sin(cycle);
    const float right = std::sin(cycle + 3.14159265f);

    rotateJoint("L_Thigh", left * swing, 0.0f);
    rotateJoint("R_Thigh", right * swing, 0.0f);
    rotateJoint("L_Calf", std::max(0.0f, -left) * swing * 1.2f, 0.0f);
    rotateJoint("R_Calf", std::max(0.0f, -right) * swing * 1.2f, 0.0f);
    rotateJoint("L_Upperarm", right * swing * 0.6f, 0.0f);
    rotateJoint("R_Upperarm", left * swing * 0.6f, 0.0f);

    const float breath = std::sin(input.phase * 2.0f * 3.14159265f * 0.5f) * 0.03f;
    rotateJoint("Spine01", breath - stride * 0.12f, 0.0f);

    for (const auto& [joint, delta] : deltas) {
        rotateJoint(joint.c_str(), delta.first, delta.second);
    }

    ozz::animation::LocalToModelJob job;
    job.skeleton = &impl_->skeleton;
    job.input = ozz::make_span(impl_->locals);
    job.output = ozz::make_span(impl_->models);
    if (!job.Run()) return;

    const int joints = impl_->skeleton.num_joints();
    for (int i = 0; i < joints; ++i) {
        impl_->mesh.boneMatrices[i] =
            toRaylib(impl_->models[static_cast<std::size_t>(i)] *
                     impl_->inverseBind[static_cast<std::size_t>(i)]);
    }
}

void SkinnedModel::draw(Vec3 position, float yaw, float scale, unsigned char r, unsigned char g,
                        unsigned char b) {
    if (!ready_) return;

    impl_->material.maps[MATERIAL_MAP_DIFFUSE].color = Color{r, g, b, 255};

    // Root pitch tips the body about its own feet, so a knocked-down player falls
    // over rather than sinking through the pitch, and the lift then drops them onto
    // it. The simulation still has them standing at this position with an upright
    // capsule — the visual lies down, the collision does not, which is normal and
    // occasionally visible when a shot passes over someone who looks flat.
    Matrix transform = MatrixScale(scale, scale, scale);
    if (std::abs(rootPitch_) > 1e-4f) {
        transform = MatrixMultiply(transform, MatrixRotateX(rootPitch_));
    }
    transform = MatrixMultiply(transform, MatrixRotateY(yaw));
    const float lift = rootLift_ * scale * sourceHeight_;
    transform = MatrixMultiply(
        transform, MatrixTranslate(position.x, position.y + lift, position.z));
    DrawMesh(impl_->mesh, impl_->material, transform);
}

}  // namespace fb
