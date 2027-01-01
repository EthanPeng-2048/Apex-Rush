#!/usr/bin/env python3
"""Parametric OBJ prototypes for the Shanghai International Circuit (SIC) props.

Every prototype is authored 1:1 in metres, Y-up, origin on the ground at the
footprint centre, local +X along the straight and the front face looking at -Z
(the engine rotates the instance about +Y by yaw_deg, so local +X maps to
(cos yaw, 0, -sin yaw)).

The one invariant that makes the meshes acceptable to the map tooling:

    every prototype is a set of *disjoint* closed solids, each wound outward.

Disjoint (not interpenetrating) solids keep the signed volume equal to the real
volume of the union, and a closed solid is internally edge-balanced, so the
"each undirected edge is used equally in both directions" check passes no matter
how many solids are combined.  Coplanar contact faces between two solids are
fine: they are interior, hidden by backface culling, and cancel out of the
volume integral.

Regenerate:      python tools/make_sic_buildings.py
Validate on disk: python tools/make_sic_buildings.py   (writes, re-reads, checks)

Output is byte-deterministic: fixed 4-decimal formatting, no timestamps, no
randomness, and every coordinate snapped to a 5 mm grid.
"""

from __future__ import annotations

import math
from collections.abc import Callable
from dataclasses import dataclass, field
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT_DIR = ROOT / "assets" / "maps" / "shanghai_intl" / "props"
MTL_NAME = "sic_props.mtl"

GRID = 0.005  # authored snapping grid; well below the 1e-4 merge epsilon
MERGE = 10000  # the validator merges positions at round(pos * 10000)
MAX_VERTS = 60000

Vec = tuple[float, float, float]

# Material palette: the engine reads Kd from the MTL and bakes it into vertex
# colours, so prototypes need no texture files at all.
MATERIALS: dict[str, tuple[float, float, float]] = {
    "sic_concrete": (0.74, 0.73, 0.70),
    "sic_steel": (0.52, 0.54, 0.57),
    "sic_roof": (0.88, 0.89, 0.91),
    "sic_red": (0.72, 0.13, 0.11),  # 主看台“中国红”立柱
    "sic_glass": (0.20, 0.33, 0.44),
    "sic_dark": (0.13, 0.13, 0.14),
    "sic_tyre": (0.10, 0.10, 0.11),
    "sic_billboard": (0.93, 0.94, 0.96),
    "sic_pavement": (0.42, 0.44, 0.47),
    "sic_lamp": (0.82, 0.10, 0.08),
    "sic_membrane": (0.95, 0.93, 0.88),
    "sic_seat_red": (0.62, 0.18, 0.16),
    "sic_seat_orange": (0.84, 0.42, 0.12),
    "sic_seat_yellow": (0.86, 0.72, 0.15),
    "sic_seat_white": (0.88, 0.88, 0.86),
    "sic_seat_purple": (0.38, 0.22, 0.48),
}


def snap(v: float) -> float:
    """Snap to GRID and normalise -0.0 so the OBJ text is reproducible."""
    q = round(v / GRID) * GRID
    return 0.0 if abs(q) < GRID / 2 else q


def box(x0: float, x1: float, y0: float, y1: float, z0: float, z1: float) -> list[list[Vec]]:
    """Axis-aligned box, corners given per axis (min, max). 6 outward quads."""
    if x1 < x0 or y1 < y0 or z1 < z0:
        raise ValueError(f"inverted box {x0, x1, y0, y1, z0, z1}")
    x0, x1, y0, y1, z0, z1 = (snap(v) for v in (x0, x1, y0, y1, z0, z1))
    if x1 - x0 <= 0 or y1 - y0 <= 0 or z1 - z0 <= 0:
        raise ValueError(f"degenerate box {x0, x1, y0, y1, z0, z1}")
    p = [
        (x0, y0, z0), (x1, y0, z0), (x1, y0, z1), (x0, y0, z1),
        (x0, y1, z0), (x1, y1, z0), (x1, y1, z1), (x0, y1, z1),
    ]
    return [
        [p[4], p[7], p[6], p[5]],  # +Y
        [p[0], p[1], p[2], p[3]],  # -Y
        [p[0], p[4], p[5], p[1]],  # -Z (front)
        [p[3], p[2], p[6], p[7]],  # +Z (back)
        [p[0], p[3], p[7], p[4]],  # -X
        [p[1], p[5], p[6], p[2]],  # +X
    ]


def cylinder(cx: float, cz: float, radius: float, y0: float, y1: float,
             segments: int = 12, phase: float = 0.0) -> list[list[Vec]]:
    """Vertical cylinder with fan caps. `phase` rotates the ring (radians)."""
    y0, y1 = snap(y0), snap(y1)
    ring = []
    for i in range(segments):
        a = phase + 2.0 * math.pi * i / segments
        ring.append((snap(cx + radius * math.cos(a)), snap(cz + radius * math.sin(a))))
    bot = [(x, y0, z) for x, z in ring]
    top = [(x, y1, z) for x, z in ring]
    cb, ct = (snap(cx), y0, snap(cz)), (snap(cx), y1, snap(cz))
    polys: list[list[Vec]] = []
    for i in range(segments):
        j = (i + 1) % segments
        polys.append([bot[i], top[i], top[j], bot[j]])
        polys.append([cb, bot[i], bot[j]])
        polys.append([ct, top[j], top[i]])
    return polys


def dish(cx: float, cz: float, r_out: float, r_in: float, y_out: float,
         y_in: float, thickness: float, segments: int = 12) -> list[list[Vec]]:
    """Ring-shaped saucer (the 副看台 lotus-leaf canopy): outer rim high,
    inner rim low, so rain runs to the centre. Closed, with a hole for the mast."""
    def ring(r: float, y: float) -> list[Vec]:
        return [(snap(cx + r * math.cos(2 * math.pi * i / segments)), snap(y),
                 snap(cz + r * math.sin(2 * math.pi * i / segments)))
                for i in range(segments)]

    ot, ob = ring(r_out, y_out), ring(r_out, y_out - thickness)
    it, ib = ring(r_in, y_in), ring(r_in, y_in - thickness)
    polys: list[list[Vec]] = []
    for i in range(segments):
        j = (i + 1) % segments
        polys.append([ot[i], it[i], it[j], ot[j]])   # top annulus
        polys.append([ob[i], ob[j], ib[j], ib[i]])   # bottom annulus
        polys.append([ot[i], ot[j], ob[j], ob[i]])   # outer rim
        polys.append([it[i], ib[i], ib[j], it[j]])   # inner rim
    return polys


@dataclass
class Poly:
    verts: list[Vec]
    mat: str


@dataclass
class Mesh:
    """A prototype under construction: closed solids with a material each."""
    polys: list[Poly] = field(default_factory=list)
    flipped: int = 0

    def add(self, solids: list[list[Vec]], mat: str) -> None:
        """Add one closed solid; wind it outward if the author built it inside-out."""
        if mat not in MATERIALS:
            raise KeyError(f"unknown material {mat!r}")
        if signed_volume(solids) < 0.0:
            solids = [list(reversed(p)) for p in solids]
            self.flipped += 1
        self.polys.extend(Poly(p, mat) for p in solids)


def signed_volume(polys: list[list[Vec]]) -> float:
    """Divergence-theorem volume of a closed polygon set (fan triangulated)."""
    total = 0.0
    for poly in polys:
        a = poly[0]
        for i in range(1, len(poly) - 1):
            b, c = poly[i], poly[i + 1]
            total += (a[0] * (b[1] * c[2] - b[2] * c[1])
                      - a[1] * (b[0] * c[2] - b[2] * c[0])
                      + a[2] * (b[0] * c[1] - b[1] * c[0]))
    return total / 6.0


def newell(poly: list[Vec]) -> Vec:
    nx = ny = nz = 0.0
    n = len(poly)
    for i in range(n):
        x0, y0, z0 = poly[i]
        x1, y1, z1 = poly[(i + 1) % n]
        nx += (y0 - y1) * (z0 + z1)
        ny += (z0 - z1) * (x0 + x1)
        nz += (x0 - x1) * (y0 + y1)
    length = math.sqrt(nx * nx + ny * ny + nz * nz)
    if length < 1e-12:
        return (0.0, 1.0, 0.0)
    return (nx / length, ny / length, nz / length)


def face_uv(poly: list[Vec], n: Vec) -> list[tuple[float, float]]:
    """Planar box projection, normalised per face. Conventional OBJ UV
    (0,0 = bottom-left); the loader flips V for its top-left texture origin."""
    ax = max(range(3), key=lambda i: abs(n[i]))
    ua, va = [(1, 2), (0, 2), (0, 1)][ax]
    us = [p[ua] for p in poly]
    vs = [p[va] for p in poly]
    du, dv = max(us) - min(us), max(vs) - min(vs)
    su = 1.0 / du if du > 1e-9 else 0.0
    sv = 1.0 / dv if dv > 1e-9 else 0.0
    u0, v0 = min(us), min(vs)
    return [((u - u0) * su, (v - v0) * sv) for u, v in zip(us, vs)]

# --------------------------------------------------------------------------
# Writer: OBJ + a single shared MTL (Kd only, no textures).
# --------------------------------------------------------------------------

def _fmt(v: float) -> str:
    return f"{0.0 if abs(v) < 5e-5 else v:.4f}"


def write_mtl(path: Path) -> None:
    lines = ["# SIC prop palette: vertex colours come from Kd, no textures.",
             "# Generated by tools/make_sic_buildings.py -- do not edit by hand.", ""]
    for name, (r, g, b) in MATERIALS.items():
        lines += [f"newmtl {name}", f"Kd {r:.4f} {g:.4f} {b:.4f}",
                  "Ka 0.0000 0.0000 0.0000", "Ks 0.0000 0.0000 0.0000",
                  "d 1.0000", "illum 1", ""]
    path.write_text("\n".join(lines), encoding="utf-8", newline="\n")


def write_obj(path: Path, mesh: Mesh, header: list[str]) -> None:
    """Serialise one prototype. Positions are de-duplicated on the 5 mm grid so
    the file already matches the validator's merged-vertex topology."""
    index: dict[tuple[float, float, float], int] = {}
    positions: list[Vec] = []
    uvs: list[tuple[float, float]] = []
    uv_index: dict[tuple[float, float], int] = {}
    faces: list[tuple[list[int], list[int], int, str]] = []
    normals: list[Vec] = []

    for item in mesh.polys:
        poly = item.verts
        n = newell(poly)
        normals.append(n)
        vn = len(normals)
        vi: list[int] = []
        for p in poly:
            key = (snap(p[0]), snap(p[1]), snap(p[2]))
            got = index.get(key)
            if got is None:
                positions.append(key)
                got = len(positions)
                index[key] = got
            vi.append(got)
        ti: list[int] = []
        for uv in face_uv(poly, n):
            got = uv_index.get(uv)
            if got is None:
                uvs.append(uv)
                got = len(uvs)
                uv_index[uv] = got
            ti.append(got)
        faces.append((vi, ti, vn, item.mat))

    out: list[str] = [f"# {line}" for line in header]
    out.append(f"mtllib {MTL_NAME}")
    out.append(f"o {path.stem}")
    out += [f"v {_fmt(x)} {_fmt(y)} {_fmt(z)}" for x, y, z in positions]
    out += [f"vt {u:.5f} {v:.5f}" for u, v in uvs]
    out += [f"vn {n[0]:.5f} {n[1]:.5f} {n[2]:.5f}" for n in normals]
    cur = None
    for vi, ti, vn, mat in faces:
        if mat != cur:
            cur = mat
            out.append(f"usemtl {cur}")
        out.append("f " + " ".join(f"{v}/{t}/{vn}" for v, t in zip(vi, ti)))
    path.write_text("\n".join(out) + "\n", encoding="utf-8", newline="\n")


# --------------------------------------------------------------------------
# Validator: reads the OBJ back from disk and applies the map-tooling gate.
# --------------------------------------------------------------------------

@dataclass
class Report:
    name: str
    verts: int          # merged (round(pos*10000)) unique vertices
    faces: int
    tris: int
    open_edges: int
    volume: float
    bbox: tuple[Vec, Vec]

    def ok(self) -> bool:
        return self.open_edges == 0 and self.volume > 0.0 and self.verts < MAX_VERTS


def read_obj(path: Path) -> tuple[list[Vec], list[list[int]]]:
    """Read positions and index lists. Also enforces the loader's index
    contract: every `v/vt/vn` corner must reference an existing element."""
    verts: list[Vec] = []
    faces: list[list[int]] = []
    n_uv = n_nrm = 0
    for line in path.read_text(encoding="utf-8").splitlines():
        if not line or line[0] == "#":
            continue
        tag, *rest = line.split()
        if tag == "v":
            verts.append((float(rest[0]), float(rest[1]), float(rest[2])))
        elif tag == "vt":
            n_uv += 1
        elif tag == "vn":
            n_nrm += 1
        elif tag == "f":
            corner = []
            for tok in rest:
                v, t, n = (int(x) for x in tok.split("/"))
                if not (1 <= v <= len(verts)):
                    raise ValueError(f"{path.name}: v index {v} out of range")
                if not (1 <= t <= n_uv):
                    raise ValueError(f"{path.name}: vt index {t} out of range")
                if not (1 <= n <= n_nrm):
                    raise ValueError(f"{path.name}: vn index {n} out of range")
                corner.append(v - 1)
            if len(corner) < 3:
                raise ValueError(f"{path.name}: face with {len(corner)} corners")
            faces.append(corner)
    return verts, faces


def validate(path: Path) -> Report:
    verts, faces = read_obj(path)
    key = [(int(round(x * MERGE)), int(round(y * MERGE)), int(round(z * MERGE)))
           for x, y, z in verts]
    merged: dict[tuple[int, int, int], int] = {}
    remap: list[int] = []
    for k in key:
        remap.append(merged.setdefault(k, len(merged)))

    fwd: dict[tuple[int, int], int] = {}
    for f in faces:
        idx = [remap[i] for i in f]
        for i in range(len(idx)):
            e = (idx[i], idx[(i + 1) % len(idx)])
            fwd[e] = fwd.get(e, 0) + 1

    open_edges = 0
    seen: set[tuple[int, int]] = set()
    for (a, b), count in fwd.items():
        if (a, b) in seen:
            continue
        back = fwd.get((b, a), 0)
        if back != count:
            open_edges += abs(count - back)
        seen.add((a, b))
        seen.add((b, a))

    tris = sum(len(f) - 2 for f in faces)
    vol = 0.0
    for f in faces:
        a = verts[f[0]]
        for i in range(1, len(f) - 1):
            b, c = verts[f[i]], verts[f[i + 1]]
            vol += (a[0] * (b[1] * c[2] - b[2] * c[1])
                    - a[1] * (b[0] * c[2] - b[2] * c[0])
                    + a[2] * (b[0] * c[1] - b[1] * c[0]))
    vol /= 6.0

    lo = tuple(min(c[i] for c in verts) for i in range(3))
    hi = tuple(max(c[i] for c in verts) for i in range(3))
    if len(verts) != len(merged):
        # The writer de-duplicates on the same grid the toolkit merges on, so a
        # mismatch means some pair of positions is closer than 0.1 mm.
        raise ValueError(f"{path.name}: {len(verts) - len(merged)} duplicate "
                         "vertex position(s) at 1e-4 merge precision")
    return Report(path.stem, len(merged), len(faces), tris, open_edges, vol, (lo, hi))

# --------------------------------------------------------------------------
# Builders. Dimensions in the comments are the researched values; the code
# only ever deviates where a game-friendly massing needs it (flagged with
# "modeled").
# --------------------------------------------------------------------------

# 17 grandstand sections across the length; the seat colours are an authored
# fraction of the real red/yellow/white/orange/purple patchwork.
SEAT_COLORS = (
    "sic_seat_red", "sic_seat_red", "sic_seat_orange", "sic_seat_yellow",
    "sic_seat_white", "sic_seat_orange", "sic_seat_red", "sic_seat_purple",
    "sic_seat_red", "sic_seat_red", "sic_seat_yellow", "sic_seat_orange",
    "sic_seat_white", "sic_seat_red", "sic_seat_purple", "sic_seat_red",
    "sic_seat_orange",
)


def build_main_grandstand(m: Mesh) -> None:
    """主看台: 400 x 40.6 m footprint, roof at 40.42 m, 30 000 seats.

    Sources: 400 m long / 40.6 m wide / 55 684 m2 / 4 storeys / top elevation
    40.42 m / seating 2.74-27 m / 40 m cantilever (Sina 2004-02-24), roof
    400 x 53 m = 21 076 m2 (Xinmin 2003-08-02), 250 columns on a ~8 m grid,
    50 across x 5 deep (Sina 2004-02-24).
    """
    length, depth = 400.0, 40.6
    x0, x1 = -length / 2, length / 2
    z0, z1 = -depth / 2, depth / 2
    seat_y0, seat_y1 = 2.74, 27.0
    roof_y0, roof_y1 = 38.4, 40.42
    terrace_d, steps = 36.0, 24

    # 250 red columns under the stand (50 x 5, ~8 m pitch), front row on the
    # leading edge so the colonnade reads from the track.
    for i in range(50):
        x = x0 + 0.6 + i * (length - 1.2) / 49.0
        for j in range(5):
            z = -19.3 + j * 8.9
            m.add(box(x - 0.6, x + 0.6, 0.0, 2.38, z - 0.6, z + 0.6), "sic_red")
    m.add(box(x0, x1, 2.38, seat_y0, z0, z1), "sic_concrete")  # 看台板

    # Stepped seating, split into the 17 sections so the colour bands read.
    bounds = [x0 + i * length / len(SEAT_COLORS) for i in range(len(SEAT_COLORS) + 1)]
    for s, mat in enumerate(SEAT_COLORS):
        for k in range(steps):
            za = z0 + k * terrace_d / steps
            zb = z0 + (k + 1) * terrace_d / steps
            ytop = seat_y0 + (seat_y1 - seat_y0) * (k + 1) / steps
            m.add(box(bounds[s], bounds[s + 1], seat_y0, ytop, za, zb),
                  "sic_concrete" if k == 0 else mat)

    m.add(box(x0, x1, seat_y0, roof_y0, z0 + terrace_d, z1), "sic_concrete")  # 后部体块到屋顶
    m.add(box(x0, x1, roof_y0, roof_y1, -32.7, z1), "sic_roof")  # 53 m 悬挑屋顶
    for i in range(26):  # 顶层红色立柱
        x = x0 + 0.9 + i * (length - 1.8) / 25.0
        m.add(box(x - 0.9, x + 0.9, seat_y1, roof_y0, 14.6, z0 + terrace_d), "sic_red")


def build_pit_building(m: Mesh) -> None:
    """维修楼: 26 garage bays on a 12 m pitch, Paddock Club above.

    Source: 比赛工作楼 17 096 m2, garages below / VIP suites above.
    The bay count (26) and the 12 x 15 m garage module are *unverified*: public
    Chinese sources say 36 dedicated garages (Sohu 2012) or 33 pit garages
    (CTCC 2009 bulletin). 26 bays are what the circuit brief specifies and they
    keep a 312 m block alongside the 400 m stand.
    """
    bays, pitch = 26, 12.0
    length = bays * pitch
    x0, x1 = -length / 2, length / 2
    z0, z1 = -13.5, 13.5
    garage_top, upper_top, roof_top = 5.4, 11.4, 12.6

    m.add(box(x0, x1, 0.0, garage_top, z0, z1), "sic_concrete")        # 车库层
    m.add(box(x0, x1, garage_top, upper_top, z0, z1), "sic_concrete")   # 包厢层
    m.add(box(x0, x1, upper_top, roof_top, z0, z1), "sic_roof")         # 屋面

    for i in range(bays):  # 26 个卷帘门，1.2 m 门垛
        xa = x0 + i * pitch + 0.6
        m.add(box(xa, xa + pitch - 1.2, 0.35, 4.35, z0 - 0.14, z0), "sic_dark")

    m.add(box(x0 + 1.2, x1 - 1.2, 6.3, 9.9, z0 - 0.14, z0), "sic_glass")  # Paddock Club 玻璃带
    m.add(box(x0, x1, garage_top, 6.1, z0 - 5.4, z0), "sic_roof")          # 维修道雨棚
    m.add(box(x0 + 30, x1 - 30, roof_top, 15.2, z1 - 9.0, z1), "sic_concrete")  # 屋面设备房


def build_north_grandstand(m: Mesh) -> None:
    """副看台: one of the two facing 10 000-seat stands, 26 lotus-leaf canopies.

    Source: two sub-stands of ~10 000 each (Sohu 2012), 26 membrane umbrellas
    over the east and west stands (Sina 2004-04-09) -> 13 per stand. Length and
    rake are modeled from the seat count (28 rows over 180 m).
    """
    length, depth = 180.0, 28.0
    x0, x1 = -length / 2, length / 2
    z0, z1 = -depth / 2, depth / 2
    base_top, seat_top = 1.5, 18.0
    terrace_d, steps = 26.0, 20
    step_d = terrace_d / steps
    rise = (seat_top - base_top) / steps

    m.add(box(x0, x1, 0.0, base_top, z0, z1), "sic_concrete")
    sections = ("sic_seat_red", "sic_seat_white", "sic_seat_red",
                "sic_seat_orange", "sic_seat_red")
    bounds = [x0 + i * length / len(sections) for i in range(len(sections) + 1)]
    for s, mat in enumerate(sections):
        for k in range(steps):
            m.add(box(bounds[s], bounds[s + 1], base_top, base_top + rise * (k + 1),
                      z0 + k * step_d, z0 + (k + 1) * step_d),
                  "sic_concrete" if k == 0 else mat)
    m.add(box(x0, x1, base_top, seat_top, z0 + terrace_d, z1), "sic_concrete")

    leaves = 13
    mast_z = 2.0
    mast_y0 = base_top + rise * (int((mast_z - z0) / step_d) + 1)
    for i in range(leaves):
        x = x0 + (i + 0.5) * length / leaves
        m.add(box(x - 0.35, x + 0.35, mast_y0, 24.2, mast_z - 0.35, mast_z + 0.35),
              "sic_steel")
        m.add(dish(x, mast_z, 6.2, 1.1, 24.2, 22.9, 0.55), "sic_membrane")


def build_control_tower(m: Mesh) -> None:
    """赛事控制塔: podium + shaft + projecting glazed race-control box.

    Source: control + administration towers are the same RC structure, 10 251 m2
    combined; level 1 race control (44 cameras), level 2 timing; the sky bridge
    deck sits at 38.4 m. Tower height itself is *unverified* -- 48.6 m roof /
    56 m mast keeps it clear of the 38.4 m bridge, which is the constraint the
    photos show.
    """
    m.add(box(-20.0, 20.0, 0.0, 11.0, -16.0, 16.0), "sic_concrete")        # 裙房
    m.add(box(-18.0, 18.0, 3.0, 6.2, -16.15, -16.0), "sic_glass")          # 裙房玻璃幕
    m.add(box(-10.0, 10.0, 4.6, 5.2, -21.0, -16.0), "sic_roof")            # 入口雨棚
    m.add(box(-12.0, 12.0, 11.0, 40.0, -10.0, 10.0), "sic_concrete")       # 塔身
    m.add(box(-9.0, 9.0, 30.0, 39.2, -10.15, -10.0), "sic_glass")          # 塔身玻璃幕
    m.add(box(-9.0, 9.0, 16.0, 22.0, -10.15, -10.0), "sic_glass")
    m.add(box(-15.0, 15.0, 40.0, 47.0, -13.5, 10.0), "sic_steel")          # 赛事控制室
    m.add(box(-14.4, 14.4, 40.9, 46.1, -13.65, -13.5), "sic_glass")        # 控制室玻璃幕
    m.add(box(-14.4, 14.4, 40.9, 46.1, 10.0, 10.15), "sic_glass")
    m.add(box(-15.15, -15.0, 40.9, 46.1, -13.0, 9.5), "sic_glass")
    m.add(box(15.0, 15.15, 40.9, 46.1, -13.0, 9.5), "sic_glass")
    m.add(box(-15.5, 15.5, 47.0, 48.6, -14.0, 10.0), "sic_roof")           # 屋盖
    m.add(box(-1.0, 1.0, 48.6, 56.0, -1.0, 1.0), "sic_steel")              # 桅杆


def build_paddock(m: Mesh) -> None:
    """围场 + 新闻中心体块.

    Source: media centre for 500 journalists on a 138 m truss at 38.4 m (the
    bridge itself is the parent map's job, not a prop); team village 26 units of
    ~200 m2. Footprints are modeled as a massing block behind the pits.
    """
    m.add(box(-60.0, 60.0, 0.0, 0.3, -30.0, 30.0), "sic_pavement")     # 围场地坪
    m.add(box(-22.0, 38.0, 0.3, 18.0, 4.0, 30.0), "sic_concrete")       # 新闻中心
    m.add(box(-20.0, 36.0, 3.2, 6.8, 3.86, 4.0), "sic_glass")
    m.add(box(-20.0, 36.0, 10.4, 15.0, 3.86, 4.0), "sic_glass")
    m.add(box(-6.0, 22.0, 6.8, 7.4, 0.0, 4.0), "sic_roof")              # 入口雨棚
    m.add(box(10.0, 30.0, 18.0, 20.6, 8.0, 26.0), "sic_concrete")       # 屋面设备
    for i in range(6):                                                   # 车队生活单元
        xc = -50.0 + i * 20.0
        m.add(box(xc - 7.0, xc + 7.0, 0.3, 4.5, -22.0, -8.0), "sic_concrete")


def build_start_gantry(m: Mesh) -> None:
    """发车灯架: 20 m clear span, five red light pods, open underneath.

    Source: five red light groups over the start line (Douyin Baike / circuit
    description), track max width 20 m (CCTV 2002, CTCC 2004) -> the clear span
    equals the widest track so the legs always stand outside the white line.
    """
    # Hollow Warren truss and narrow tubular uprights. Keep the clearance
    # envelope independent of the visual construction.
    def brace(x0, y0, x1, y1, z, radius):
        dx, dy = x1-x0, y1-y0
        length = math.hypot(dx,dy)
        local = box(-radius,radius,0,length,-radius,radius)
        m.add([[(x0+(dy*x+dx*y)/length, y0+(-dx*x+dy*y)/length,z+w)
                for x,y,w in face] for face in local], "sic_steel")

    for side in (-1,1):
        x = side * 10.75
        m.add(box(x-.72,x+.72,0,.82,-.74,.74), "sic_concrete")
        for z in (-.46,.46):
            m.add(cylinder(x,z,.21,.80,8.0,10), "sic_steel")
        for y in range(1,8):
            m.add(box(x-.15,x+.15,y,y+.09,-.53,.53), "sic_dark")
    for z in (-.52,.52):
        for y in (6.6,7.85):
            m.add(box(-11.2,11.2,y,y+.15,z-.08,z+.08), "sic_steel")
        for i in range(20):
            x = -10.75+1.075*i
            brace(x,6.71 if i%2 else 7.9,x+1.075,7.9 if i%2 else 6.71,z,.052)
    m.add(box(-11.2,11.2,7.98,9.1,-.34,.34), "sic_dark")
    m.add(box(-11.22,11.22,8.02,8.16,-.36,.36), "sic_red")
    for j in range(-2,3):
        x = j*.88
        m.add(box(x-.405,x+.405,5.7,6.82,-.40,.40), "sic_dark")
        for y in (5.99,6.49):
            for rad,z0,z1,mat in [(.229,.39,.54,"sic_steel"),(.182,.53,.56,"sic_lamp")]:
                disc=cylinder(0,0,rad,z0,z1,12)
                m.add([[(x+u,y+w,-v) for u,v,w in face] for face in disc],mat)


def build_tyre_wall(m: Mesh) -> None:
    """轮胎墙标准段: 2.0 x 0.72 x 1.08 m, 3 tyres wide x 3 rows high.

    Unverified (no published SIC segment spec): F1 tyre diameter 0.66-0.72 m and
    the FIA practice of stacking three layers gives the 1.08 m height; the 2 m
    length is the repeat unit the map wants.
    """
    pitch, radius, row_h = 0.66, 0.33, 0.35
    rows, cols = 3, 3
    for r in range(rows):
        for c in range(cols):
            x = (c - (cols - 1) / 2) * pitch
            # Revolve a closed cross section with an open hub and rounded shoulders.
            section = [(0.18, 0), (0.29, 0), (radius, .045),
                       (radius, row_h-.045), (.29, row_h), (.18, row_h)]
            def ring(rad, h):
                return [(snap(x+rad*math.cos(a*math.pi/8)), snap(r*.36+h),
                         snap(rad*math.sin(a*math.pi/8))) for a in range(16)]
            rings = [ring(*v) for v in section]
            m.add([[lo[i-1],lo[i],hi[i],hi[i-1]]
                   for lo,hi in zip(rings,rings[1:]+rings[:1]) for i in range(16)], "sic_tyre")
    for x in (-.33, .33):
        m.add(box(x-.025, x+.025, .01, 1.07, -.345, .345), "sic_tyre")



def build_billboard(m: Mesh) -> None:
    """广告牌: 10 x 3.5 m panel, bottom edge 2.2 m, two 0.45 m posts behind it.

    Unverified (trackside board sizes are not published): 10 x 3.5 m matches the
    big perimeter boards seen on the SIC straights; posts sit behind the panel
    so nothing crosses the racing line.
    """
    m.add(box(-5.0, 5.0, 2.2, 5.7, 0.0, 0.55), "sic_billboard")
    m.add(box(-5.0, 5.0, 5.55, 5.7, -0.08, 0.0), "sic_steel")     # 上下边框
    m.add(box(-5.0, 5.0, 2.2, 2.35, -0.08, 0.0), "sic_steel")
    m.add(box(-5.0, -4.85, 2.35, 5.55, -0.08, 0.0), "sic_steel")  # 左右边框
    m.add(box(4.85, 5.0, 2.35, 5.55, -0.08, 0.0), "sic_steel")
    for xc in (-3.5, 3.5):                                        # 立柱
        m.add(box(xc - 0.225, xc + 0.225, 0.0, 6.2, 0.55, 1.0), "sic_steel")

# --------------------------------------------------------------------------
# Registry + entry point.
# --------------------------------------------------------------------------

@dataclass(frozen=True)
class Proto:
    name: str
    header: tuple[str, ...]
    build: Callable[[Mesh], None]


REGISTRY: tuple[Proto, ...] = (
    Proto("main_grandstand", (
        "main_grandstand -- 上海国际赛车场 主看台 (400 x 40.6 m, roof 40.42 m)",
        "origin: footprint centre on the ground (y=0); +X along the straight,",
        "front (seating) faces -Z; 1 unit = 1 m; Y-up",
        "sources: see docs/buildings-shanghai.md",
    ), build_main_grandstand),
    Proto("pit_building", (
        "pit_building -- 维修楼 / 26 garage bays (312 x 27 m, 12.6 m to roof)",
        "origin: footprint centre on the ground (y=0); garage doors face -Z",
        "1 unit = 1 m; Y-up",
    ), build_pit_building),
    Proto("north_grandstand", (
        "north_grandstand -- 副看台 (180 x 28 m, 13 lotus-leaf canopies)",
        "origin: footprint centre on the ground (y=0); seating faces -Z",
        "1 unit = 1 m; Y-up",
    ), build_north_grandstand),
    Proto("control_tower", (
        "control_tower -- 赛事控制塔 (30 x 30 m podium, 56 m mast top)",
        "origin: podium footprint centre on the ground (y=0)",
        "race-control glazing faces -Z; 1 unit = 1 m; Y-up",
    ), build_control_tower),
    Proto("paddock", (
        "paddock -- 围场 / 新闻中心 massing (120 x 60 m site)",
        "origin: apron centre on the ground (y=0); media centre is at +Z",
        "behind the pits; 1 unit = 1 m; Y-up",
    ), build_paddock),
    Proto("start_gantry", (
        "start_gantry -- 发车灯架 (20 m clear span, 5 red light pods, 9.1 m tall)",
        "origin: span centre on the track surface (y=0); legs at x = +-10 m,",
        "nothing below 5.7 m between them; 1 unit = 1 m; Y-up",
    ), build_start_gantry),
    Proto("tyre_wall", (
        "tyre_wall -- 轮胎墙标准段 (2.0 x 0.72 x 1.08 m, repeat along +X)",
        "origin: segment centre on the ground (y=0); 1 unit = 1 m; Y-up",
    ), build_tyre_wall),
    Proto("billboard", (
        "billboard -- 广告牌 (10 x 3.5 m panel on two 0.45 m posts)",
        "origin: footprint centre on the ground (y=0); face looks at -Z",
        "1 unit = 1 m; Y-up",
    ), build_billboard),
)


def build_all(out_dir: Path) -> list[Report]:
    out_dir.mkdir(parents=True, exist_ok=True)
    write_mtl(out_dir / MTL_NAME)
    reports: list[Report] = []
    for proto in REGISTRY:
        mesh = Mesh()
        proto.build(mesh)
        path = out_dir / f"{proto.name}.obj"
        write_obj(path, mesh, proto.header)
        if mesh.flipped:
            raise RuntimeError(
                f"{proto.name}: {mesh.flipped} solid(s) were wound inside-out; "
                "fix the builder rather than relying on the auto-flip")
        reports.append(validate(path))
    return reports


def main() -> int:
    print(f"writing {OUT_DIR}")
    reports = build_all(OUT_DIR)
    print()
    print(f"{'prototype':18s} {'verts':>7s} {'faces':>7s} {'tris':>7s} "
          f"{'open':>5s} {'volume m3':>14s}   size x/y/z (m)")
    print("-" * 98)
    failed = 0
    for r in reports:
        (x0, y0, z0), (x1, y1, z1) = r.bbox
        line = (f"{r.name:18s} {r.verts:7d} {r.faces:7d} {r.tris:7d} "
                f"{r.open_edges:5d} {r.volume:14.3f}   "
                f"{x1 - x0:.2f} x {y1 - y0:.2f} x {z1 - z0:.2f}")
        print(line)
        if not r.ok():
            failed += 1
            print(f"  FAIL {r.name}: open={r.open_edges} volume={r.volume:.3f} "
                  f"verts={r.verts}")
    print("-" * 98)
    print(f"{len(reports)} prototypes, {sum(r.tris for r in reports)} triangles, "
          f"{'all pass' if not failed else f'{failed} FAILED'}")
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
