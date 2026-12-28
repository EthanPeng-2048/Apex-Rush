#!/usr/bin/env python3
"""Draw a clean 2D outline of a map's main corridor (centerline + corner numbers).

    python tools/track_outline.py assets/maps/shanghai_intl ../out.png

只吃作者源 centerline.csv（x, z, y 列序），不依赖引擎：用来一眼看赛道形状、
起终点位置与 16 个弯的编号落点。
"""
import math
import os
import sys

from PIL import Image, ImageDraw

# 16 弯的编号表与 make_shanghai_intl.py 的 CORNER_TABLE 同源
CORNERS = [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16]
CORNER_D = [173.5, 300.0, 420.0, 523.0, 1007.5, 1247.0, 1594.5, 1947.0,
            2204.0, 2323.5, 2806.5, 2867.0, 3145.0, 4461.5, 4562.5, 4844.5]


def load_centerline(map_dir, corridor="main"):
    pts = []
    with open(os.path.join(map_dir, "centerline.csv"), encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            c = [p.strip() for p in line.split(",")]
            if (c[3] or "main") != corridor:
                continue
            pts.append((float(c[0]), float(c[1])))
    return pts


def cum_dist(pts):
    d = [0.0]
    for a, b in zip(pts, pts[1:]):
        d.append(d[-1] + math.dist(a, b))
    return d


def main():
    map_dir = sys.argv[1] if len(sys.argv) > 1 else r"assets/maps/shanghai_intl"
    out = sys.argv[2] if len(sys.argv) > 2 else "track_outline.png"
    pts = load_centerline(map_dir)
    if not pts:
        print("no centerline points")
        return 1
    dist = cum_dist(pts)
    lap = dist[-1]

    W, H, pad = 1400, 1400, 90
    xs = [p[0] for p in pts]
    zs = [p[1] for p in pts]
    span = max(max(xs) - min(xs), max(zs) - min(zs)) or 1.0
    k = (min(W, H) - 2 * pad) / span
    cx = (max(xs) + min(xs)) * 0.5
    cz = (max(zs) + min(zs)) * 0.5

    def to_px(p):
        return (W * 0.5 + (p[0] - cx) * k, H * 0.5 - (p[1] - cz) * k)

    img = Image.new("RGB", (W, H), (16, 20, 26))
    dr = ImageDraw.Draw(img)
    poly = [to_px(p) for p in pts]
    dr.line(poly + [poly[0]], fill=(150, 158, 168), width=3, joint="curve")

    # 起终点（第一条中心线点就是 S/F）
    sf = poly[0]
    dr.line([(sf[0] - 14, sf[1]), (sf[0] + 14, sf[1])], fill=(240, 200, 60), width=5)
    dr.text((sf[0] + 18, sf[1] - 6), "S/F", fill=(240, 200, 60))

    # 弯号：沿弧长插值到 poly 上
    for num, target in zip(CORNERS, CORNER_D):
        i = 0
        while i + 1 < len(dist) and dist[i + 1] < target:
            i += 1
        p = poly[min(i, len(poly) - 1)]
        r = 11
        dr.ellipse([p[0] - r, p[1] - r, p[0] + r, p[1] + r], outline=(90, 170, 255), width=2)
        dr.text((p[0] - (8 if num >= 10 else 4), p[1] - 5), str(num), fill=(200, 225, 255))

    dr.text((24, 20), f"{os.path.basename(os.path.normpath(map_dir))}  "
                      f"lap {lap:.1f} m  16 corners", fill=(200, 205, 212))
    img.save(out)
    print(f"wrote {out}  ({len(pts)} points, lap {lap:.1f} m)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
