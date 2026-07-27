# Spike: ozz-animation ⇄ raylib skinning

**Question:** can ozz's joint matrices drive a skinned mesh through raylib, without
fighting `rlgl` or forking anything?

**Answer: yes.** No fallback needed. The plan (IMPLEMENTATION_PLAN.md Phase 1)
documented two escape hatches if this went badly — a custom skinned-mesh draw
bypassing raylib's model API, or CPU skinning for placeholder art — and neither is
required. raylib 5.5 supports 4-influence GPU skinning natively, and ozz's output
feeds it directly.

![skinned cube-man mid-bend](skinned.png)

The blue column is a skinned mesh; the yellow spheres and orange lines are the
joints drawn straight from ozz's model-space matrices. The mesh follows the bones,
including the smooth blend across the ring that is weighted 50/50 between two of
them.

## Running it

```sh
cmake -S tools/spikes/ozz_raylib -B build/spike -DCMAKE_BUILD_TYPE=Release
cmake --build build/spike
cd tools/spikes/ozz_raylib && ../../../build/spike/ozz_raylib_spike
```

Headless, with a capture:

```sh
xvfb-run -a ../../../build/spike/ozz_raylib_spike --shot out.png --shot-frame 45 --frames 50
```

The spike is standalone: it is not part of the engine build, and nothing in the
engine depends on it, so the main tree pays nothing for ozz until Phase 5 decides
to.

## The asset

There is no art pipeline and no rigged model, so `make_cubeman.py` generates one: a
four-ring column skinned to three joints (`hips` → `chest` → `head`), bending 55°
at the middle over two seconds. Small enough to read, and it exercises the parts of
glTF the real pipeline will use — skin, inverse bind matrices, `JOINTS_0`/
`WEIGHTS_0`, and a rotation animation.

`cubeman.gltf`, `skeleton.ozz` and `bend.ozz` are committed so the spike runs
without rebuilding the toolchain. To regenerate:

```sh
python3 make_cubeman.py cubeman.gltf
gltf2ozz --file=cubeman.gltf          # writes skeleton.ozz and bend.ozz
```

## What was actually learned

**ozz builds from source cleanly, tools included.** `ozz_build_fbx=OFF` avoids the
FBX SDK entirely; `ozz_build_gltf=ON ozz_build_tools=ON` produces `gltf2ozz`. The
vcpkg port is noted in the plan as lacking the tools, and that holds — the
converter has to be built from source, but it is one CMake invocation with no
external dependencies.

**`gltf2ozz` needs no configuration for the common case.** Pointed at a plain glTF
with a base64 data-URI buffer, it emitted `skeleton.ozz` and one animation named
after the clip. It prints "No configuration provided, using default configuration"
and does the obvious thing.

**ozz does not store inverse bind matrices in the skeleton.** Its own samples carry
them in ozz's mesh format, which a game with its own mesh pipeline will not use.
The spike computes them instead by running `LocalToModelJob` over
`skeleton.joint_rest_poses()` and inverting — the same matrices by construction, and
one less file format to depend on.

**Matrix conversion is a transpose.** `ozz::math::Float4x4` is four SIMD columns;
raylib's `Matrix` is named fields it multiplies row-vector style. Store each ozz
column, lay it out, transpose. Wrong here and the mesh explodes into confetti,
which at least fails loudly.

**The one real trap, and it fails silently.** `rlSetUniformMatrices` writes to the
*currently bound* GL program, and `DrawMesh` binds the material's shader itself.
Uploading the bone matrices before calling `DrawMesh` therefore sends them nowhere:
the uniform array stays zero, every vertex collapses to the origin, and the mesh
vanishes with no GL error and no warning. The supported path is to put them on the
mesh —

```c
mesh.boneCount = kMaxBones;
mesh.boneMatrices = MemAlloc(kMaxBones * sizeof(Matrix));   // filled each frame
DrawMesh(mesh, material, MatrixIdentity());                 // uploads them for you
```

— which is what raylib's own animation path does. Worth knowing before Phase 5, and
worth a control draw (the same mesh through the default shader) as the first
debugging step when a skinned mesh is invisible: it splits "the mesh is wrong" from
"the shader is wrong" in one frame.

**Vertex attributes come for free.** Set `mesh.boneIds` (4 × `unsigned char`) and
`mesh.boneWeights` (4 × `float`) before `UploadMesh` and raylib uploads them to the
locations its shaders expect; declaring `in vec4 vertexBoneIds` and
`in vec4 vertexBoneWeights` in the vertex shader is enough to receive them.

## What this does *not* answer

- **Cost at real scale.** Three joints and one character prove correctness, not
  performance. Ten characters at ~40 joints each is the number Phase 5 has to
  measure, along with whether sampling belongs on a worker.
- **Blending.** One clip, no blend space, no layers. ozz has the jobs for both; the
  spike does not touch them.
- **Attachments.** Nothing here parents a ball or an item to a joint.
- **Art.** The cube-man is a placeholder for a placeholder. Phase 5 still needs a
  real rig, and the shared-skeleton assumption across all characters is untested.
