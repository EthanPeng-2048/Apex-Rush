import sys, math

# Ray-down test against the dumped scene: which geometry is under a given (x,z)?
path = sys.argv[1]
tris = []
with open(path, "r", encoding="utf-8", errors="replace") as f:
    verts = []
    for line in f:
        if line.startswith("v "):
            p = line.split()
            verts.append((float(p[1]), float(p[2]), float(p[3])))
        elif line.startswith("f "):
            p = line.split()[1:]
            idx = []
            for tok in p:
                idx.append(int(tok.split("/")[0]) - 1)
            for k in range(1, len(idx) - 1):
                tris.append((verts[idx[0]], verts[idx[k]], verts[idx[k + 1]]))

print("verts", len(verts), "tris", len(tris))


def hit(x, z):
    best = None
    who = None
    for i, (a, b, c) in enumerate(tris):
        # 2D point-in-triangle on xz, then barycentric height
        d = (b[2] - c[2]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[2] - c[2])
        if abs(d) < 1e-12:
            continue
        l1 = ((b[2] - c[2]) * (x - c[0]) + (c[0] - b[0]) * (z - c[2])) / d
        l2 = ((c[2] - a[2]) * (x - c[0]) + (a[0] - c[0]) * (z - c[2])) / d
        l3 = 1.0 - l1 - l2
        if l1 < -1e-9 or l2 < -1e-9 or l3 < -1e-9:
            continue
        y = l1 * a[1] + l2 * b[1] + l3 * c[1]
        if best is None or y > best:
            best = y
            who = i
    return best, who


for (x, z) in [(-8.884, 774.9), (-8.884, 774.5), (-9.306, 775.0), (-9.019, 775.0),
               (-8.731, 775.0), (-9.593, 775.0), (-8.44, 775.0)]:
    y, who = hit(x, z)
    print(f"x={x:8.3f} z={z:7.2f}  y={y}  tri={who}")
