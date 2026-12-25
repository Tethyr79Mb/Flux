#!/usr/bin/env python3
# Construit Engine/assets/editeur/Sphere.glb : la sphère des vignettes des matériaux de l'éditeur (ModelThumbnails),
# qui porte le matériau multicouche par son unique matériau glTF « Sphere ». Même sphère que celle du moteur
# (BuildSphere, ModelCache.cpp) : diamètre 1 m, 64 méridiens x 32 parallèles, image enroulée une fois autour.
#     python Engine/tools/MakeSphere.py
import json
import math
import struct
from pathlib import Path

SEGMENTS = 64
RINGS = 32

positions, normals, uvs, indices = [], [], [], []
for ring in range(RINGS + 1):
    v = ring / RINGS
    polar = v * math.pi  # 0 en haut
    for segment in range(SEGMENTS + 1):
        u = segment / SEGMENTS
        azimuth = u * 2.0 * math.pi
        n = (math.sin(polar) * math.cos(azimuth), math.cos(polar), -math.sin(polar) * math.sin(azimuth))
        normals.append(n)
        positions.append(tuple(c * 0.5 for c in n))
        uvs.append((u, v))
for ring in range(RINGS):
    for segment in range(SEGMENTS):
        a = ring * (SEGMENTS + 1) + segment
        b = a + SEGMENTS + 1
        # Antihoraire vu de l'extérieur ; pas de triangle aplati aux pôles.
        if ring != 0:
            indices += [a, b, a + 1]
        if ring != RINGS - 1:
            indices += [a + 1, b, b + 1]

def pack(fmt, rows):
    return b"".join(struct.pack(fmt, *row) for row in rows)

chunks = [pack("<3f", positions), pack("<3f", normals), pack("<2f", uvs), struct.pack(f"<{len(indices)}H", *indices)]
views, offset, blob = [], 0, b""
for chunk in chunks:
    views.append({"buffer": 0, "byteOffset": offset, "byteLength": len(chunk)})
    blob += chunk
    while len(blob) % 4:
        blob += b"\0"
    offset = len(blob)
count = len(positions)
gltf = {
    "asset": {"version": "2.0", "generator": "Engine/tools/MakeSphere.py"},
    "scene": 0,
    "scenes": [{"nodes": [0]}],
    "nodes": [{"name": "Sphere", "mesh": 0}],
    "meshes": [{"name": "Sphere", "primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2},
                                                  "indices": 3, "material": 0}]}],
    "materials": [{"name": "Sphere", "pbrMetallicRoughness": {"baseColorFactor": [0.8, 0.8, 0.8, 1.0],
                                                              "metallicFactor": 0.0, "roughnessFactor": 0.5}}],
    "buffers": [{"byteLength": len(blob)}],
    "bufferViews": views,
    "accessors": [
        {"bufferView": 0, "componentType": 5126, "count": count, "type": "VEC3",
         "min": [-0.5, -0.5, -0.5], "max": [0.5, 0.5, 0.5]},
        {"bufferView": 1, "componentType": 5126, "count": count, "type": "VEC3"},
        {"bufferView": 2, "componentType": 5126, "count": count, "type": "VEC2"},
        {"bufferView": 3, "componentType": 5123, "count": len(indices), "type": "SCALAR"},
    ],
}
text = json.dumps(gltf, separators=(",", ":")).encode()
while len(text) % 4:
    text += b" "
glb = struct.pack("<III", 0x46546C67, 2, 12 + 8 + len(text) + 8 + len(blob))
glb += struct.pack("<II", len(text), 0x4E4F534A) + text
glb += struct.pack("<II", len(blob), 0x004E4942) + blob
out = Path(__file__).resolve().parents[1] / "assets" / "editeur" / "Sphere.glb"
out.write_bytes(glb)
print(f"{out} : {count} sommets, {len(indices) // 3} triangles, {len(glb)} octets")
