// Spike: ozz-animation ⇄ raylib skinning.
//
// Throwaway code, answering one question the plan flagged in Phase 1 as the
// least-proven integration in the stack: can ozz's joint matrices drive a skinned
// mesh through raylib without fighting rlgl or forking anything?
//
// Deliberately ugly and deliberately narrow. One hardcoded model, one clip, no
// blending, no engine integration, nothing reusable. The output is a yes/no and a
// sense of how painful — and if the answer had been no, the fallback documented in
// the plan (custom skinned-mesh draw bypassing raylib's model API, or CPU skinning)
// would have been cheap to reach for at this point instead of halfway through an
// animation state machine written on top of the assumption.
//
// What it proves, in order:
//   1. glTF → gltf2ozz → runtime skeleton and animation, loaded from disk.
//   2. ozz samples the clip and produces model-space joint matrices.
//   3. Those matrices, times the inverse bind pose, reach a raylib shader and
//      deform a mesh that raylib itself uploaded.
//
// Run with --frames N --shot PATH to capture a still, which is how the headless
// box verifies it without anyone watching.

#include <raylib.h>
#include <raymath.h>
#include <rlgl.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "ozz/animation/runtime/animation.h"
#include "ozz/animation/runtime/local_to_model_job.h"
#include "ozz/animation/runtime/sampling_job.h"
#include "ozz/animation/runtime/skeleton.h"
#include "ozz/base/containers/vector.h"
#include "ozz/base/io/archive.h"
#include "ozz/base/io/stream.h"
#include "ozz/base/maths/simd_math.h"
#include "ozz/base/maths/soa_transform.h"
#include "ozz/base/span.h"

namespace {

constexpr int kMaxBones = 8;  // the cube-man has three; the shader array is padded

// The mesh the generator produced, hardcoded here rather than parsed: this spike is
// about the animation path, and a glTF mesh reader would be the one part of it that
// the real engine will not reuse (cgltf does that job in Phase 5).
struct SkinnedVertex {
    Vector3 position;
    Vector3 normal;
    unsigned char bones[4];
    float weights[4];
};

constexpr int kRings = 4;
constexpr int kCorners = 4;
constexpr float kHalf = 0.35f;

std::vector<SkinnedVertex> buildVertices() {
    std::vector<SkinnedVertex> vertices;
    for (int ring = 0; ring < kRings; ++ring) {
        const float y = static_cast<float>(ring);
        const Vector3 corners[kCorners] = {
            {-kHalf, y, -kHalf}, {kHalf, y, -kHalf}, {kHalf, y, kHalf}, {-kHalf, y, kHalf}};

        for (int c = 0; c < kCorners; ++c) {
            SkinnedVertex v{};
            v.position = corners[c];
            v.normal = Vector3Normalize({corners[c].x, 0.0f, corners[c].z});

            // Same weighting the generator wrote into the glTF: rings between joints
            // split evenly, so a bend is smooth and a skinning bug is unmissable.
            switch (ring) {
                case 0: v.bones[0] = 0; v.weights[0] = 1.0f; break;
                case 1: v.bones[0] = 0; v.bones[1] = 1; v.weights[0] = 0.5f; v.weights[1] = 0.5f; break;
                case 2: v.bones[0] = 1; v.bones[1] = 2; v.weights[0] = 0.5f; v.weights[1] = 0.5f; break;
                default: v.bones[0] = 2; v.weights[0] = 1.0f; break;
            }
            vertices.push_back(v);
        }
    }
    return vertices;
}

std::vector<unsigned short> buildIndices() {
    std::vector<unsigned short> indices;
    for (int ring = 0; ring < kRings - 1; ++ring) {
        const int base = ring * kCorners;
        for (int c = 0; c < kCorners; ++c) {
            const unsigned short a = static_cast<unsigned short>(base + c);
            const unsigned short b = static_cast<unsigned short>(base + (c + 1) % kCorners);
            const unsigned short c2 = static_cast<unsigned short>(b + kCorners);
            const unsigned short d = static_cast<unsigned short>(a + kCorners);
            for (const unsigned short i : {a, b, c2, a, c2, d}) indices.push_back(i);
        }
    }
    for (const unsigned short i : {0, 2, 1, 0, 3, 2}) indices.push_back(i);
    const unsigned short top = (kRings - 1) * kCorners;
    for (const int offset : {0, 1, 2, 0, 2, 3}) {
        indices.push_back(static_cast<unsigned short>(top + offset));
    }
    return indices;
}

Matrix toRaylib(const ozz::math::Float4x4& m) {
    // ozz stores columns as SIMD vectors; raylib's Matrix is row-major named fields.
    // Getting this transposition wrong is the classic way for a skinned mesh to
    // explode into confetti, which is exactly why it is worth proving once here.
    float values[16];
    for (int column = 0; column < 4; ++column) {
        ozz::math::StorePtrU(m.cols[column], values + column * 4);
    }
    Matrix out;
    out.m0 = values[0];  out.m4 = values[1];  out.m8 = values[2];   out.m12 = values[3];
    out.m1 = values[4];  out.m5 = values[5];  out.m9 = values[6];   out.m13 = values[7];
    out.m2 = values[8];  out.m6 = values[9];  out.m10 = values[10]; out.m14 = values[11];
    out.m3 = values[12]; out.m7 = values[13]; out.m11 = values[14]; out.m15 = values[15];

    // raylib multiplies row-vector style, so hand it the transpose of ozz's
    // column-major matrix.
    return MatrixTranspose(out);
}

bool loadOzz(const char* path, auto& object) {
    ozz::io::File file(path, "rb");
    if (!file.opened()) {
        std::fprintf(stderr, "cannot open %s\n", path);
        return false;
    }
    ozz::io::IArchive archive(&file);
    archive >> object;
    return true;
}

const char* kVertexShader = R"GLSL(#version 330
in vec3 vertexPosition;
in vec3 vertexNormal;
in vec4 vertexBoneIds;
in vec4 vertexBoneWeights;

uniform mat4 mvp;
uniform mat4 matModel;
uniform mat4 boneMatrices[8];

out vec3 fragNormal;

void main() {
    int b0 = int(vertexBoneIds.x);
    int b1 = int(vertexBoneIds.y);
    int b2 = int(vertexBoneIds.z);
    int b3 = int(vertexBoneIds.w);

    // The whole point of the spike, in four lines: the skin matrix is a weighted
    // blend of the bones' matrices, and it comes from ozz.
    mat4 skin = boneMatrices[b0] * vertexBoneWeights.x +
                boneMatrices[b1] * vertexBoneWeights.y +
                boneMatrices[b2] * vertexBoneWeights.z +
                boneMatrices[b3] * vertexBoneWeights.w;

    vec4 skinned = skin * vec4(vertexPosition, 1.0);
    fragNormal = normalize(mat3(skin) * vertexNormal);
    gl_Position = mvp * skinned;
}
)GLSL";

const char* kFragmentShader = R"GLSL(#version 330
in vec3 fragNormal;
out vec4 finalColor;

void main() {
    float light = clamp(dot(normalize(fragNormal), normalize(vec3(0.4, 0.8, 0.5))), 0.0, 1.0);
    finalColor = vec4(vec3(0.25, 0.55, 0.95) * (0.35 + 0.65 * light), 1.0);
}
)GLSL";

}  // namespace

int main(int argc, char** argv) {
    std::string skeletonPath = "skeleton.ozz";
    std::string animationPath = "bend.ozz";
    std::string shotPath;
    int shotFrame = -1;
    int exitAfter = -1;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--skeleton" && i + 1 < argc) skeletonPath = argv[++i];
        else if (arg == "--animation" && i + 1 < argc) animationPath = argv[++i];
        else if (arg == "--shot" && i + 1 < argc) shotPath = argv[++i];
        else if (arg == "--shot-frame" && i + 1 < argc) shotFrame = std::atoi(argv[++i]);
        else if (arg == "--frames" && i + 1 < argc) exitAfter = std::atoi(argv[++i]);
    }

    ozz::animation::Skeleton skeleton;
    ozz::animation::Animation animation;
    if (!loadOzz(skeletonPath.c_str(), skeleton)) return 1;
    if (!loadOzz(animationPath.c_str(), animation)) return 1;

    const int jointCount = skeleton.num_joints();
    std::printf("skeleton: %d joints, animation: %.2fs, %d tracks\n", jointCount,
                animation.duration(), animation.num_tracks());
    for (int i = 0; i < jointCount; ++i) {
        std::printf("  joint %d: %s (parent %d)\n", i, skeleton.joint_names()[i],
                    skeleton.joint_parents()[i]);
    }
    if (jointCount > kMaxBones) {
        std::fprintf(stderr, "spike only handles %d bones\n", kMaxBones);
        return 1;
    }

    ozz::vector<ozz::math::SoaTransform> localTransforms(skeleton.num_soa_joints());
    ozz::vector<ozz::math::Float4x4> modelMatrices(jointCount);
    ozz::animation::SamplingJob::Context context(jointCount);

    // The inverse bind pose, computed from the skeleton's own rest pose rather than
    // read from the file. ozz does not store inverse binds in the skeleton — its
    // samples carry them in ozz's mesh format, which this spike does not use — and
    // inverting the rest pose is the same thing by construction.
    ozz::vector<ozz::math::Float4x4> inverseBind(jointCount);
    {
        ozz::animation::LocalToModelJob restJob;
        restJob.skeleton = &skeleton;
        restJob.input = skeleton.joint_rest_poses();
        restJob.output = ozz::make_span(modelMatrices);
        if (!restJob.Run()) {
            std::fprintf(stderr, "rest pose LocalToModelJob failed\n");
            return 1;
        }
        for (int i = 0; i < jointCount; ++i) {
            inverseBind[i] = Invert(modelMatrices[i], nullptr);
        }
    }

    InitWindow(1280, 720, "ozz x raylib skinning spike");
    SetTargetFPS(60);

    const std::vector<SkinnedVertex> vertices = buildVertices();
    const std::vector<unsigned short> indices = buildIndices();

    Mesh mesh{};
    mesh.vertexCount = static_cast<int>(vertices.size());
    mesh.triangleCount = static_cast<int>(indices.size() / 3);
    mesh.vertices = static_cast<float*>(MemAlloc(vertices.size() * 3 * sizeof(float)));
    mesh.normals = static_cast<float*>(MemAlloc(vertices.size() * 3 * sizeof(float)));
    mesh.boneIds = static_cast<unsigned char*>(MemAlloc(vertices.size() * 4));
    mesh.boneWeights = static_cast<float*>(MemAlloc(vertices.size() * 4 * sizeof(float)));
    mesh.indices = static_cast<unsigned short*>(MemAlloc(indices.size() * sizeof(unsigned short)));

    for (std::size_t i = 0; i < vertices.size(); ++i) {
        mesh.vertices[i * 3 + 0] = vertices[i].position.x;
        mesh.vertices[i * 3 + 1] = vertices[i].position.y;
        mesh.vertices[i * 3 + 2] = vertices[i].position.z;
        mesh.normals[i * 3 + 0] = vertices[i].normal.x;
        mesh.normals[i * 3 + 1] = vertices[i].normal.y;
        mesh.normals[i * 3 + 2] = vertices[i].normal.z;
        for (int b = 0; b < 4; ++b) {
            mesh.boneIds[i * 4 + b] = vertices[i].bones[b];
            mesh.boneWeights[i * 4 + b] = vertices[i].weights[b];
        }
    }
    std::memcpy(mesh.indices, indices.data(), indices.size() * sizeof(unsigned short));

    // The skinning matrices go on the mesh, not straight to the shader. rlgl's
    // rlSetUniformMatrices writes to whatever program is *currently bound*, and
    // DrawMesh binds the material's shader itself — so uploading before the call
    // sent the matrices nowhere, the uniform array stayed zero, and every vertex
    // collapsed to the origin. Invisible, with no GL error. Handing them to
    // DrawMesh via mesh.boneMatrices is the supported path.
    mesh.boneCount = kMaxBones;
    mesh.boneMatrices = static_cast<Matrix*>(MemAlloc(kMaxBones * sizeof(Matrix)));
    for (int i = 0; i < kMaxBones; ++i) mesh.boneMatrices[i] = MatrixIdentity();

    UploadMesh(&mesh, false);

    Shader shader = LoadShaderFromMemory(kVertexShader, kFragmentShader);
    // raylib finds this itself by name when the shader is loaded; checked here only
    // so a typo in the uniform name fails loudly rather than rendering nothing.
    if (shader.locs[SHADER_LOC_BONE_MATRICES] < 0) {
        std::fprintf(stderr, "shader has no boneMatrices uniform\n");
        return 1;
    }

    Material material = LoadMaterialDefault();
    material.shader = shader;

    std::printf("shader %u attribs: pos=%d normal=%d boneIds=%d boneWeights=%d bones=%d\n",
                shader.id, shader.locs[SHADER_LOC_VERTEX_POSITION],
                shader.locs[SHADER_LOC_VERTEX_NORMAL], shader.locs[SHADER_LOC_VERTEX_BONEIDS],
                shader.locs[SHADER_LOC_VERTEX_BONEWEIGHTS],
                shader.locs[SHADER_LOC_BONE_MATRICES]);
    std::printf("mesh: vao=%u verts=%d tris=%d\n", mesh.vaoId, mesh.vertexCount,
                mesh.triangleCount);

    Camera3D camera{};
    camera.position = {4.5f, 3.0f, 4.5f};
    camera.target = {0.0f, 1.5f, 0.0f};
    camera.up = {0.0f, 1.0f, 0.0f};
    camera.fovy = 45.0f;
    camera.projection = CAMERA_PERSPECTIVE;

    float clock = 0.0f;
    int frame = 0;
    bool reported = false;

    while (!WindowShouldClose()) {
        clock += GetFrameTime();
        const float ratio = std::fmod(clock, animation.duration()) / animation.duration();

        ozz::animation::SamplingJob samplingJob;
        samplingJob.animation = &animation;
        samplingJob.context = &context;
        samplingJob.ratio = ratio;
        samplingJob.output = ozz::make_span(localTransforms);
        if (!samplingJob.Run()) {
            std::fprintf(stderr, "SamplingJob failed\n");
            break;
        }

        ozz::animation::LocalToModelJob toModel;
        toModel.skeleton = &skeleton;
        toModel.input = ozz::make_span(localTransforms);
        toModel.output = ozz::make_span(modelMatrices);
        if (!toModel.Run()) {
            std::fprintf(stderr, "LocalToModelJob failed\n");
            break;
        }

        Matrix* skinning = mesh.boneMatrices;
        for (int i = 0; i < kMaxBones; ++i) skinning[i] = MatrixIdentity();
        for (int i = 0; i < jointCount; ++i) {
            skinning[i] = toRaylib(modelMatrices[i] * inverseBind[i]);
        }

        if (!reported) {
            // Printed once so the headless run has something to assert on besides a
            // picture: at rest every skinning matrix is the identity, and it is not
            // for long.
            std::printf("frame 0 skin[1] row0: %.3f %.3f %.3f %.3f\n", skinning[1].m0,
                        skinning[1].m4, skinning[1].m8, skinning[1].m12);
            reported = true;
        }

        BeginDrawing();
        ClearBackground(Color{18, 20, 26, 255});
        BeginMode3D(camera);

        DrawGrid(10, 1.0f);
        DrawMesh(mesh, material, MatrixIdentity());



        // The skeleton drawn straight from ozz's model matrices, so a mesh that
        // does not follow the bones is obvious rather than merely suspicious.
        for (int i = 0; i < jointCount; ++i) {
            float values[16];
            for (int column = 0; column < 4; ++column) {
                ozz::math::StorePtrU(modelMatrices[i].cols[column], values + column * 4);
            }
            const Vector3 at{values[12], values[13], values[14]};
            DrawSphere(at, 0.08f, YELLOW);

            const int parent = skeleton.joint_parents()[i];
            if (parent < 0) continue;
            float parentValues[16];
            for (int column = 0; column < 4; ++column) {
                ozz::math::StorePtrU(modelMatrices[parent].cols[column],
                                     parentValues + column * 4);
            }
            DrawLine3D(at, Vector3{parentValues[12], parentValues[13], parentValues[14]}, ORANGE);
        }

        EndMode3D();

        DrawText(TextFormat("ozz %d joints  |  t = %.2fs / %.2fs", jointCount,
                            ratio * animation.duration(), animation.duration()),
                 20, 20, 20, RAYWHITE);
        DrawFPS(20, 50);
        EndDrawing();

        ++frame;
        if (!shotPath.empty() && frame == shotFrame) TakeScreenshot(shotPath.c_str());
        if (exitAfter > 0 && frame >= exitAfter) break;
    }

    UnloadShader(shader);
    UnloadMesh(mesh);
    CloseWindow();

    std::printf("spike finished after %d frames\n", frame);
    return 0;
}
