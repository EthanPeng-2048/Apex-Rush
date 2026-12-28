#!/usr/bin/env python3
"""SIC reference geometry: OSM centerline -> corner table.

两个模式：

    python tools/sic_reference.py export <overpass.json> <out.geojson>
        一次性：把 Overpass 返回的 way 156328670 导成仓库内的 provenance 文件。

    python tools/sic_reference.py analyze <geojson>
        把折线加密成 1 m 步长、算曲率、切出 16 个弯，打印一张表。

OSM 折线平均点距 21 m，**半径不可信**（T14 只能量到 R≈18 m，真值 10.07 m），
所以这里量出来的是**转角**（累积量，对折线粗糙不敏感）与**弯的位置**，半径只当
初值；官方给了的半径在生成器里覆盖（见 docs/v3-plan.md §3.2）。
"""
import json
import math
import sys

R_EARTH = 6371000.0
SAMPLE_STEP = 1.0        # 加密步长（米）
CURV_WINDOW = 6.0        # 曲率中心差分的半窗（米）
SMOOTH_WINDOW = 8.0      # 曲率滑动平均半窗（米）
CORNER_THRESHOLD = 1.0 / 350.0   # |kappa| 超过它算弯
MERGE_GAP = 35.0         # 同向弯之间短于此的空隙合并
MIN_TURN_DEG = 4.0       # 转角小于它的小段丢掉
TARGET_CORNERS = 16


def load_line(path):
    d = json.load(open(path, encoding="utf-8"))
    feat = d["features"][0]
    coords = feat["geometry"]["coordinates"]
    return [(c[1], c[0]) for c in coords], d


def project(latlon):
    lat0 = sum(p[0] for p in latlon) / len(latlon)
    lon0 = sum(p[1] for p in latlon) / len(latlon)
    k = R_EARTH * math.cos(math.radians(lat0))
    return [(math.radians(lon - lon0) * k, math.radians(lat - lat0) * R_EARTH)
            for lat, lon in latlon]


def catmull_rom_closed(pts, step):
    """Closed Catmull-Rom through pts, resampled to ~step spacing."""
    n = len(pts)
    out = []
    for i in range(n):
        p0 = pts[(i - 1) % n]
        p1 = pts[i]
        p2 = pts[(i + 1) % n]
        p3 = pts[(i + 2) % n]
        seg = math.dist(p1, p2)
        m = max(1, int(round(seg / step)))
        for j in range(m):
            t = j / m
            t2, t3 = t * t, t * t * t
            x = 0.5 * ((2 * p1[0]) + (-p0[0] + p2[0]) * t
                       + (2 * p0[0] - 5 * p1[0] + 4 * p2[0] - p3[0]) * t2
                       + (-p0[0] + 3 * p1[0] - 3 * p2[0] + p3[0]) * t3)
            y = 0.5 * ((2 * p1[1]) + (-p0[1] + p2[1]) * t
                       + (2 * p0[1] - 5 * p1[1] + 4 * p2[1] - p3[1]) * t2
                       + (-p0[1] + 3 * p1[1] - 3 * p2[1] + p3[1]) * t3)
            out.append((x, y))
    return out


def arc_lengths(pts):
    n = len(pts)
    seg = [math.dist(pts[i], pts[(i + 1) % n]) for i in range(n)]
    s = [0.0]
    for v in seg[:-1]:
        s.append(s[-1] + v)
    return s, seg, sum(seg)


def resample(pts, s, seg, total, step):
    """Uniform arc-length resampling of (pts, s, seg)."""
    n = len(pts)
    out = []
    target = 0.0
    acc = 0.0
    i = 0
    while target < total:
        while acc + seg[i] < target:
            acc += seg[i]
            i += 1
            if i >= n:
                i = 0
        t = (target - acc) / seg[i]
        a, b = pts[i], pts[(i + 1) % n]
        out.append((a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t))
        target += step
    return out


def curvature(uniform, step):
    n = len(uniform)
    half = max(1, int(round(CURV_WINDOW / step)))
    k = []
    for i in range(n):
        a = uniform[(i - half) % n]
        b = uniform[(i + half) % n]
        if i + half >= n:
            b = uniform[(i + half) - n]
        if i - half < 0:
            a = uniform[(i - half) + n]
        h1 = math.atan2(b[1] - uniform[i][1], b[0] - uniform[i][0])
        h0 = math.atan2(uniform[i][1] - a[1], uniform[i][0] - a[0])
        d = h1 - h0
        while d > math.pi:
            d -= 2 * math.pi
        while d < -math.pi:
            d += 2 * math.pi
        k.append(d / (2 * half * step))
    # moving average
    half = max(1, int(round(SMOOTH_WINDOW / step)))
    out = []
    for i in range(n):
        acc = 0.0
        for j in range(-half, half + 1):
            acc += k[(i + j) % n]
        out.append(acc / (2 * half + 1))
    return out, step


def runs_of(mask):
    n = len(mask)
    runs = []
    i = 0
    while i < n:
        if mask[i]:
            j = i
            while j + 1 < n and mask[j + 1]:
                j += 1
            runs.append([i, j])
            i = j + 1
        else:
            i += 1
    if len(runs) > 1 and runs[0][0] == 0 and runs[-1][1] == n - 1:
        last = runs.pop()
        runs[0][0] = last[0] - n
    return runs


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    mode = sys.argv[1]

    if mode == "export":
        src, dst = sys.argv[2], sys.argv[3]
        d = json.load(open(src, encoding="utf-8"))
        way = next(e for e in d["elements"] if e["type"] == "way" and e["id"] == 156328670)
        coords = [[round(p["lon"], 7), round(p["lat"], 7)] for p in way["geometry"]]
        if coords[0] == coords[-1]:
            coords.pop()
        doc = {
            "type": "FeatureCollection",
            "name": "shanghai_international_circuit_centerline",
            "license": "ODbL-1.0",
            "attribution": "(c) OpenStreetMap contributors, ODbL 1.0 "
                           "https://www.openstreetmap.org/way/156328670",
            "features": [{
                "type": "Feature",
                "properties": {"osm_way_id": 156328670,
                               "name": "Shanghai International Circuit",
                               "closed": True, "point_count": len(coords)},
                "geometry": {"type": "LineString", "coordinates": coords},
            }],
        }
        json.dump(doc, open(dst, "w", encoding="utf-8"), ensure_ascii=False, indent=1)
        print(f"wrote {dst}: {len(coords)} points")
        return 0

    if mode != "analyze":
        print(__doc__)
        return 1

    latlon, _ = load_line(sys.argv[2])
    xy = project(latlon)
    s, seg, total = arc_lengths(xy)
    print(f"source points={len(xy)} length_raw={total:.2f} m")

    uniform = resample(xy, s, seg, total, SAMPLE_STEP)
    print(f"resampled points={len(uniform)} spacing={SAMPLE_STEP} m")

    kappa, step = curvature(uniform, SAMPLE_STEP)
    n = len(kappa)

    mask = [abs(k) > CORNER_THRESHOLD for k in kappa]
    runs = runs_of(mask)

    # merge same-sign runs separated by a short gap
    merged = []
    for r in runs:
        if merged:
            prev = merged[-1]
            gap_start = (prev[1] + 1) % n
            gap = sum(1 for i in range(gap_start, (r[0] % n)) )
            # approximate gap length in samples
            gap_len = ((r[0] - prev[1] - 1) % n) * step
            sgn_prev = 1 if kappa[prev[0] % n] > 0 else -1
            sgn_now = 1 if kappa[r[0] % n] > 0 else -1
            if gap_len < MERGE_GAP and sgn_prev == sgn_now:
                prev[1] = r[1] if r[1] > prev[1] else r[1] + n
                continue
        merged.append(list(r))

    def turn_at(run):
        idx = [i % n for i in range(run[0], run[1] + 1)]
        return sum(kappa[i] for i in idx) * step

    merged = [r for r in merged if abs(math.degrees(turn_at(r))) >= MIN_TURN_DEG]

    # force to TARGET_CORNERS: merge the smallest into its neighbour, or split the longest
    while len(merged) > TARGET_CORNERS:
        turns = [abs(turn_at(r)) for r in merged]
        i = min(range(len(merged)), key=lambda j: turns[j])
        # merge with the neighbour that has the smaller |turn|
        cand = []
        if i > 0:
            cand.append(i - 1)
        if i + 1 < len(merged):
            cand.append(i + 1)
        if not cand:
            break
        j = min(cand, key=lambda q: abs(turn_at(merged[q])))
        a, b = min(i, j), max(i, j)
        merged[a] = [merged[a][0], merged[b][1]]
        merged.pop(b)
    while len(merged) < TARGET_CORNERS:
        turns = [abs(turn_at(r)) for r in merged]
        i = max(range(len(merged)), key=lambda j: turns[j])
        total_turn = turns[i]
        # split in half by arc length
        run = merged[i]
        idx = [k % n for k in range(run[0], run[1] + 1)]
        half_turn = abs(turn_at(run)) / 2
        acc = 0.0
        split = idx[len(idx) // 2]
        for k in idx:
            acc += abs(kappa[k]) * step
            if acc >= half_turn:
                split = k
                break
        merged[i:i + 1] = [[run[0], split], [split + 1, run[1]]]

    print(f"corners={len(merged)}")
    print(f"{'#':>3} {'d_start':>8} {'d_end':>8} {'len':>7} {'turn':>8} {'Ravg':>8} {'dir':>4}")
    total_turn = 0.0
    table = []
    for idx, r in enumerate(merged, 1):
        a, b = r[0] % n, r[1] % n
        d0 = a * step
        length = (((r[1] - r[0]) % n) + 1) * step
        turn = turn_at(r)
        total_turn += turn
        ravg = length / abs(turn) if abs(turn) > 1e-9 else float("inf")
        print(f"{idx:>3} {d0:>8.1f} {d0 + length:>8.1f} {length:>7.1f} "
              f"{math.degrees(turn):>8.2f} {ravg:>8.2f} {'L' if turn > 0 else 'R':>4}")
        table.append({"index": idx, "d_start": d0, "length": length,
                      "turn_deg": math.degrees(turn), "radius_avg": ravg,
                      "dir": "L" if turn > 0 else "R"})

    print(f"total turn={(math.degrees(total_turn) % 360):.3f} deg (mod 360)")
    print(f"left={sum(1 for c in table if c['dir'] == 'L')} "
          f"right={sum(1 for c in table if c['dir'] == 'R')}")

    out = sys.argv[3] if len(sys.argv) > 3 else None
    if out:
        json.dump({"total_length": total, "corners": table},
                  open(out, "w", encoding="utf-8"), indent=1)
        print("wrote", out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
