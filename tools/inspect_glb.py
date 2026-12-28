#!/usr/bin/env python3
"""Standalone GLB inspector -- standard library only, no third-party packages.

Parses the GLB container by hand (12-byte header + chunk table), then reads the
JSON chunk's scene graph and the BIN chunk's accessors to report what a model
actually contains:

  * glTF asset version / generator
  * mesh and primitive counts
  * total vertices and total triangles (per primitive, honouring index buffers)
  * world-space bounding box (all primitive AABBs transformed by node matrices)
  * up-axis verdict (glTF is spec'd Y-up; flags data baked the other way round)
  * node transform scale magnitudes
  * texture / image inventory

Units: glTF declares metres. The reported box is therefore in metres *as the
file states them* -- whether the numbers are realistic is the caller's call, so
the tool prints the measured extents and lets `--expect` compare them.

Usage:
    python tools/inspect_glb.py path/to/model.glb
    python tools/inspect_glb.py assets/import/car_2025/*.glb --json
    python tools/inspect_glb.py model.glb --expect 5.0,5.6,1.9,2.0

Exit code: 0 ok, 1 unreadable file, 2 --expect mismatch.
"""

import json
import math
import struct
import sys
from pathlib import Path

GLB_MAGIC = 0x46546C67
CHUNK_JSON = 0x4E4F534A
CHUNK_BIN = 0x004E4942

COMPONENT = {5120: ("b", 1), 5121: ("B", 1), 5122: ("h", 2),
             5123: ("H", 2), 5125: ("I", 4), 5126: ("f", 4)}
NCOMP = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT2": 4, "MAT3": 9, "MAT4": 16}
PRIM_TRIANGLES, PRIM_STRIP, PRIM_FAN = 4, 5, 6


# --------------------------------------------------------------------------- GLB

def read_glb(path):
    """Return (version, gltf_json, bin_chunk). Raises ValueError on bad container."""
    data = Path(path).read_bytes()
    if len(data) < 12:
        raise ValueError("file shorter than the 12-byte GLB header")
    magic, version, length = struct.unpack_from("<III", data, 0)
    if magic != GLB_MAGIC:
        raise ValueError("not a GLB: magic 0x%08X (expected 0x46546C67 'glTF')" % magic)
    if length != len(data):
        # Not fatal -- some exporters leave the field stale -- but worth saying.
        length = len(data)

    gltf, binary = None, b""
    off = 12
    while off + 8 <= length:
        clen, ctype = struct.unpack_from("<II", data, off)
        off += 8
        chunk = data[off:off + clen]
        off += clen
        if ctype == CHUNK_JSON and gltf is None:
            gltf = json.loads(chunk.decode("utf-8").rstrip("\x00 \t\r\n"))
        elif ctype == CHUNK_BIN and not binary:
            binary = chunk
    if gltf is None:
        raise ValueError("no JSON chunk found")
    return version, gltf, binary


# ------------------------------------------------------------------- 4x4 matrices
# glTF stores matrices column-major: m[0..3] = column 0.

IDENTITY = (1.0, 0, 0, 0, 0, 1.0, 0, 0, 0, 0, 1.0, 0, 0, 0, 0, 1.0)


def mat_mul(a, b):
    out = [0.0] * 16
    for col in range(4):
        for row in range(4):
            out[col * 4 + row] = sum(a[k * 4 + row] * b[col * 4 + k] for k in range(4))
    return tuple(out)


def mat_from_trs(node):
    if "matrix" in node:
        return tuple(float(v) for v in node["matrix"])
    tx, ty, tz = node.get("translation", (0.0, 0.0, 0.0))
    qx, qy, qz, qw = node.get("rotation", (0.0, 0.0, 0.0, 1.0))
    sx, sy, sz = node.get("scale", (1.0, 1.0, 1.0))

    xx, yy, zz = qx * qx, qy * qy, qz * qz
    xy, xz, yz = qx * qy, qx * qz, qy * qz
    wx, wy, wz = qw * qx, qw * qy, qw * qz
    rot = (
        1 - 2 * (yy + zz), 2 * (xy + wz), 2 * (xz - wy), 0.0,
        2 * (xy - wz), 1 - 2 * (xx + zz), 2 * (yz + wx), 0.0,
        2 * (xz + wy), 2 * (yz - wx), 1 - 2 * (xx + yy), 0.0,
        0.0, 0.0, 0.0, 1.0,
    )
    scale = (sx, 0.0, 0.0, 0.0, 0.0, sy, 0.0, 0.0, 0.0, 0.0, sz, 0.0, 0.0, 0.0, 0.0, 1.0)
    trans = (1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, tx, ty, tz, 1.0)
    return mat_mul(trans, mat_mul(rot, scale))


def mat_scale_of(m):
    """Largest column length of the 3x3 block -- a node's effective scale magnitude."""
    cols = []
    for c in range(3):
        v = (m[c * 4], m[c * 4 + 1], m[c * 4 + 2])
        cols.append(math.sqrt(sum(x * x for x in v)))
    return max(cols) if cols else 1.0


def transform_point(m, p):
    x, y, z = p
    return (m[0] * x + m[4] * y + m[8] * z + m[12],
            m[1] * x + m[5] * y + m[9] * z + m[13],
            m[2] * x + m[6] * y + m[10] * z + m[14])


# --------------------------------------------------------------------- accessors

def accessor_size(gltf, index):
    acc = gltf["accessors"][index]
    return acc["count"] * NCOMP.get(acc["type"], 1)


def read_accessor(gltf, binary, index):
    """Decode an accessor into a flat list of tuples (no sparse support)."""
    acc = gltf["accessors"][index]
    n = NCOMP.get(acc["type"], 1)
    fmt, csize = COMPONENT[acc["componentType"]]
    count = acc["count"]

    if "bufferView" not in acc:
        return [tuple([0.0] * n)] * count

    view = gltf["bufferViews"][acc["bufferView"]]
    start = view.get("byteOffset", 0) + acc.get("byteOffset", 0)
    stride = view.get("byteStride") or n * csize
    out = []
    for i in range(count):
        base = start + i * stride
        vals = struct.unpack_from("<" + fmt * n, binary, base)
        out.append(vals)
    return out


def accessor_bounds(gltf, binary, index):
    """Local AABB of a POSITION accessor: min/max if present, else decoded."""
    acc = gltf["accessors"][index]
    if "min" in acc and "max" in acc and len(acc["min"]) == 3:
        return tuple(acc["min"]), tuple(acc["max"])
    pts = read_accessor(gltf, binary, index)
    if not pts:
        return None
    lo = [min(p[i] for p in pts) for i in range(3)]
    hi = [max(p[i] for p in pts) for i in range(3)]
    return tuple(lo), tuple(hi)


# ------------------------------------------------------------------- scene graph

def walk_nodes(gltf, on_node):
    """Depth-first over the default scene, calling on_node(node, world_matrix, index)."""
    nodes = gltf.get("nodes", [])
    if not nodes:
        return
    scene_index = gltf.get("scene", 0)
    scenes = gltf.get("scenes") or [{"nodes": list(range(len(nodes)))}]
    if scene_index >= len(scenes):
        scene_index = 0
    explicit_children = {c for node in nodes for c in node.get("children", [])}
    roots = scenes[scene_index].get("nodes") or [i for i in range(len(nodes))
                                                 if i not in explicit_children]
    seen = set()

    def visit(index, parent):
        if index in seen or index >= len(nodes):
            return
        seen.add(index)
        node = nodes[index]
        world = mat_mul(parent, mat_from_trs(node))
        on_node(node, world, index)
        for child in node.get("children", []):
            visit(child, world)

    for root in roots:
        visit(root, IDENTITY)


# ----------------------------------------------------------------------- inspect

def inspect(path):
    version, gltf, binary = read_glb(path)
    meshes = gltf.get("meshes", [])
    primitive_stats = []
    aabb = None
    tris_by_mode = {}
    unindexed = 0

    def on_node(node, world, index):
        nonlocal aabb
        if "mesh" not in node:
            return
        mesh = meshes[node["mesh"]]
        for prim in mesh.get("primitives", []):
            pos_index = prim.get("attributes", {}).get("POSITION")
            if pos_index is None:
                continue
            vertex_count = gltf["accessors"][pos_index]["count"]
            mode = prim.get("mode", PRIM_TRIANGLES)
            if "indices" in prim:
                idx_count = gltf["accessors"][prim["indices"]]["count"]
            else:
                idx_count = vertex_count
                unindexed += 1
            if mode == PRIM_TRIANGLES:
                tris = idx_count // 3
            elif mode in (PRIM_STRIP, PRIM_FAN):
                tris = max(0, idx_count - 2)
            else:
                tris = 0
                tris_by_mode[mode] = tris_by_mode.get(mode, 0) + 1
            tris_by_mode[4] = tris_by_mode.get(4, 0) + tris
            primitive_stats.append({
                "mesh": mesh.get("name") or node.get("name") or "mesh#%d" % node["mesh"],
                "vertices": vertex_count, "triangles": tris, "mode": mode,
            })
            bounds = accessor_bounds(gltf, binary, pos_index)
            if bounds is None:
                return
            lo, hi = bounds
            corners = [transform_point(world, (x, y, z))
                       for x in (lo[0], hi[0]) for y in (lo[1], hi[1]) for z in (lo[2], hi[2])]
            node_lo = tuple(min(c[i] for c in corners) for i in range(3))
            node_hi = tuple(max(c[i] for c in corners) for i in range(3))
            if aabb is None:
                aabb = [node_lo, node_hi]
            else:
                aabb = [[min(aabb[0][i], node_lo[i]) for i in range(3)],
                        [max(aabb[1][i], node_hi[i]) for i in range(3)]]

    walk_nodes(gltf, on_node)

    scales, scaled_nodes = [], []
    def on_scale(node, world, index):
        s = node.get("scale")
        if s is None and "matrix" in node:
            s = (mat_scale_of(node["matrix"]),) * 3
        if s is None:
            return
        mag = max(abs(v) for v in s)
        scales.append(mag)
        if abs(mag - 1.0) > 1e-6:
            scaled_nodes.append({"node": node.get("name") or "node#%d" % index,
                                 "scale": [round(v, 6) for v in s]})
    walk_nodes(gltf, on_scale)

    textures = gltf.get("textures", [])
    images = gltf.get("images", [])
    embedded = sum(1 for im in images if "bufferView" in im)
    dims = None
    if aabb is not None:
        dims = tuple(round(aabb[1][i] - aabb[0][i], 4) for i in range(3))

    longest = None
    if dims:
        axes = "XYZ"
        longest = axes[max(range(3), key=lambda i: abs(dims[i]))]

    return {
        "file": str(path),
        "bytes": Path(path).stat().st_size,
        "container_version": version,
        "asset_version": gltf.get("asset", {}).get("version"),
        "generator": gltf.get("asset", {}).get("generator", "unknown"),
        "meshes": len(meshes),
        "primitives": len(primitive_stats),
        "nodes": len(gltf.get("nodes", [])),
        "materials": len(gltf.get("materials", [])),
        "vertices": sum(p["vertices"] for p in primitive_stats),
        "triangles": tris_by_mode.get(4, 0),
        "non_triangle_prims": {k: v for k, v in tris_by_mode.items() if k != 4},
        "unindexed_primitives": unindexed,
        "bbox_min": [round(v, 4) for v in aabb[0]] if aabb else None,
        "bbox_max": [round(v, 4) for v in aabb[1]] if aabb else None,
        "bbox_size": [round(v, 4) for v in dims] if dims else None,
        "longest_axis": longest,
        "up_axis_spec": "Y",
        "node_scale_min": round(min(scales), 6) if scales else None,
        "node_scale_max": round(max(scales), 6) if scales else None,
        "scaled_nodes": scaled_nodes[:8],
        "scaled_node_count": len(scaled_nodes),
        "textures": len(textures),
        "images": len(images),
        "embedded_images": embedded,
        "external_images": len(images) - embedded,
        "image_mime": sorted({im.get("mimeType", "?") for im in images}),
        "primitives_detail": primitive_stats,
    }


def fmt(v, digits=3):
    if v is None:
        return "-"
    if isinstance(v, float):
        return ("%." + str(digits) + "f") % v
    return str(v)


def report(r):
    lines = []
    add = lines.append
    add("=" * 72)
    add("FILE        %s  (%s bytes)" % (r["file"], format(r["bytes"], ",")))
    add("CONTAINER   glTF binary version %d; asset.version = %s" % (r["container_version"], r["asset_version"]))
    add("GENERATOR   %s" % r["generator"])
    add("SCENE       %d meshes / %d primitives / %d nodes / %d materials"
        % (r["meshes"], r["primitives"], r["nodes"], r["materials"]))
    add("GEOMETRY    %s vertices, %s triangles (indexed prims: %d unindexed)"
        % (format(r["vertices"], ","), format(r["triangles"], ","), r["unindexed_primitives"]))
    if r["non_triangle_prims"]:
        add("            non-triangle primitives present: %s" % r["non_triangle_prims"])
    if r["bbox_size"]:
        sx, sy, sz = r["bbox_size"]
        add("BBOX        size (glTF units, spec = metres)  X %s  Y %s  Z %s"
            % (fmt(sx), fmt(sy), fmt(sz)))
        add("            min %s   max %s" % (r["bbox_min"], r["bbox_max"]))
        add("            longest axis = %s   (a car should be longest horizontally)" % r["longest_axis"])
    else:
        add("BBOX        unavailable (no POSITION accessors)")
    add("UP AXIS     glTF spec is Y-up; data longest axis = %s -> %s"
        % (r["longest_axis"],
           "consistent with Y-up" if r["longest_axis"] in ("X", "Z")
           else "VERTICAL longest axis, likely Z-up data or a rotated node"))
    add("NODE SCALE  min %s  max %s  (%d node(s) with scale != 1)"
        % (r["node_scale_min"], r["node_scale_max"], r["scaled_node_count"]))
    for sn in r["scaled_nodes"]:
        add("              %-40s scale=%s" % (sn["node"][:40], sn["scale"]))
    add("TEXTURES    %d textures, %d images (%d embedded, %d external) %s"
        % (r["textures"], r["images"], r["embedded_images"], r["external_images"],
           r["image_mime"] or ""))
    add("PRIMITIVES  (top 10 by triangle count)")
    for p in sorted(r["primitives_detail"], key=lambda x: -x["triangles"])[:10]:
        add("              %-42s %7s v  %7s tri" % (p["mesh"][:42], format(p["vertices"], ","),
                                                    format(p["triangles"], ",")))
    if len(r["primitives_detail"]) > 10:
        add("              ... %d more" % (len(r["primitives_detail"]) - 10))
    return "\n".join(lines)


def check_expect(r, spec):
    """Spec is 'lengthMin,lengthMax,widthMin,widthMax' (metres). Width = the
    horizontal axis that is not the longest one."""
    try:
        lo_l, hi_l, lo_w, hi_w = [float(x) for x in spec.split(",")]
    except Exception:
        print("--expect wants lengthMin,lengthMax,widthMin,widthMax", file=sys.stderr)
        return 2
    if not r["bbox_size"]:
        print("EXPECT      cannot check: no bounding box")
        return 2
    sx, sy, sz = r["bbox_size"]
    horizontal = sorted([sx, sz], reverse=True)
    length, width = horizontal[0], horizontal[1]
    ok_l = lo_l <= length <= hi_l
    ok_w = lo_w <= width <= hi_w
    print("EXPECT      length %.3f (want %.2f-%.2f) %s ; width %.3f (want %.2f-%.2f) %s"
          % (length, lo_l, hi_l, "OK" if ok_l else "OUT OF RANGE",
             width, lo_w, hi_w, "OK" if ok_w else "OUT OF RANGE"))
    if not (ok_l and ok_w) and length:
        k = ((lo_l + hi_l) / 2.0) / length
        print("EXPECT      uniform scale x%.4f would give %.3f x %.3f m"
              % (k, length * k, width * k))
    return 0 if (ok_l and ok_w) else 2


def main(argv):
    args = [a for a in argv[1:] if not a.startswith("--")]
    flags = {a for a in argv[1:] if a.startswith("--")}
    if not args:
        print(__doc__)
        return 1

    expect = None
    for flag in flags:
        if flag.startswith("--expect"):
            if "=" in flag:
                expect = flag.split("=", 1)[1]
    if expect is None and "--expect" in argv:
        i = argv.index("--expect")
        if i + 1 < len(argv):
            expect = argv[i + 1]
            if expect in args:
                args.remove(expect)

    status = 0
    for path in args:
        try:
            r = inspect(path)
        except (ValueError, struct.error, json.JSONDecodeError, KeyError, IndexError) as exc:
            print("=" * 72)
            print("FILE        %s" % path)
            print("ERROR       %s: %s" % (type(exc).__name__, exc))
            status = 1
            continue
        if "--json" in flags:
            print(json.dumps(r, indent=1, ensure_ascii=False))
        else:
            print(report(r))
        if expect:
            rc = check_expect(r, expect)
            status = status or rc
    return status


if __name__ == "__main__":
    sys.exit(main(sys.argv))
