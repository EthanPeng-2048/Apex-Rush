#!/usr/bin/env python3
"""Bake the two imported F1 GLBs into the engine's car-visual asset (.cvb).

CVB family version 3 keeps source UV seams and per-material images. The
material table follows wheel records. Each entry contains three length-prefixed
images (sRGB colour, linear ARM, tangent normal). Each part adds a material index to its header
and float2 UVs between normals and vertex colours. Wheels store positions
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

# Common presentation length in metres. Wheel centres follow the stock chassis.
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


def source_image(gltf, binary, texture_index):
    source = gltf["textures"][texture_index]["source"]
    image = gltf["images"][source]
    if "bufferView" in image:
        view = gltf["bufferViews"][image["bufferView"]]
        base = view.get("byteOffset", 0)
        return binary[base:base + view["byteLength"]]
    return base64.b64decode(image["uri"].split(",", 1)[1])


def material_images(gltf, binary):
    """Pack channels once offline. No per-frame texture resampling."""
    from PIL import Image
    from car_finish import formula_finish

    def encoded(image):
        stream = io.BytesIO()
        image.save(stream, "PNG")
        return stream.getvalue()

    return [(encoded(base), encoded(arm)) for base, arm in formula_finish()]


def collect_prims(gltf, binary):
    """Every triangle primitive in world space, with its baked display colour."""
    nodes = []
    for root in gltf["scenes"][gltf.get("scene", 0)]["nodes"]:
        walk_nodes(gltf, root, np.eye(4), nodes)

    materials = gltf.get("materials", [])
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
            nrm_w = nrm.astype(np.float64) @ np.linalg.inv(matrix[:3, :3])
            nrm_w /= np.maximum(np.linalg.norm(nrm_w, axis=1, keepdims=True), 1e-12)

            mat_index = prim.get("material")
            material = materials[mat_index] if mat_index is not None else {}
            pbr = material.get("pbrMetallicRoughness", {})
            # Colourless parts in the 2025 file get their finish from the
            # material table. Multiply a textured glTF factor exactly once.
            base = pbr.get("baseColorFactor", [1, 1, 1])[:3] if gltf.get("textures") else [1, 1, 1]
            colour = np.column_stack((np.tile(base, (len(pos), 1)), uv))
            if np.linalg.det(matrix[:3, :3]) < 0:
                index = index[:, [0, 2, 1]]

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

# ---------------------------------------------------------------------- baking

def weld(prim_list):
    """Merge primitives sharing (position, normal, colour) into one mesh."""
    counts = [len(p["pos"]) for p in prim_list]
    offsets = np.cumsum([0] + counts[:-1])[:, None]
    pos = np.concatenate([p["pos"] for p in prim_list])
    nrm = np.concatenate([p["nrm"] for p in prim_list])
    col = np.concatenate([p["colour"] for p in prim_list])
    tri = np.concatenate([p["index"] + off for p, off in zip(prim_list, offsets)], axis=0)

    key = np.concatenate([np.round(pos, 5), np.round(nrm, 3), col], axis=1)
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

    concept = car["label"] == "F1 2026"
    if concept:
        from PIL import Image
        tex = gltf["materials"][0]["pbrMetallicRoughness"]["baseColorTexture"]
        source = np.asarray(Image.open(io.BytesIO(source_image(gltf,binary,tex["index"]))).convert("RGB"))

    def slabs(primitives, centre=None, radius=None):
        for mat in sorted({p["material"] for p in primitives}):
            pos, nrm, attrs, tri = weld([p for p in primitives if p["material"] == mat])
            pos = place(pos)
            if centre is not None:
                pos -= centre
            if concept and centre is None and mat == 0:
                # Keep the original distinction between painted and bare
                # surfaces, replacing both finishes with our team materials.
                uv = attrs[tri,3:].mean(axis=1) % 1.
                h,w = source.shape[:2]
                paint = source[(uv[:,1]*h).astype(int),(uv[:,0]*w).astype(int)].max(axis=1)>44
                face_centre = pos[tri].mean(axis=1)
                # Exposed carbon on the halo above the cockpit rim.
                paint &= ~((face_centre[:,1]>.79)&(face_centre[:,2]>.02)&(face_centre[:,2]<.76)&(abs(face_centre[:,0])<.26))
                groups = [(1,tri[paint]),(4,tri[~paint])]
            else:
                if radius and (concept or mat in (2,1,5,6,7)): mat = 2
                elif centre is None and mat==2: mat = 4
                if radius and mat == 2:
                    centres = pos[tri].mean(axis=1)
                    rolling = np.linalg.norm(centres[:,1:3],axis=1) > .943*radius
                    groups = [(2,tri[~rolling]),(10,tri[rolling])]
                else:
                    groups = [(mat,tri)]
            for key,faces in groups:
                if not len(faces): continue
                ids, t = np.unique(faces,return_inverse=True)
                p, a = pos[ids], attrs[ids]
                a[:,:3] = 1
                if key == 10:
                    # Cylindrical tread UV, splitting only triangles at the seam.
                    f = t.reshape(-1,3)
                    a[:,3] = .5+p[:,0]/.5
                    a[:,4] = .5+np.arctan2(p[:,1],p[:,2])/(2*np.pi)
                    wrap = (np.ptp(a[f,4],axis=1)[:,None]>.5)&(a[f,4]<.5)
                    dup, mapping = np.unique(f[wrap],return_inverse=True)
                    f[wrap] = len(p)+mapping.ravel()
                    ids = np.r_[ids,ids[dup]]
                    p = pos[ids]
                    extra = a[dup].copy()
                    extra[:,4] += 1.
                    a = np.vstack((a,extra))
                elif radius and key == 2:
                    a[:,3:] = .5 + p[:,1:3]/(2.08*radius)
                elif key == 4:
                    a[:,3:] = (p[:,[0,2]]+p[:,1:2]*[.47,.73])/.16
                elif key in (1,7):
                    a[:,3:] = .5+p[:,[0,2]]/[2.15,6.5]
                normals = nrm[ids]@rot.T
                if key == 10:
                    # Smooth circumferential facets without rounding off the
                    # shoulders. Preserve the original axial normal component.
                    radial = p[:,1:3]/np.maximum(np.linalg.norm(p[:,1:3],axis=1,keepdims=True),1e-9)
                    normals[:,1:3] = radial*np.linalg.norm(normals[:,1:3],axis=1,keepdims=True)
                for slab in chunk((p,normals,a,t.reshape(-1,3))):
                    yield (*slab,key)

    wheel_meshes = []
    order = [("front", "left"), ("front", "right"), ("rear", "left"), ("rear", "right")]
    for key in order:
        hub_oriented, radius = hubs[key]
        hub = hub_oriented + offset
        parts = list(slabs(wheels[key], hub, radius))
        local = np.concatenate([part[0] for part in parts])
        wheel_meshes.append(dict(hub=hub, radius=radius, parts=parts,
                                 verts=len(local), tris=sum(len(p[3]) for p in parts), local=local))
    body_parts = list(slabs(body))
    if sum(len(p[3]) for p in body_parts) + sum(w["tris"] for w in wheel_meshes) != triangles:
        raise ValueError("triangle count changed during material split")

    from car_finish import helmet, shade_body
    images = material_images(gltf, binary)
    shell, finish = helmet(len(images), car["label"] == "F1 2026")
    body_parts.append(shell)
    pngs = []
    for image in finish:
        stream = io.BytesIO()
        image.save(stream, "PNG")
        pngs.append(stream.getvalue())
    images.append(pngs)
    triangles += len(shell[3])
    print(f"    helmet={len(shell[3])} tris, total={triangles}")
    shade_body(body_parts)

    from car_rig import bind, cockpit
    from PIL import Image
    parts = bind(body_parts[:-1],wheel_meshes,concept)
    parts.append((16,*shell))
    details = list(cockpit(len(images),concept))
    parts.extend(details)
    pair = []
    for color in ((255,255,255),(255,128,12)):
        stream = io.BytesIO()
        Image.new("RGB",(1,1),color).save(stream,"PNG")
        pair.append(stream.getvalue())
    images.append(pair)
    from car_finish import micro_normal, slick
    def png(image):
        stream = io.BytesIO()
        image.save(stream,"PNG")
        return stream.getvalue()
    images.append([png(im) for im in slick()])
    images = [(*entry,png(micro_normal(i,Image.open(io.BytesIO(entry[0])).size)))
              for i,entry in enumerate(images)]
    triangles += sum(len(p[4]) for p in details)
    if sum(len(p[4]) for p in parts)!=triangles:
        raise ValueError("lost triangles during binding")
    print("    rig",triangles,"tris",sorted(set(int(p[0]) for p in parts)))
    # --- self-check ---------------------------------------------------------
    mins, maxs = [], []
    for pos, _n, _c, _t, _m in body_parts:
        mins.append(pos.min(axis=0))
        maxs.append(pos.max(axis=0))
    for wheel in wheel_meshes:
        hub = wheel["hub"]
        mins.append(wheel["local"].min(axis=0) + hub)
        maxs.append(wheel["local"].max(axis=0) + hub)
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

    return dict(images=images, parts=parts, body=body_parts, wheels=wheel_meshes, body_radius=body_radius,
                extent=extent, out=car["out"], triangles=triangles)


def write_cvb(result, path):
    parts = result["parts"]
    extent = result["extent"]
    blob = bytearray(b"CVB1")
    blob += struct.pack("<III", 3, len(parts), len(result["wheels"]))
    blob += struct.pack("<ffff", result["body_radius"], float(extent[2]),
                        float(extent[0]), float(extent[1]))
    for wheel in result["wheels"]:
        blob += struct.pack("<ffff", *(float(v) for v in wheel["hub"]),
                            float(wheel["radius"]))
    blob += struct.pack("<I", len(result["images"]))
    for pair in result["images"]:
        for payload in pair:
            blob += struct.pack("<I", len(payload))
            blob += payload
    for role, pos, nrm, col, tri, material in parts:
        if len(pos) > MAX_PART_VERTICES:
            raise SystemExit(f"{path.name}: part has {len(pos)} vertices, over the u16 cap")
        rgb = np.empty((len(col), 4), dtype=np.uint8)
        rgb[:, 0] = [srgb_byte(c) for c in col[:, 0]]
        rgb[:, 1] = [srgb_byte(c) for c in col[:, 1]]
        rgb[:, 2] = [srgb_byte(c) for c in col[:, 2]]
        rgb[:, 3] = 255
        blob += struct.pack("<IIII", role, len(pos), tri.size, material)
        blob += np.asarray(pos, dtype="<f4").tobytes()
        blob += np.asarray(nrm, dtype="<f4").tobytes()
        blob += np.asarray(col[:, 3:], dtype="<f4").tobytes()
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
