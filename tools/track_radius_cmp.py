#!/usr/bin/env python3
"""把地图中线的弯道半径和真实 GPS 逐段比 —— 用来回答"是几何错了还是物理错了"。

`--lap-sim-trace` 能告诉我们某个弯快了 24 km/h，但回答不了"为什么"。这个工具用
真实 GPS 的**形状**和我们的中线逐段比曲率半径：两边用同一个切线夹角法、同一个
12 m 基线（= lapsim 的 `curvatureHalfWindow=6`），所以比的是几何本身。

对齐方式是"距发夹多少米"——发夹是两边全圈唯一的最慢点，不需要知道距离轴零点。

    先跑一遍（会请求 OpenF1，结果缓存在 %TEMP%）：
    $env:MIMO_PYTHON tools/track_radius_cmp.py

只输出数字：GPS 轨迹不进仓库、不参与造中线（授权约束，见 docs/lap-sim-trace.md §4）。
"""

from __future__ import annotations

import argparse
import csv
import json
import math
import os
import sys
import urllib.request

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CENTERLINE = os.path.join(REPO, "assets", "maps", "shanghai_intl", "centerline.csv")
HALF_M = 6.0   # 和 lapsim 的 curvatureHalfWindow 保持一致


def load_main_corridor() -> list:
    pts = []
    with open(CENTERLINE, newline="", encoding="utf-8") as f:
        for row in csv.reader(f):
            if not row or row[0].strip().startswith("#"):
                continue
            if row[3].strip() != "main":
                continue
            pts.append((float(row[0]), float(row[1])))
    return pts


def arc_table(pts: list):
    n = len(pts)
    seg = [math.dist(pts[i], pts[(i + 1) % n]) for i in range(n)]
    s = [0.0]
    for v in seg[:-1]:
        s.append(s[-1] + v)
    return s, sum(seg)


def resample(pts: list, s: list, total: float, step: float):
    n = len(pts)
    count = max(64, int(round(total / step)))
    real = total / count
    out, i = [], 0
    for k in range(count):
        target = k * real
        while i + 1 < n and s[i + 1] < target:
            i += 1
        j = (i + 1) % n
        span = (s[j] - s[i]) if j else (total - s[i])
        t = 0.0 if span <= 0 else (target - s[i]) / span
        a, b = pts[i], pts[j]
        out.append((a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t))
    return out, real


def radii(pts: list, step: float) -> list:
    """|切线夹角| / 基线长度。a = i-half，b = i，c = i+half（和 lapsim 同序）。"""
    n = len(pts)
    half = max(1, int(round(HALF_M / step)))
    base = 2.0 * half * step
    out = []
    for i in range(n):
        a, b, c = pts[(i - half) % n], pts[i], pts[(i + half) % n]
        h1 = math.atan2(c[1] - b[1], c[0] - b[0])
        h0 = math.atan2(b[1] - a[1], b[0] - a[0])
        d = h1 - h0
        while d > math.pi:
            d -= 2 * math.pi
        while d < -math.pi:
            d += 2 * math.pi
        k = abs(d) / base
        out.append(float("inf") if k < 1e-9 else 1.0 / k)
    return out


def gps_path(session_key: int, driver: int, t0: str, t1: str) -> list:
    url = (f"https://api.openf1.org/v1/location?session_key={session_key}"
           f"&driver_number={driver}&date>={t0}&date<={t1}")
    with urllib.request.urlopen(url, timeout=90) as r:
        rows = json.loads(r.read().decode("utf-8"))
    return [(float(x["x"]), float(x["y"])) for x in rows]


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--session-key", type=int, default=9994)
    ap.add_argument("--driver", type=int, default=81)
    ap.add_argument("--from", dest="t0", default="2025-03-22T07:58:40.095000+00:00")
    ap.add_argument("--to", dest="t1", default="2025-03-22T08:00:10.736000+00:00")
    ap.add_argument("--hairpin-ours", type=float, default=4474.0)
    ap.add_argument("--hairpin-ref", type=float, default=4771.0)
    args = ap.parse_args()

    ours = load_main_corridor()
    s, total = arc_table(ours)
    op, ostep = resample(ours, s, total, 2.0)
    orr = radii(op, ostep)
    print(f"我方中线 {len(ours)} 点，全长 {total:.1f} m → 重采样 {len(op)} 点 @ {ostep:.2f} m")
    print(f"  全圈最小半径 {min(orr):.1f} m")
    print()

    g = gps_path(args.session_key, args.driver, args.t0, args.t1)
    gs, gtotal = arc_table(g)
    gp, gstep = resample(g, gs, gtotal, 2.0)
    k = total / gtotal
    gp = [(x * k, y * k) for x, y in gp]
    gstep *= k
    grr = radii(gp, gstep)
    print(f"真实 GPS {len(g)} 点 → 重采样 {len(gp)} 点，缩放到同一全长")
    print(f"  全圈最小半径 {min(grr):.1f} m")
    print()

    print("| 距发夹 | 我方半径 | 真实半径 | 我方/真实 |")
    print("|---|---|---|---|")
    for back in (-3900, -3700, -3500, -3300, -3100, -2900, -2700,
                 -1500, -900, -500, -300, -100, 0, 200, 400):
        oi = int(round(((args.hairpin_ours + back) % total) / ostep)) % len(op)
        gi = int(round(((args.hairpin_ref + back) % (gtotal * k)) / gstep)) % len(gp)
        ro, rg = orr[oi], grr[gi]
        cell = lambda r: "直道" if r > 1e8 else f"{r:.0f} m"   # noqa: E731
        ratio = "--" if (rg > 1e8 or ro > 1e8) else f"{ro / rg:.2f}"
        print(f"| {back:+d} m | {cell(ro)} | {cell(rg)} | {ratio} |")
    return 0


if __name__ == "__main__":
    sys.exit(main())
