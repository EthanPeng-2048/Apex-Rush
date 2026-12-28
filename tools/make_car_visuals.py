#!/usr/bin/env python3
"""Bake the two imported F1 GLBs into the engine's car-visual asset (.cvb).

Why a bake step at all: the renderer has no PBR and no per-mesh texture set the
car's materials can use independently — `IRenderer::DrawMesh` gives a mesh ONE
albedo texture and a tint, and the default path multiplies
texture x vertex-colour x tint. Both source models carry their colour in
material `baseColorFactor` (2025: 8 flat colours, no textures) or in one
base-colour texture per mesh (2026). Handing those straight to the engine means
either no colour at all or a double-darkened car, so this script folds the
material colour into per-vertex colour and fixes the units on the way:

  * `baseColorFactor` is LINEAR (glTF spec) while the engine treats a vertex
    colour byte as a display value, so linear -> sRGB happens here. Skipping it
    is what makes a red F1 car come out maroon (0.381 linear written as byte 97).
  * 2026's colour lives in `baseColorTexture`; it is sampled at each vertex UV
    and multiplied by `baseColorFactor`, so the livery still reads as a livery
    instead of a flat white body.
  * `u16` indices (the raylib backend's only index type) cap a part at 65535
    vertices, so oversized parts are chunked along the car's length rather than
    decimated.

Output `.cvb` (car visual binary, little endian) -- format in
assets/models/cars/README.md:

    char[4] "CVB1"
    u32 version, u32 partCount, u32 wheelCount
    f32 bodyDropRadius, f32 lengthX, f32 widthZ, f32 heightY
    wheelCount * { f32 hubX, hubY, hubZ, radius }
    partCount  * { u32 role, u32 vertexCount, u32 indexCount,
                   f32 position[3*vc], f32 normal[3*vc],
                   u8 color[4*vc], u16 index[ic] }

`role` is 0 for a body slab and `1 + wheelIndex` for a wheel. Wheel vertices are
relative to that wheel's hub so the engine can spin them about their own axle;
the body keeps the car's ground plane at y = 0, the origin at the wheelbase
centre and +Z forward — the convention Vehicle::RenderPose draws with.

Usage:  python tools/make_car_visuals.py             (both cars, writes assets)
        python tools/make_car_visuals.py --check      (measure only, no write)
"""

from __future__ import annotations

import argparse
import base64
import io
import json
import math
import struct
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parent.parent
OUT_DIR = ROOT / "assets" / "models" / "cars"

# Real 2025/2026 F1 car length. Both source models are off-scale and are
# normalised to this; width then lands at ~1.91 m for both, inside the FIA 2025
# (2.00 m) / 2026 (1.90 m) envelope.
TARGET_LENGTH = 5.30
# Hard ceiling: the raylib backend uploads indices as `unsigned short`.
MAX_PART_VERTICES = 60000

GLB_MAGIC = 0x46546C67
CHUNK_JSON = 0x4E4F534A
CHUNK_BIN = 0x004E4942
COMP = {5120: ("b", 1), 5121: ("B", 1), 5122: ("h", 2), 5123: ("H", 2),
        5125: ("I", 4), 5126: ("f", 4)}
NCOMP = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}


# --------------------------------------------------------------------------- GLB

def read_glb(path: Path):
    data = path.read_bytes()
    magic, _version, _length = struct.unpack_from("<III", data, 0)
    if magic != GLB_MAGIC:
        raise ValueError(f"{path.name}: not a GLB (magic 0x{magic:08X})")
    off, gltf, binary = 12, None, b""
    while off + 8 <= len(data):
        clen, ctype = struct.unpack_from("<II", data, off)
        off += 8
        chunk = data[off:off + clen]
        off += clen
        if ctype == CHUNK_JSON and gltf is None:
            gltf = json.loads(chunk.decode("utf-8").rstrip("\x00 \t\r\n"))
        elif ctype == CHUNK_BIN and not binary:
            binary = chunk
    if gltf is None:
        raise ValueError(f"{path.name}: no JSON chunk")
    return gltf, binary


def accessor(gltf, binary, index) -> np.ndarray:
    acc = gltf["accessors"][index]
    view = gltf["bufferViews"][acc["bufferView"]]
    fmt, size = COMP[acc["componentType"]]
    n = NCOMP[acc["type"]]
    count = acc["count"]
    stride = view.get("byteStride") or size * n
    base = view.get("byteOffset", 0) + acc.get("byteOffset", 0)
    if stride == size * n:
        return np.frombuffer(binary, dtype=fmt, count=count * n,
                             offset=base).reshape(count, n)
    out = np.empty((count, n), dtype=fmt)
    for i in range(count):
        o = base + i * stride
        out[i] = np.frombuffer(binary[o:o + size * n], dtype=fmt)
    return out


def node_matrix(node) -> np.ndarray:
    if "matrix" in node:
        return np.array(node["matrix"], dtype=np.float64).reshape(4, 4).T
    t = np.eye(4)
    if "translation" in node:
        t[:3, 3] = node["translation"]
    r = np.eye(4)
    if "rotation" in node:
        x, y, z, w = node["rotation"]
        r[:3, :3] = np.array([
            [1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
            [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
            [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]])
    s = np.eye(4)
    if "scale" in node:
        s[0, 0], s[1, 1], s[2, 2] = node["scale"]
    return t @ r @ s


def walk_nodes(gltf, index, parent, out, path=()):
    node = gltf["nodes"][index]
    world = parent @ node_matrix(node)
    name = node.get("name", f"node{index}")
    out.append(dict(index=index, name=name, matrix=world, node=node,
                    path=path + (name,)))
    for child in node.get("children", []):
        walk_nodes(gltf, child, world, out, path + (name,))


# ------------------------------------------------------------------- materials

def srgb_byte(linear: float) -> int:
    """Linear 0-1 -> display 0-255 (IEC 61966-2-1)."""
    v = min(max(float(linear), 0.0), 1.0)
    s = v * 12.92 if v <= 0.0031308 else 1.055 * (v ** (1 / 2.4)) - 0.055
    return int(round(min(max(s, 0.0), 1.0) * 255.0))


def load_texture(gltf, binary, texture_index):
    """Decode a glTF baseColorTexture into an HxWx4 float array (0-1)."""
    from PIL import Image

    source = gltf["textures"][texture_index].get("source")
    if source is None:
        return None
    image = gltf["images"][source]
    if "bufferView" in image:
        view = gltf["bufferViews"][image["bufferView"]]
        base = view.get("byteOffset", 0)
        payload = binary[base:base + view["byteLength"]]
    elif image.get("uri", "").startswith("data:"):
        payload = base64.b64decode(image["uri"].split(",", 1)[1])
    else:
        return None
    return np.asarray(Image.open(io.BytesIO(payload)).convert("RGBA"),
                      dtype=np.float32) / 255.0


def sample_texture(tex: np.ndarray, uv: np.ndarray) -> np.ndarray:
    height, width = tex.shape[:2]
    u = np.clip(uv[:, 0] - np.floor(uv[:, 0]), 0.0, 1.0 - 1e-6)
    v = np.clip(uv[:, 1] - np.floor(uv[:, 1]), 0.0, 1.0 - 1e-6)
    x = np.clip((u * width).astype(np.int32), 0, width - 1)
    y = np.clip((v * height).astype(np.int32), 0, height - 1)
    return tex[y, x, :3]


# ------------------------------------------------------------------ primitives

def collect_prims(gltf, binary):
    """Every triangle primitive in world space, with its baked display colour."""
    nodes = []
    for root in gltf["scenes"][gltf.get("scene", 0)]["nodes"]:
        walk_nodes(gltf, root, np.eye(4), nodes)

    materials = gltf.get("materials", [])
    tex_cache = {}
    prims, skipped = [], 0
    for entry in nodes:
        if "mesh" not in entry["node"]:
            continue
        for prim in gltf["meshes"][entry["node"]["mesh"]]["primitives"]:
            if prim.get("mode", 4) != 4:   # LINES in the 2025 file: authoring helpers
                skipped += 1
                continue
            pos = accessor(gltf, binary, prim["attributes"]["POSITION"])
            nrm = (accessor(gltf, binary, prim["attributes"]["NORMAL"])
                   if "NORMAL" in prim["attributes"] else np.zeros_like(pos))
            uv = (accessor(gltf, binary, prim["attributes"]["TEXCOORD_0"])
                  if "TEXCOORD_0" in prim["attributes"]
                  else np.zeros((len(pos), 2), dtype=np.float32))
            index = (accessor(gltf, binary, prim["indices"]).reshape(-1).astype(np.int64)
                     if "indices" in prim else np.arange(len(pos), dtype=np.int64))
            if index.size < 3:
                continue
            index = index[: index.size // 3 * 3].reshape(-1, 3)

            matrix = entry["matrix"]
            pos_w = (np.c_[pos.astype(np.float64), np.ones(len(pos))] @ matrix.T)[:, :3]
            nrm_w = nrm.astype(np.float64) @ np.linalg.inv(matrix[:3, :3]).T
            nrm_w /= np.maximum(np.linalg.norm(nrm_w, axis=1, keepdims=True), 1e-12)

            mat_index = prim.get("material")
            material = materials[mat_index] if mat_index is not None else {}
            pbr = material.get("pbrMetallicRoughness", {})
            factor = pbr.get("baseColorFactor")
            if factor is not None:
                base = np.array(factor, dtype=np.float64)[:3]
            elif "baseColorTexture" in pbr:
                base = np.ones(3)          # 白色 = 中性乘子，颜色来自贴图
            else:
                base = np.array(UNSPECIFIED_BASE_COLOUR)   # 无任何颜色来源
            colour = np.tile(base, (len(pos), 1))
            if "baseColorTexture" in pbr:
                tex_index = pbr["baseColorTexture"]["index"]
                if tex_index not in tex_cache:
                    tex_cache[tex_index] = load_texture(gltf, binary, tex_index)
                if tex_cache[tex_index] is not None:
                    colour = colour * sample_texture(tex_cache[tex_index],
                                                     uv.astype(np.float64))

            prims.append(dict(
                node=entry["index"], name=entry["name"], path=entry["path"],
                material=mat_index, material_name=material.get("name", "?"),
                node_scale=float(np.linalg.norm(matrix[:3, :3], axis=0).mean()),
                pos=pos_w, nrm=nrm_w, colour=colour, index=index,
            ))
    if skipped:
        print(f"    (skipped {skipped} non-triangle primitives)")
    return prims


def submesh(prim, mask):
    """The triangles of `prim` whose centroids satisfy `mask`, plus a fresh index."""
    tri = prim["index"][mask]
    used = np.unique(tri.reshape(-1))
    remap = np.full(len(prim["pos"]), -1, dtype=np.int64)
    remap[used] = np.arange(len(used))
    return dict(prim, pos=prim["pos"][used], nrm=prim["nrm"][used],
                colour=prim["colour"][used], index=remap[tri])


def tyre_hub_radius(points):
    """Hub plane and radius of a tyre point cloud (axle = local X).

    The tyre's Y/Z extent IS the outer circle, so its bbox centre is the axle
    centre; the X extent is the tyre's width, so its centre places the wheel
    laterally. Both come from the tyre only — a wheel assembly that also
    carries brake ducts would otherwise be pulled inboard.
    """
    lo, hi = points.min(axis=0), points.max(axis=0)
    return 0.5 * (lo + hi), 0.5 * (hi[1] - lo[1])


# ---------------------------------------------------------------- wheel plans

def wheel_plan_2025(prims):
    """2025: the author isolated each wheel assembly in a scaled node group.

    Node scale 0.2206 (front) / 0.2166 (rear) marks those groups (the exhaust
    node sits at 0.0248, so a scale window beats an exact value). Inside a group
    the wheels are the outboard triangles: the same groups also carry the
    suspension arms and brake drums, and those must stay on the body or they
    would spin with the wheel.
    """
    groups = [p for p in prims if 0.15 <= p["node_scale"] <= 0.5]
    axle_of, tyre_of = {}, {}
    for prim in groups:
        z_mid = 0.5 * (prim["pos"][:, 2].min() + prim["pos"][:, 2].max())
        axle = "front" if z_mid > 0 else "rear"
        axle_of[id(prim)] = axle
        if prim["material"] == TYRE_MATERIAL_2025:
            tyre_of[id(prim)] = axle
    if set(axle_of.values()) != {"front", "rear"}:
        raise SystemExit(f"2025: axle split failed, found {sorted(set(axle_of.values()))}")

    tyres = {}
    for axle in ("front", "rear"):
        pts = np.concatenate([p["pos"] for p in groups if tyre_of.get(id(p)) == axle])
        for side, sign in (("left", -1), ("right", +1)):
            half = pts[np.sign(pts[:, 0]) == sign]
            if len(half) < 100:
                raise SystemExit(f"2025 {axle}/{side}: only {len(half)} tyre points")
            tyres[(axle, side)] = half
    return dict(kind="lateral", lateral_axis=0, length_axis=2,
                wheel_prims=axle_of, tyre_points=tyres)


def wheel_plan_2026(prims):
    """2026: the wheels ARE separate meshes -- split by quadrant.

    `Wheels_Wheels_0` holds the four tyres, `WheelCovers_WheelCovers_0` the rims
    and covers. The car faces -X, so the front axle is x < 0; the sides are
    z < 0 / z > 0. Both meshes are symmetric about z = 0.
    """
    wheel_names = {"Wheels_Wheels_0", "WheelCovers_WheelCovers_0"}
    groups = [p for p in prims if p["name"] in wheel_names]
    if not groups:
        raise SystemExit("2026: wheel meshes not found")
    tyres = {}
    for axle, ax in (("front", -1), ("rear", +1)):
        for side, sz in (("left", -1), ("right", +1)):
            pts = np.concatenate([p["pos"] for p in groups
                                  if p["name"] == "Wheels_Wheels_0"])
            pts = pts[(np.sign(pts[:, 0]) == ax) & (np.sign(pts[:, 2]) == sz)]
            if len(pts) < 100:
                raise SystemExit(f"2026 {axle}/{side}: only {len(pts)} tyre points")
            tyres[(axle, side)] = pts
    return dict(kind="quadrant", lateral_axis=2, length_axis=0, forward_sign=+1,
                wheel_prims={id(p): "wheel" for p in groups},
                tyre_points={k: v for k, v in tyres.items()})


TYRE_MATERIAL_2025 = 2   # 'Material.003', baseColorFactor [0,0,0,1]: the tyre

# glTF 规定 `baseColorFactor` 缺省为白，2025 的 'Material.005' 正是缺省的那个，
# 它被用在排气内壁（车尾正中一根纯白的棒子）与前后轴内侧。内部机件没有作者给
# 的颜色，按 spec 取白色会渲染成"没上色的塑料"；这里改用该模型自己的深灰
# （'Material.002' 的 0.0521 线性，≈ 炭灰），而不是凭空发明一个值。
# 只在**既没有 factor 也没有贴图**时生效——2026 那三处缺 factor 的材质都带
# baseColorTexture，颜色由贴图提供，白色只是中性乘子，不能被这条改掉。
UNSPECIFIED_BASE_COLOUR = (0.05215, 0.05215, 0.05215)


# ---------------------------------------------------------------------- baking

def weld(prim_list):
    """Merge primitives sharing (position, normal, colour) into one mesh."""
    counts = [len(p["pos"]) for p in prim_list]
    offsets = np.cumsum([0] + counts[:-1])[:, None]
    pos = np.concatenate([p["pos"] for p in prim_list])
    nrm = np.concatenate([p["nrm"] for p in prim_list])
    col = np.concatenate([p["colour"] for p in prim_list])
    tri = np.concatenate([p["index"] + off for p, off in zip(prim_list, offsets)], axis=0)

    key = np.concatenate([np.round(pos, 5), np.round(nrm, 3), np.round(col, 4)], axis=1)
    _, first, inverse = np.unique(key, axis=0, return_index=True, return_inverse=True)
    inverse = inverse.reshape(-1)
    # np.unique returns sorted keys; map back in original vertex order so the
    # index buffer keeps the source's locality (matters for the chunker).
    order = np.argsort(first)
    rank = np.empty_like(order)
    rank[order] = np.arange(len(order))
    keep = first[order]
    return pos[keep], nrm[keep], col[keep], rank[inverse][tri]


def chunk(mesh, budget=MAX_PART_VERTICES):
    """Split a welded mesh into slabs each under the u16 index ceiling.

    Triangles are ordered by centroid along the car's length first, so each
    slab is one contiguous slice of the car. Nothing is decimated: 2026's
    206k triangles are kept whole and shipped as several parts.
    """
    pos, nrm, col, tri = mesh
    if len(pos) <= budget:
        return [mesh]
    order = np.argsort(pos[tri].mean(axis=1)[:, 2], kind="stable")
    tri = tri[order]

    parts, start = [], 0
    while start < len(tri):
        used = np.zeros(len(pos), dtype=bool)
        count, end = 0, start
        while end < len(tri):
            fresh = tri[end][~used[tri[end]]]
            if count + len(fresh) > budget:
                break
            used[tri[end]] = True
            count += len(fresh)
            end += 1
        if end == start:
            raise SystemExit("chunker made no progress")
        slab = tri[start:end]
        used_index = np.unique(slab.reshape(-1))
        remap = np.full(len(pos), -1, dtype=np.int64)
        remap[used_index] = np.arange(len(used_index))
        parts.append((pos[used_index], nrm[used_index], col[used_index],
                      remap[slab]))
        start = end
    return parts


def yaw_matrix(degrees):
    a = math.radians(degrees)
    c, s = math.cos(a), math.sin(a)
    return np.array([[c, 0, s], [0, 1, 0], [-s, 0, c]], dtype=np.float64)


def bake(car):
    print(f"== {car['label']}  {car['glb'].relative_to(ROOT)}")
    gltf, binary = read_glb(car["glb"])
    prims = collect_prims(gltf, binary)
    triangles = sum(len(p["index"]) for p in prims)
    print(f"    primitives={len(prims)} triangles={triangles} "
          f"textures={len(gltf.get('textures', []))} materials={len(gltf.get('materials', []))}")

    plan = car["make_plan"](prims)
    lateral, axle_axis = plan["lateral_axis"], plan["length_axis"]

    # --- assign every triangle to a wheel or the body -----------------------
    body, wheels = [], {("front", "left"): [], ("front", "right"): [],
                        ("rear", "left"): [], ("rear", "right"): []}
    for prim in prims:
        if id(prim) not in plan["wheel_prims"]:
            body.append(prim)
            continue
        centroid = prim["pos"][prim["index"]].mean(axis=1)
        if plan["kind"] == "lateral":
            axle = "front" if centroid[:, axle_axis].mean() > 0 else "rear"
            side = np.where(centroid[:, lateral] < 0, "left", "right")
            hub = 0.5 * (plan["tyre_points"][(axle, "left")].min(axis=0)
                         + plan["tyre_points"][(axle, "left")].max(axis=0))
            radius = 0.5 * float(np.ptp(plan["tyre_points"][(axle, "left")][:, 1]))
            near_axle = np.hypot(centroid[:, 1] - hub[1],
                                 centroid[:, 2] - hub[2]) <= radius * 1.08
            keep = (np.abs(centroid[:, lateral]) >= car["lateral_min"]) & near_axle
        else:
            axle_of = np.where(centroid[:, axle_axis] < 0, "front", "rear")
            side_of = np.where(centroid[:, lateral] < 0, "left", "right")
            keep = np.ones(len(centroid), dtype=bool)
        for axle_name in ("front", "rear"):
            for side_name in ("left", "right"):
                if plan["kind"] == "lateral":
                    selected = keep & (axle == axle_name) & (side == side_name)
                else:
                    selected = (axle_of == axle_name) & (side_of == side_name)
                if selected.any():
                    wheels[(axle_name, side_name)].append(submesh(prim, selected))
        if plan["kind"] == "lateral" and (~keep).any():
            body.append(submesh(prim, ~keep))

    if any(not parts for parts in wheels.values()):
        raise SystemExit(f"{car['label']}: a wheel captured nothing: "
                         f"{[k for k, v in wheels.items() if not v]}")
    print("    split: body=%d tris, %s" % (
        sum(len(p["index"]) for p in body),
        ", ".join(f"{a[0][0]}{a[1][0]}={sum(len(p['index']) for p in ps)}"
                  for a, ps in wheels.items())))

    # --- normalise scale / orientation --------------------------------------
    all_pos = np.concatenate([p["pos"] for p in prims])
    lo, hi = all_pos.min(axis=0), all_pos.max(axis=0)
    print(f"    source bbox {np.round(hi - lo, 4)} m")
    scale = TARGET_LENGTH / (hi - lo)[axle_axis]
    yaw = 0.0 if car["forward"] == "+Z" else 90.0   # -X -> +Z needs +90 deg about Y
    rot = yaw_matrix(yaw)

    def orient(points):
        return (points @ rot.T) * scale

    hubs = {}
    for key, parts in wheels.items():
        hub_src, radius_src = tyre_hub_radius(plan["tyre_points"][key])
        hubs[key] = (orient(hub_src[None, :])[0], radius_src * scale)

    front_z = 0.5 * (hubs[("front", "left")][0][2] + hubs[("front", "right")][0][2])
    rear_z = 0.5 * (hubs[("rear", "left")][0][2] + hubs[("rear", "right")][0][2])
    oriented = orient(all_pos)
    offset = np.array([-0.5 * (oriented[:, 0].min() + oriented[:, 0].max()),
                       -oriented[:, 1].min(),
                       -0.5 * (front_z + rear_z)])

    def place(points):
        return orient(points) + offset

    # --- wheels: recentre on their own hub, then chunk ----------------------
    wheel_meshes = []
    order = [("front", "left"), ("front", "right"), ("rear", "left"), ("rear", "right")]
    for key in order:
        hub_oriented, radius = hubs[key]
        hub = hub_oriented + offset
        pos, nrm, col, tri = weld(wheels[key])
        local = place(pos) - hub
        parts = chunk((local, nrm, col, tri))
        wheel_meshes.append(dict(hub=hub, radius=radius, parts=parts,
                                 verts=len(local), tris=len(tri), local=local))

    body_pos, body_nrm, body_col, body_tri = weld(body)
    body_parts = chunk((place(body_pos), body_nrm, body_col, body_tri))

    # --- self-check ---------------------------------------------------------
    mins, maxs = [], []
    for pos, _n, _c, _t in body_parts:
        mins.append(pos.min(axis=0))
        maxs.append(pos.max(axis=0))
    for wheel in wheel_meshes:
        hub = wheel["hub"]
        mins.append(min(p[0].min(axis=0) for p in wheel["parts"]) + hub)
        maxs.append(max(p[0].max(axis=0) for p in wheel["parts"]) + hub)
    extent = np.max(maxs, axis=0) - np.min(mins, axis=0)
    print(f"    rendered length={extent[2]:.3f} m  width={extent[0]:.3f} m  "
          f"height={extent[1]:.3f} m")
    for key, wheel in zip(order, wheel_meshes):
        local = wheel["local"]
        spin_extent = np.ptp(local[:, 1]), np.ptp(local[:, 2])
        print(f"    wheel {key[0][0]}{key[1][0]} hub=({wheel['hub'][0]:+.3f},"
              f"{wheel['hub'][1]:+.3f},{wheel['hub'][2]:+.3f}) r={wheel['radius']:.3f} "
              f"bottom={wheel['hub'][1] - wheel['radius']:+.4f} "
              f"local_span(y,z)=({spin_extent[0]:.3f},{spin_extent[1]:.3f}) "
              f"verts={wheel['verts']} tris={wheel['tris']}")
        # A wheel must be round about its hub. If suspension arms or bodywork
        # leaked into the capture, the span in the rolling plane outgrows the
        # tyre diameter and this fires instead of a silently wobbly wheel.
        for axis, span in zip("yz", spin_extent):
            if span > wheel["radius"] * 2.30:
                raise SystemExit(f"{car['label']} {key}: wheel span {axis}={span:.3f} "
                                 f"vs tyre diameter {2 * wheel['radius']:.3f}")
    body_radius = float(np.mean([w["radius"] for w in wheel_meshes]))
    if abs(extent[2] - TARGET_LENGTH) > 0.02:
        raise SystemExit(f"{car['label']}: length {extent[2]:.3f} m != {TARGET_LENGTH} m")
    # Ground reference is the tyre bottoms (y = 0), not the body: an F1 floor
    # sits a few cm up and must stay there.
    for key, wheel in zip(order, wheel_meshes):
        bottom = wheel["hub"][1] - wheel["radius"]
        if abs(bottom) > 0.012:
            raise SystemExit(f"{car['label']} {key}: tyre bottom at {bottom:+.4f}, want 0")

    return dict(body=body_parts, wheels=wheel_meshes, body_radius=body_radius,
                extent=extent, out=car["out"], triangles=triangles)


def write_cvb(result, path):
    parts = [(0, *slab) for slab in result["body"]]
    for wheel_index, wheel in enumerate(result["wheels"], start=1):
        for slab in wheel["parts"]:
            parts.append((wheel_index, *slab))
    extent = result["extent"]
    blob = bytearray(b"CVB1")
    blob += struct.pack("<III", 1, len(parts), len(result["wheels"]))
    blob += struct.pack("<ffff", result["body_radius"], float(extent[2]),
                        float(extent[0]), float(extent[1]))
    for wheel in result["wheels"]:
        blob += struct.pack("<ffff", *(float(v) for v in wheel["hub"]),
                            float(wheel["radius"]))
    for role, pos, nrm, col, tri in parts:
        if len(pos) > MAX_PART_VERTICES:
            raise SystemExit(f"{path.name}: part has {len(pos)} vertices, over the u16 cap")
        rgb = np.empty((len(col), 4), dtype=np.uint8)
        rgb[:, 0] = [srgb_byte(c) for c in col[:, 0]]
        rgb[:, 1] = [srgb_byte(c) for c in col[:, 1]]
        rgb[:, 2] = [srgb_byte(c) for c in col[:, 2]]
        rgb[:, 3] = 255
        blob += struct.pack("<III", role, len(pos), tri.size)
        blob += np.asarray(pos, dtype="<f4").tobytes()
        blob += np.asarray(nrm, dtype="<f4").tobytes()
        blob += rgb.tobytes()
        blob += np.asarray(tri, dtype="<u2").tobytes()
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(bytes(blob))
    print(f"    wrote {path.relative_to(ROOT).as_posix()} ({len(blob) / 1024:.0f} KiB, "
          f"{len(parts)} parts)")


CAR_2025 = dict(
    label="F1 2025",
    glb=ROOT / "assets/import/car_2025/2022-2025_formula_1_car.glb",
    out=OUT_DIR / "f1_2025.cvb",
    forward="+Z",
    make_plan=wheel_plan_2025,
    lateral_min=0.34,
)

CAR_2026 = dict(
    label="F1 2026",
    glb=ROOT / "assets/import/car_2026/f1_2026_release_car.glb",
    out=OUT_DIR / "f1_2026.cvb",
    forward="-X",
    make_plan=wheel_plan_2026,
    lateral_min=1.0,
)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--check", action="store_true", help="measure only, do not write")
    args = parser.parse_args()
    for car in (CAR_2025, CAR_2026):
        result = bake(car)
        if not args.check:
            write_cvb(result, car["out"])


if __name__ == "__main__":
    main()
