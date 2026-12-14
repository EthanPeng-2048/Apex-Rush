#!/usr/bin/env python3
"""Top-down + elevation plot for the official-spec Shanghai map."""
import csv
import math
import os

from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
TRACK = os.path.join(ROOT, "assets", "maps", "shanghai", "track.csv")
OUT = os.path.join(ROOT, "tools", "glb2track")

pts = []
with open(TRACK, encoding="utf-8") as f:
    for line in f:
        if line.startswith("#") or not line.strip():
            continue
        v = [float(x) for x in line.split(",")]
        pts.append(v)

n = len(pts)
xs = [p[0] for p in pts]
zs = [p[1] for p in pts]
ys = [p[2] for p in pts]
ws = [p[3] for p in pts]

min_x, max_x = min(xs), max(xs)
min_z, max_z = min(zs), max(zs)
pad = 120
min_x -= pad
max_x += pad
min_z -= pad
max_z += pad

W, H = 1400, 1000
scale = min(W / (max_x - min_x), H / (max_z - min_z))

def to_px(x, z):
    return (
        int((x - min_x) * scale),
        int((z - min_z) * scale),
    )

img = Image.new("RGB", (W, H), (18, 20, 24))
d = ImageDraw.Draw(img)

# runoff bands (outer)
for i in range(n):
    a, b = pts[i], pts[(i + 1) % n]
    ax, az = a[0], a[1]
    bx, bz = b[0], b[1]
    dx, dz = bx - ax, bz - az
    L = math.hypot(dx, dz)
    if L < 1e-6:
        continue
    ux, uz = dx / L, dz / L
    rx, rz = uz, -ux
    half = a[3] * 0.5
    gl, vl = a[4], a[5]
    gr, vr = a[6], a[7]
    for side, g, v, col in (
        (-1, gl, vl, (46, 110, 50)),
        (1, gr, vr, (110, 92, 48)),
    ):
        o1 = half
        o2 = half + g
        o3 = half + g + v
        p1 = to_px(ax + rx * side * o1, az + rz * side * o1)
        p2 = to_px(ax + rx * side * o2, az + rz * side * o2)
        p3 = to_px(ax + rx * side * o3, az + rz * side * o3)
        q1 = to_px(bx + rx * side * o1, bz + rz * side * o1)
        q2 = to_px(bx + rx * side * o2, bz + rz * side * o2)
        q3 = to_px(bx + rx * side * o3, bz + rz * side * o3)
        d.polygon([p1, p2, q2, q1], fill=(38, 92, 42) if side < 0 else (38, 92, 42))
        d.polygon([p2, p3, q3, q2], fill=col)

# tarmac
for i in range(n):
    a, b = pts[i], pts[(i + 1) % n]
    half = a[3] * 0.5
    dx, dz = b[0] - a[0], b[1] - a[1]
    L = math.hypot(dx, dz)
    if L < 1e-6:
        continue
    ux, uz = dx / L, dz / L
    rx, rz = uz, -ux
    p1 = to_px(a[0] + rx * half, a[1] + rz * half)
    p2 = to_px(a[0] - rx * half, a[1] - rz * half)
    q1 = to_px(b[0] + rx * half, b[1] + rz * half)
    q2 = to_px(b[0] - rx * half, b[1] - rz * half)
    d.polygon([p1, q1, q2, p2], fill=(68, 70, 76))

# centerline
cl = [to_px(p[0], p[1]) for p in pts]
d.line(cl + [cl[0]], fill=(255, 210, 60), width=2)

# start line
sx, sz = to_px(pts[0][0], pts[0][1])
d.ellipse([sx - 8, sz - 8, sx + 8, sz + 8], fill=(255, 80, 80))
d.text((sx + 12, sz - 10), "START", fill=(255, 120, 120))

# turn labels (approx: every local curvature peak)
def curv(i):
    a = pts[i - 1]
    b = pts[i]
    c = pts[(i + 1) % n]
    v1 = (b[0] - a[0], b[1] - a[1])
    v2 = (c[0] - b[0], c[1] - b[1])
    n1 = math.hypot(*v1)
    n2 = math.hypot(*v2)
    if n1 < 1e-6 or n2 < 1e-6:
        return 0.0
    return abs(math.degrees(math.acos(max(-1, min(1, (v1[0]*v2[0]+v1[1]*v2[1])/(n1*n2))))))

peaks = []
for i in range(n):
    if curv(i) > 8 and curv(i) >= curv((i - 1) % n) and curv(i) >= curv((i + 1) % n):
        peaks.append((curv(i), i))
peaks.sort(reverse=True)
labelled = []
for deg, i in peaks:
    if len(labelled) >= 16:
        break
    p = to_px(pts[i][0], pts[i][1])
    if any(abs(p[0] - q[0]) + abs(p[1] - q[1]) < 60 for q in labelled):
        continue
    labelled.append(p)
    d.text((p[0] + 8, p[1] - 16), f"T? {deg:.0f}d", fill=(160, 220, 255))

d.text((20, 20), "Shanghai International Circuit — official-spec authoring", fill=(230, 230, 230))
d.text((20, 44), f"lap={sum(math.hypot(pts[(i+1)%n][0]-pts[i][0], pts[(i+1)%n][1]-pts[i][1]) for i in range(n)):.1f}m  "
        f"width={min(ws):.1f}-{max(ws):.1f}m  elev={min(ys):.2f}-{max(ys):.2f}m  n={n}",
        fill=(180, 180, 180))

img.save(os.path.join(OUT, "shanghai_official_topdown.png"))
print("wrote", os.path.join(OUT, "shanghai_official_topdown.png"))

# --- elevation profile ---
EW, EH = 1200, 360
eimg = Image.new("RGB", (EW, EH), (18, 20, 24))
ed = ImageDraw.Draw(eimg)
cum = [0.0]
for i in range(n):
    a, b = pts[i], pts[(i + 1) % n]
    cum.append(cum[-1] + math.hypot(b[0] - a[0], b[1] - a[1]))
lap = cum[-1]
ymin, ymax = min(ys) - 1.0, max(ys) + 1.0

def epx(s, y):
    return (
        60 + int(s / lap * (EW - 100)),
        EH - 50 - int((y - ymin) / (ymax - ymin) * (EH - 90)),
    )

# official envelope
ed.line([epx(0, 11.24), epx(lap, 11.24)], fill=(200, 80, 80), width=1)
ed.line([epx(0, 4.50), epx(lap, 4.50)], fill=(80, 160, 220), width=1)
ed.text((EW - 220, epx(0, 11.24)[1] - 18), "official T2 +11.24m", fill=(200, 100, 100))
ed.text((EW - 220, epx(0, 4.50)[1] + 6), "official low +4.50m", fill=(100, 170, 220))

el = [epx(cum[i], pts[i][2]) for i in range(n)]
ed.line(el + [el[0]], fill=(255, 210, 60), width=2)
for i in range(0, n, 10):
    x, y = el[i]
    ed.line([(x, EH - 50), (x, EH - 44)], fill=(120, 120, 120))
    ed.text((x - 10, EH - 40), f"{cum[i]:.0f}", fill=(150, 150, 150))
ed.text((20, 16), "Elevation profile (m) vs official axis range", fill=(230, 230, 230))
eimg.save(os.path.join(OUT, "shanghai_official_elev.png"))
print("wrote", os.path.join(OUT, "shanghai_official_elev.png"))
