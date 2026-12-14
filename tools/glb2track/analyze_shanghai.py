#!/usr/bin/env python3
"""Analyze shanghai_compressed.glb: classify materials, find road-like geometry."""
from __future__ import annotations

import json
import re
import struct
from collections import defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
GLB = ROOT / ".deps" / "shanghai_extract" / "source" / "shanghai_compressed.glb"

COMP_SIZE = {5120: 1, 5121: 1, 5122: 2, 5123: 2, 5125: 4, 5126: 4}
COMP_FMT = {5120: "b", 5121: "B", 5122: "h", 5123: "H", 5125: "I", 5126: "f"}
NUM_COMPONENTS = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}

ROAD_KW = re.compile(
    r"asphalt|asf\b|asf_|road|track|raceline|skid|whiteline|groove|"
    r"rumble|kerb|transition|pit\b|pit_|new_line|PAT_asf",
    re.I,
)


def read_glb(path: Path):
    data = path.read_bytes()
    magic, _ver, length = struct.unpack_from("<III", data, 0)
    assert magic == 0x46546C67, "not GLB"
    off = 12
    gltf = None
    bin_chunk = None
    while off < length:
        clen, ctype = struct.unpack_from("<II", data, off)
        chunk = data[off + 8 : off + 8 + clen]
        if ctype == 0x4E4F534A:
            gltf = json.loads(chunk)
        elif ctype == 0x004E4942:
            bin_chunk = chunk
        off += 8 + clen
    return gltf, bin_chunk


def accessor_values(gltf, bin_chunk, index):
    acc = gltf["accessors"][index]
    view = gltf["bufferViews"][acc["bufferView"]]
    comp_size = COMP_SIZE[acc["componentType"]]
    ncomp = NUM_COMPONENTS[acc["type"]]
    stride = view.get("byteStride") or comp_size * ncomp
    base = view.get("byteOffset", 0) + acc.get("byteOffset", 0)
    fmt = COMP_FMT[acc["componentType"]]
    out = []
    for i in range(acc["count"]):
        vals = struct.unpack_from("<" + fmt * ncomp, bin_chunk, base + i * stride)
        out.append(tuple(float(v) for v in vals))
    return out


def image_name(gltf, mat):
    pbr = mat.get("pbrMetallicRoughness", {})
    tex = pbr.get("baseColorTexture")
    if not tex:
        return None
    t = gltf["textures"][tex["index"]]
    img = gltf["images"][t["source"]]
    return img.get("uri") or img.get("name") or f"img{t['source']}"


def main():
    gltf, bin_chunk = read_glb(GLB)
    mats = gltf["materials"]
    meshes = gltf["meshes"]
    print(f"file={GLB}")
    print(f"materials={len(mats)} meshes={len(meshes)}")

    # Per-material prim count + tris + world-ish bbox (local, no node xform — single node)
    node = gltf["nodes"][0]
    print("node0:", {k: node[k] for k in node if k != "mesh"})
    if "matrix" in node:
        print("matrix present, will apply")

    stats = []  # (mat_idx, name, prims, tris, verts, bbox)
    for mi, mat in enumerate(mats):
        name = mat.get("name", f"mat{mi}")
        tex = image_name(gltf, mat)
        prims = 0
        tris = 0
        verts = 0
        mn = [1e30] * 3
        mx = [-1e30] * 3
        for mesh in meshes:
            for p in mesh.get("primitives", []):
                if p.get("material", -1) != mi:
                    continue
                prims += 1
                if "indices" in p:
                    tris += gltf["accessors"][p["indices"]]["count"] // 3
                pos = p.get("attributes", {}).get("POSITION")
                if pos is None:
                    continue
                acc = gltf["accessors"][pos]
                verts += acc["count"]
                if acc.get("min") and acc.get("max"):
                    for i in range(3):
                        mn[i] = min(mn[i], acc["min"][i])
                        mx[i] = max(mx[i], acc["max"][i])
        if prims == 0:
            continue
        stats.append((mi, name, tex, prims, tris, verts, mn, mx))

    stats.sort(key=lambda s: -s[4])
    print("\n=== TOP MATERIALS BY TRIS ===")
    for mi, name, tex, prims, tris, verts, mn, mx in stats[:40]:
        size = [round(mx[i] - mn[i], 1) for i in range(3)]
        center = [round((mn[i] + mx[i]) / 2, 1) for i in range(3)]
        print(
            f"[{mi:3d}] tris={tris:8d} verts={verts:8d} prims={prims:3d} "
            f"name={name!r} tex={tex!r} size={size} center={center}"
        )

    print("\n=== ROAD-LIKE MATERIALS ===")
    road_stats = []
    for mi, name, tex, prims, tris, verts, mn, mx in stats:
        blob = f"{name} {tex or ''}"
        if ROAD_KW.search(blob):
            road_stats.append((mi, name, tex, prims, tris, verts, mn, mx))
            size = [round(mx[i] - mn[i], 1) for i in range(3)]
            print(
                f"[{mi:3d}] tris={tris:8d} verts={verts:8d} "
                f"name={name!r} tex={tex!r} size={size}"
            )
    print(f"road-like materials: {len(road_stats)}, total tris={sum(s[4] for s in road_stats)}")

    # Dump full material list for manual review
    out = Path(__file__).with_name("materials_report.txt")
    with out.open("w", encoding="utf-8") as f:
        for mi, name, tex, prims, tris, verts, mn, mx in stats:
            f.write(f"{mi}\t{tris}\t{verts}\t{name}\t{tex}\t{mn}\t{mx}\n")
    print(f"wrote {out}")


if __name__ == "__main__":
    main()
