#!/usr/bin/env python3
"""Generates the rigged glTF the spike animates.

The plan calls for a "rigged glTF cube-man", and there is no art pipeline yet, so
the model is generated rather than authored: a four-ring column skinned to three
joints, bending at the middle. Small, readable, and it exercises exactly the parts
of glTF the real pipeline will use — skin, inverse bind matrices, joint/weight
vertex attributes and a rotation animation — without depending on a DCC tool or on
someone else's licence.
"""

import base64
import json
import math
import struct

RINGS = 4          # y = 0, 1, 2, 3
CORNERS = 4
HALF = 0.35

def ring_vertices(y, half):
    return [(-half, y, -half), (half, y, -half), (half, y, half), (-half, y, half)]

positions = []
joints = []
weights = []

for ring in range(RINGS):
    positions.extend(ring_vertices(float(ring), HALF))
    # Each ring is bound to the joint it sits on, and the ones between joints are
    # split evenly — enough of a blend that a bend is visibly smooth rather than a
    # hinge, which is what makes a skinning bug obvious on screen.
    for _ in range(CORNERS):
        if ring == 0:
            joints.append((0, 0, 0, 0)); weights.append((1.0, 0.0, 0.0, 0.0))
        elif ring == 1:
            joints.append((0, 1, 0, 0)); weights.append((0.5, 0.5, 0.0, 0.0))
        elif ring == 2:
            joints.append((1, 2, 0, 0)); weights.append((0.5, 0.5, 0.0, 0.0))
        else:
            joints.append((2, 0, 0, 0)); weights.append((1.0, 0.0, 0.0, 0.0))

indices = []
for ring in range(RINGS - 1):
    base = ring * CORNERS
    for c in range(CORNERS):
        a = base + c
        b = base + (c + 1) % CORNERS
        c2 = b + CORNERS
        d = a + CORNERS
        indices.extend([a, b, c2, a, c2, d])
# Caps, so the shape reads as solid from above and below.
indices.extend([0, 2, 1, 0, 3, 2])
top = (RINGS - 1) * CORNERS
indices.extend([top, top + 1, top + 2, top, top + 2, top + 3])

# Flat-ish normals pointing away from the column axis; good enough to light it.
normals = []
for (x, y, z) in positions:
    length = math.sqrt(x * x + z * z) or 1.0
    normals.append((x / length, 0.0, z / length))

# Joints rest at y = 0, 1, 2, so the inverse bind matrix is a translation back to
# the origin. Column-major, as glTF requires.
inverse_binds = []
for j in range(3):
    inverse_binds.append([
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, -float(j), 0, 1,
    ])

# A two-second bend and return, sampled at three keys. Rotations are about Z so the
# column folds sideways — the most legible possible failure if skinning is wrong.
times = [0.0, 1.0, 2.0]
def quat_z(degrees):
    half = math.radians(degrees) * 0.5
    return (0.0, 0.0, math.sin(half), math.cos(half))

mid_rotations = [quat_z(0.0), quat_z(55.0), quat_z(0.0)]
top_rotations = [quat_z(0.0), quat_z(35.0), quat_z(0.0)]

blobs = []
def add(data, target=None):
    offset = sum(len(b[0]) for b in blobs)
    pad = (4 - (offset % 4)) % 4
    if pad:
        blobs.append((b"\0" * pad, None))
        offset += pad
    blobs.append((data, target))
    return offset, len(data)

pos_bytes = b"".join(struct.pack("<3f", *p) for p in positions)
nrm_bytes = b"".join(struct.pack("<3f", *n) for n in normals)
jnt_bytes = b"".join(struct.pack("<4H", *j) for j in joints)
wgt_bytes = b"".join(struct.pack("<4f", *w) for w in weights)
idx_bytes = b"".join(struct.pack("<H", i) for i in indices)
ibm_bytes = b"".join(struct.pack("<16f", *m) for m in inverse_binds)
time_bytes = b"".join(struct.pack("<f", t) for t in times)
mid_bytes = b"".join(struct.pack("<4f", *q) for q in mid_rotations)
top_bytes = b"".join(struct.pack("<4f", *q) for q in top_rotations)

views = []
def view(data, target=None):
    offset, length = add(data, target)
    entry = {"buffer": 0, "byteOffset": offset, "byteLength": length}
    if target:
        entry["target"] = target
    views.append(entry)
    return len(views) - 1

v_pos = view(pos_bytes, 34962)
v_nrm = view(nrm_bytes, 34962)
v_jnt = view(jnt_bytes, 34962)
v_wgt = view(wgt_bytes, 34962)
v_idx = view(idx_bytes, 34963)
v_ibm = view(ibm_bytes)
v_time = view(time_bytes)
v_mid = view(mid_bytes)
v_top = view(top_bytes)

xs = [p[0] for p in positions]
ys = [p[1] for p in positions]
zs = [p[2] for p in positions]

accessors = [
    {"bufferView": v_pos, "componentType": 5126, "count": len(positions), "type": "VEC3",
     "min": [min(xs), min(ys), min(zs)], "max": [max(xs), max(ys), max(zs)]},
    {"bufferView": v_nrm, "componentType": 5126, "count": len(normals), "type": "VEC3"},
    {"bufferView": v_jnt, "componentType": 5123, "count": len(joints), "type": "VEC4"},
    {"bufferView": v_wgt, "componentType": 5126, "count": len(weights), "type": "VEC4"},
    {"bufferView": v_idx, "componentType": 5123, "count": len(indices), "type": "SCALAR"},
    {"bufferView": v_ibm, "componentType": 5126, "count": 3, "type": "MAT4"},
    {"bufferView": v_time, "componentType": 5126, "count": len(times), "type": "SCALAR",
     "min": [min(times)], "max": [max(times)]},
    {"bufferView": v_mid, "componentType": 5126, "count": len(mid_rotations), "type": "VEC4"},
    {"bufferView": v_top, "componentType": 5126, "count": len(top_rotations), "type": "VEC4"},
]

gltf = {
    "asset": {"version": "2.0", "generator": "footie-bonanza cube-man generator"},
    "scene": 0,
    "scenes": [{"nodes": [0, 3]}],
    "nodes": [
        {"name": "hips", "translation": [0, 0, 0], "children": [1]},
        {"name": "chest", "translation": [0, 1, 0], "children": [2]},
        {"name": "head", "translation": [0, 1, 0]},
        {"name": "cubeman", "mesh": 0, "skin": 0},
    ],
    "meshes": [{
        "name": "cubeman",
        "primitives": [{
            "attributes": {"POSITION": 0, "NORMAL": 1, "JOINTS_0": 2, "WEIGHTS_0": 3},
            "indices": 4,
        }],
    }],
    "skins": [{"name": "rig", "inverseBindMatrices": 5, "joints": [0, 1, 2], "skeleton": 0}],
    "animations": [{
        "name": "bend",
        "samplers": [
            {"input": 6, "output": 7, "interpolation": "LINEAR"},
            {"input": 6, "output": 8, "interpolation": "LINEAR"},
        ],
        "channels": [
            {"sampler": 0, "target": {"node": 1, "path": "rotation"}},
            {"sampler": 1, "target": {"node": 2, "path": "rotation"}},
        ],
    }],
    "bufferViews": views,
    "accessors": accessors,
}

payload = b"".join(b for b, _ in blobs)
gltf["buffers"] = [{
    "byteLength": len(payload),
    "uri": "data:application/octet-stream;base64," + base64.b64encode(payload).decode(),
}]

import sys
out = sys.argv[1] if len(sys.argv) > 1 else "cubeman.gltf"
with open(out, "w") as f:
    json.dump(gltf, f, indent=1)
print(f"wrote {out}: {len(positions)} verts, {len(indices) // 3} tris, 3 joints")
