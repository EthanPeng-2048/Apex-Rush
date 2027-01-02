"""Build Shanghai surroundings from the local OSM extract in map coordinates."""
from pathlib import Path
import math
import random

from PIL import Image, ImageDraw
import numpy as np
from scipy.interpolate import RegularGridInterpolator
from scipy.spatial import Delaunay, cKDTree


class Prototype:
    def __init__(self, folder, name, material_file=None):
        self.base = folder / name
        self.lines = ["mtllib " + (material_file or f"{name}.mtl"), "usemtl finish"]
        self.vertices = self.triangles = 0

    def face(self, points, uv):
        assert len(points) == len(uv)
        start = self.vertices + 1
        for (x,y,z),(u,v) in zip(points,uv):
            self.lines.extend((f"v {x:.4f} {y:.4f} {z:.4f}", f"vt {u:.5f} {v:.5f}"))
        self.vertices += len(points)
        self.triangles += len(points)-2
        self.lines.append("f " + " ".join(f"{i}/{i}" for i in range(start,self.vertices+1)))

    def save(self, image):
        name = self.base.name
        self.base.with_suffix(".obj").write_text("\n".join(self.lines)+"\n")
        self.base.with_suffix(".mtl").write_text(f"newmtl finish\nKd 1 1 1\nmap_Kd {name}.png\n")
        image.save(self.base.with_suffix(".png"))
        return self.triangles


def grove(folder, name, seed):
    # Three foliage cards per tree. The small twigs are alpha-tested texels.
    rng=random.Random(seed)
    im=Image.new("RGBA",(512,512),(67,81,51,0))
    draw=ImageDraw.Draw(im)
    def branch(x,y,length,angle,level):
        end=(x+math.sin(angle)*length,y-math.cos(angle)*length)
        draw.line((x,y,*end),fill=(70,62,52,255),width=max(1,level*level//2))
        if level:
            for delta in (-.65,0,.65):
                branch(*end,length*rng.uniform(.58,.78),angle+delta+rng.uniform(-.27,.27),level-1)
        else:
            light=rng.randint(-14,14)+int((250-y)*.09)
            for _ in range(62):
                a,b=rng.gauss(end[0],10),rng.gauss(end[1],10)
                k=light+rng.randint(-15,12)
                if 6<a<504 and 6<b<504:
                    draw.ellipse((a-3,b-2,a+4,b+3),fill=(65+k,83+k,49+k,255))
    branch(256,512,147,0,5)
    mesh=Prototype(folder,name)
    for j in range(3):
        a=math.pi*j/3
        x,z=6*math.cos(a),6*math.sin(a)
        mesh.face([(-x,-.15,-z),(x,-.15,z),(x,12,z),(-x,12,-z)],
                  [(0,0),(1,0),(1,1),(0,1)])
    return mesh.save(im)


def site_atlas():
    image = Image.new("RGB", (256, 256))
    draw = ImageDraw.Draw(image)
    swatches = [(108, 116, 116), (156, 159, 153), (67, 114, 123), (77, 136, 109),
                (185, 182, 165), (134, 151, 148), (150, 155, 148), (78, 103, 111)]
    rng = random.Random(156328670)
    for index, color in enumerate(swatches):
        ox = index % 4 * 64
        oy = index // 4 * 128
        for y in range(128):
            for x in range(64):
                level = rng.randrange(-7, 8)
                if index == 1 and (x % 32 < 1 or y % 32 < 1):
                    level -= 12
                if index in (2, 3):
                    level += round(6 * math.sin(x / 4 + y / 7))
                if index >= 4 and 5 < x % 16 < 13 and 7 < y % 27 < 21:
                    color_pixel = (68 + level, 91 + level, 100 + level)
                else:
                    color_pixel = tuple(c + level for c in color)
                image.putpixel((ox + x, oy + y), color_pixel)
        if index == 7:
            for x in range(8, 64, 16):
                draw.line((ox + x, oy, ox + x, oy + 127), fill=(104, 124, 131))
    return image


def polygon_triangles(points):
    """Keep only the Delaunay faces lying inside the mapped outline."""
    ring = np.unique(points[:-1], axis=0, return_index=True)[1]
    points = np.asarray(points[:-1])[np.sort(ring)]
    if len(points) < 3 or np.linalg.matrix_rank(points - points[0]) < 2:
        return
    edge0 = points
    edge1 = np.roll(points, -1, axis=0)

    def inside(q):
        a, b = edge0, edge1
        span = (a[:, 1] > q[1]) != (b[:, 1] > q[1])
        a, b = a[span], b[span]
        count = np.count_nonzero(q[0] < a[:, 0] + (b[:, 0] - a[:, 0]) *
                                 (q[1] - a[:, 1]) / (b[:, 1] - a[:, 1]))
        return count % 2 == 1

    for indices in Delaunay(points).simplices:
        corners = points[indices]
        center = corners.mean(axis=0)
        probes = .03 * center + .97 * (corners + np.roll(corners, -1, axis=0)) / 2
        if inside(center) and all(inside(q) for q in probes):
            yield corners


def append_furniture(root, folder, rows, landmarks, clear, rng):
    from sic_furniture import audience, board, fascia, mast

    costs = {}
    centerline = np.genfromtxt(root / "centerline.csv", delimiter=",", dtype=str, usecols=(0, 1, 3))
    main = centerline[centerline[:, 2] == "main", :2].astype(float)
    pit = cKDTree(centerline[centerline[:, 2] == "pit", :2].astype(float))
    total = 0

    def put(name, x, z, yaw, scale, radius, clearance):
        nonlocal total
        if clear([[x, z]], clearance + radius):
            rows.append(f"{name},{x:.2f},{z:.2f},0,{yaw:.1f},{scale:.3f}")
            total += costs[name]

    costs["floodlight"] = mast(Prototype(folder,"floodlight"))
    costs["stand_fascia"] = fascia(Prototype(folder,"stand_fascia"))
    for distance in (50,100,150):
        key=f"brake_{distance}"
        costs[key]=board(Prototype(folder,key),distance)
    spectators = {"main_grandstand":"crowd_main", "umbrella_stand_a":"crowd_a",
                  "umbrella_stand_b":"crowd_b"}
    for name,key in spectators.items():
        costs[key]=audience(Prototype(folder,key),folder/(name+".obj"))

    arcs=np.r_[0,np.cumsum(np.linalg.norm(np.diff(main,axis=0),axis=1))]
    def frame(d):
        idx=min(len(main)-2,int(np.searchsorted(arcs,d)))
        dx,dz=main[idx+1]-main[idx]
        yaw=math.atan2(dx,dz)
        return main[idx],np.array([math.cos(yaw),-math.sin(yaw)]),math.degrees(yaw)
    for d in range(20,5400,85):
        point,side,angle=frame(d)
        sign=rng.choice((-1,1))
        x,z=point+side*sign*44
        put("floodlight",x,z,angle+90*sign,1,1,39)
    # Brake references follow the approach tangent. Offsets clear the rail
    # and reference the sampled width on the same side as the escape area.
    profile={}
    keys=[]
    for line in (root/"profile.csv").read_text().splitlines():
        f=line.split(",")
        if f[0]!="main": continue
        profile.update({k:float(v) for k,v in (item.split("=") for item in f[2:])})
        keys.append((float(f[1])*arcs[-1],profile.copy()))
    for turn,sign in [(173.5,1),(1247,1),(2806.5,-1),(4461.5,1),(4844.5,-1)]:
        for distance in (150,100,50):
            d=turn-distance
            if turn==173.5 and d<150: continue  # open pit exit
            point,side,angle=frame(d)
            params=min(keys,key=lambda k:abs(k[0]-d))[1]
            suffix="l" if sign<0 else "r"
            edge=sum(params[k+suffix] for k in ("half_width_","runoff_in_","runoff_out_"))
            edge+=params["line_w"]+params["kerb_w"]
            x,z=point+side*sign*(edge+1.25)
            key=f"brake_{distance}"
            if pit.query((x, z))[0] < 8:
                continue
            rows.append(f"{key},{x:.2f},{z:.2f},1.55,{angle:.1f},1")
            total+=costs[key]
    for name,x,z,y,yaw,scale in landmarks:
        if name == "main_grandstand":
            rows.append(",".join(("stand_fascia",x,z,y,yaw,scale)))
            total+=costs["stand_fascia"]
        if name in spectators:
            key=spectators[name]
            rows.append(",".join((key,x,z,y,yaw,scale)))
            total+=costs[key]
    if total > 6000: raise ValueError("track furniture exceeds 6000 triangles")


def populate(root, features):
    root = Path(root)
    folder = root / "props"
    path = root / "props.csv"
    rng = random.Random(545124)
    generated = {"residence", "office", "workshop", "elm", "plane", "floodlight",
                 "stand_fascia", "brake_50", "brake_100", "brake_150",
                 "crowd_main", "crowd_a", "crowd_b"}
    rows = [row for row in path.read_text().splitlines()
            if row.split(",")[0] not in generated and not row.startswith("sic_site_")]
    landmarks = [row.split(",") for row in rows if row and not row.startswith("#")]
    for name, seed in (("elm", 92), ("plane", 81)):
        grove(folder, name, seed)

    centers = np.loadtxt(root / "centerline.csv", delimiter=",", usecols=(0, 1))
    track = cKDTree(centers)
    grid = np.loadtxt(root / "terrain.csv", delimiter=",")
    gx, gz = map(np.unique, (grid[:, 0], grid[:, 1]))
    heights = RegularGridInterpolator((gz, gx), grid[:, 2].reshape(len(gz), len(gx)))
    # Test against authored footprints so the major landmarks retain their
    # existing models instead of being covered by extruded OSM outlines.
    authored = []
    for row in rows:
        if not row or row.startswith("#"):
            continue
        name, x, z, _, yaw, scale = row.split(",")
        vertices = np.asarray([line.split()[1::2] for line in
                               (folder / (name + ".obj")).read_text().splitlines()
                               if line.startswith("v ")], dtype=float)
        theta = math.radians(float(yaw))
        c, ss = math.cos(theta), math.sin(theta)
        rotation = np.array([[c, -ss], [ss, c]])
        authored.append((np.array([float(x), float(z)]), rotation, vertices.min(axis=0) * float(scale),
                         vertices.max(axis=0) * float(scale)))

    def measure(points):
        p = np.asarray(points, dtype=float)
        return p, bool(np.all((p > (gx[0] + 10, gz[0] + 10)) &
                              (p < (gx[-1] - 10, gz[-1] - 10))))

    def clear(p, distance):
        if np.min(track.query(p)[0]) < distance:
            return False
        if distance >= 18:
            for center, rotation, low, high in authored:
                local = (p - center) @ rotation.T
                if np.any(np.all((local > low - 1.0) & (local < high + 1.0), axis=1)):
                    return False
        return True

    atlas_file = folder / "sic_site_diffuse.png"
    site_atlas().save(atlas_file)
    (folder / "sic_site.mtl").write_text("newmtl finish\nKd 1 1 1\nmap_Kd sic_site_diffuse.png\n")
    chunks = {}
    counts = {"roads": 0, "water": 0, "parking": 0, "buildings": 0, "trees": 0}

    def surface(points, elevations, tile, center=None, bottom=False, vertical=False):
        points = np.asarray(points)
        if center is None:
            center = np.mean(points, axis=0)
        cell = tuple(np.floor(center / 140).astype(int))
        if cell not in chunks:
            anchor = np.clip((np.array(cell) + .5) * 140, (gx[0], gz[0]), (gx[-1], gz[-1]))
            if track.query(anchor)[0] < 52:
                choices = np.array([anchor + (dx, dz) for dx in (-46, 0, 46) for dz in (-46, 0, 46)])
                choices = np.clip(choices, (gx[0], gz[0]), (gx[-1], gz[-1]))
                anchor = choices[np.argmax(track.query(choices)[0])]
            anchor = np.round(anchor, 2)
            origin = float(heights(anchor[::-1]).item())
            chunks[cell] = Prototype(folder, f"sic_site_{cell[0]}_{cell[1]}", "sic_site.mtl"), anchor, origin
        mesh, anchor, origin = chunks[cell]
        offset = points - anchor
        # Keep upward winding for all horizontal faces.
        if not vertical:
            a, b = points[1:3] - points[0]
            if (a[0] * b[1] - a[1] * b[0] > 0) != bottom:
                offset = offset[::-1]
                elevations = elevations[::-1]
        u0 = (tile % 4 * 64 + 2) / 256
        u1 = u0 + 60 / 256
        v1 = 1 - (tile // 4 * 128 + 2) / 256
        v0 = v1 - 124 / 256
        uv = [(u0, v0), (u1, v0), (u1, v1), (u0, v1)]
        mesh.face([(x, y - origin, z) for (x, z), y in zip(offset, elevations)], uv[:len(points)])

    def ground(p, lift):
        return heights(np.asarray(p)[:, ::-1]) + lift

    def patch(p, elevation, tile):
        # A closed thin face keeps the ground finish consistent at the seams
        # between separate surfaces under both software and native backface policies.
        center = p.mean(axis=0)
        surface(p, elevation, tile, center)
        surface(p, elevation - .045, tile, center, bottom=True)
        if np.sum(p[:, 0] * np.roll(p[:, 1], -1) - p[:, 1] * np.roll(p[:, 0], -1)) < 0:
            p, elevation = p[::-1], elevation[::-1]
        for i, a in enumerate(p):
            j = (i + 1) % len(p)
            b = p[j]
            ya, yb = elevation[i], elevation[j]
            surface([b, a, a, b], [yb - .045, ya - .045, ya, yb], tile, center, vertical=True)

    for tags, points in features:
        p, inside = measure(points)
        if not inside:
            continue
        kind = tags["kind"]
        if kind == "tree_row":
            d = np.r_[0.0, np.cumsum(np.linalg.norm(np.diff(p, axis=0), axis=1))]
            for station in np.arange(3, d[-1], 7.2):
                x, z = (np.interp(station, d, p[:, axis]) for axis in (0, 1))
                if clear([[x, z]], 24):
                    tree = rng.choice(("elm", "plane"))
                    rows.append(f"{tree},{x:.2f},{z:.2f},0,{rng.uniform(0,180):.1f},{rng.uniform(.65,1.10):.3f}")
                    counts["trees"] += 1
        elif kind == "service":
            width = 2.6
            for a, b in zip(p, p[1:]):
                length = np.linalg.norm(b - a)
                if length < .05:
                    continue
                side = np.array([b[1] - a[1], a[0] - b[0]]) / length * width
                pieces = np.linspace(a, b, max(2, math.ceil(length / 7) + 1))
                for start, end in zip(pieces, pieces[1:]):
                    q = np.array([start - side, start + side, end + side, end - side])
                    if clear(q, 28):
                        patch(q, ground(q, .07), 0)
                        counts["roads"] += 1
        elif kind in ("water", "parking"):
            tile = 2 if kind == "water" else 1
            for triangle in polygon_triangles(p):
                if clear(np.vstack((triangle, triangle.mean(axis=0))), 28):
                    patch(triangle, ground(triangle, .065), tile)
                    counts[kind] += 1
        elif kind == "building" and clear(p, 38):
            elevation = float(np.min(ground(p, 0)))
            height = rng.choice((4.5, 5.8, 8.5, 10.2, 13.0))
            # The generic OSM buildings across the paddock are small service
            # structures. Use their footprints and vary finishes by structure.
            tile = rng.choice((4, 5, 6, 7))
            center = p[:-1].mean(axis=0)
            sign = sum(a[0] * b[1] - a[1] * b[0] for a, b in zip(p, p[1:]))
            if sign < 0:
                p = p[::-1]
            for a, b in zip(p, p[1:]):
                if np.linalg.norm(b - a) > .02:
                    surface([b, a, a, b], [elevation - .4, elevation - .4,
                                           elevation + height, elevation + height], tile, center, vertical=True)
            for triangle in polygon_triangles(p):
                surface(triangle, [elevation + height] * 3, 7, center)
                surface(triangle, [elevation - .4] * 3, 7, center, bottom=True)
            counts["buildings"] += 1

    # Supplement mapped tree rows with clusters in the infield and around
    # outer service roads where individual planting is not mapped.
    for cx, cz in ((-136, 218), (-360, -341), (-558, -160), (-730, -471),
                   (63, -475), (224, -300), (-921, 10), (-860, -661)):
        for _ in range(17):
            x, z = cx + rng.uniform(-42, 42), cz + rng.uniform(-36, 36)
            _, inside = measure([[x, z]])
            if inside and clear([[x, z]], 32):
                tree = rng.choice(("elm", "plane"))
                rows.append(f"{tree},{x:.2f},{z:.2f},0,{rng.uniform(0,180):.1f},{rng.uniform(.52,.96):.3f}")
                counts["trees"] += 1
    total = 0
    for mesh, anchor, _ in chunks.values():
        total += mesh.triangles
        mesh.base.with_suffix(".obj").write_text("\n".join(mesh.lines) + "\n")
        rows.append(f"{mesh.base.name},{anchor[0]:.2f},{anchor[1]:.2f},0,0,1")
    if total > 60000:
        raise ValueError(f"surroundings exceed triangle budget: {total}")
    append_furniture(root, folder, rows, landmarks, clear, random.Random(545124))
    path.write_text("\n".join(rows) + "\n")
    print(f"OSM surroundings: {total} triangles, {counts}")
