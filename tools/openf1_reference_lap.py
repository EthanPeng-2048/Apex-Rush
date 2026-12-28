#!/usr/bin/env python3
"""从 OpenF1（免费、免登录）量上赛真实车手遥测的"绝对标尺"。

    python tools/openf1_reference_lap.py --year 2025 --session Qualifying
    python tools/openf1_reference_lap.py --year 2025 --session Race --top 3

产出：某个 session 里最快的一条干净圈，按 5 m 重采样后逐弯给出
**最低速 / 刹车点距离 / 弯心油门 / 挡位**，以及全油门占圈比与最高速。

为什么用 OpenF1 而不是 FastF1：F1 官方遥测源现在要账户认证（付费），OpenF1 免费开放，
采样约 0.28 s（≈3.6 Hz）。**这个分辨率推不出阶跃响应/横摆增益**，所以它只用来定
"绝对包络"（见 docs/feel-metrics.md §1），响应品质那一层靠确定性激励循环。

授权：F1 官方数据不能进仓库。本工具只输出**统计数字**（写进 docs/feel-metrics.md），
原始 trace 留在 %TEMP%\\f1cache，不提交。
"""
import argparse
import json
import os
import sys
import urllib.parse
import urllib.request
from datetime import datetime

BASE = "https://api.openf1.org/v1/"
CACHE = os.path.join(os.environ.get("TEMP", "."), "f1cache")


def api(path, **params):
    url = BASE + path + ("?" + urllib.parse.urlencode(params) if params else "")
    req = urllib.request.Request(url, headers={"User-Agent": "apex-rush-calibration/1.0"})
    with urllib.request.urlopen(req, timeout=120) as r:
        return json.load(r)


def parse_time(s):
    return datetime.fromisoformat(s.replace("Z", "+00:00"))


def find_session(year, session_name, circuit):
    rows = api("sessions", year=year, circuit_short_name=circuit)
    hit = [s for s in rows if s["session_name"].lower() == session_name.lower()]
    if not hit:
        names = sorted({s["session_name"] for s in rows})
        raise SystemExit(f"{year} {circuit} 没有 '{session_name}'，可选：{names}")
    return hit[0]


def build_trace(session_key, driver, date_start, duration):
    """整场 car_data 里切出这一圈，按时间积分出距离。"""
    cd = api("car_data", session_key=session_key, driver_number=driver)
    t0 = parse_time(date_start)
    span = []
    for r in cd:
        t = parse_time(r["date"])
        dt = (t - t0).total_seconds()
        if 0.0 <= dt <= duration + 0.5:
            span.append((dt, float(r["speed"]), float(r["throttle"]), float(r["brake"]),
                         int(r["n_gear"]), int(r["drs"])))
    if len(span) < 50:
        return None
    span.sort()
    ts = [s[0] for s in span]
    # 距离 = ∫v dt（OpenF1 没有距离通道）
    dist, acc = [0.0], 0.0
    for i in range(1, len(ts)):
        v = 0.5 * (span[i - 1][1] + span[i][1]) / 3.6
        acc += v * (ts[i] - ts[i - 1])
        dist.append(acc)
    return dict(t=ts, dist=dist,
                speed=[s[1] for s in span], thr=[s[2] for s in span],
                brake=[s[3] for s in span], gear=[s[4] for s in span], drs=[s[5] for s in span])


def brake_corners(trace, min_drop=25.0, min_gap=80.0):
    """用**刹车事件**切弯，而不是曲率峰。

    为什么不靠曲率：我们的中线来自 OSM 折线（平均点距 ~21 m），仓库自己的
    `tools/sic_reference.py` 就写明"半径不可信"；而真车遥测只有 3.6 Hz。两边都不足以
    定弯位。刹车是尖锐事件——减速多少、从哪开始，都直接可读，且与"手感"定义里的
    "刹车点"完全对应。

    返回：[{索引, 刹车起点 m, 弯心 m, 最低速 km/h, 刹车持续 m}]
    """
    import numpy as np

    dist = np.array(trace["dist"])
    scale = 1.0     # 调用方已经缩放
    sp = np.array(trace["speed"])
    br = np.array(trace["brake"])

    out = []
    on = br > 30.0
    i = 0
    n = len(on)
    while i < n:
        if not on[i]:
            i += 1
            continue
        j = i
        while j + 1 < n and on[j + 1]:
            j += 1
        # 刹车区间 [i, j]，往前 200 m、往后 400 m 找最低速
        a = int(np.searchsorted(dist, dist[i] - 200.0))
        b = int(np.searchsorted(dist, dist[j] + 400.0))
        b = min(b, n - 1)
        if b > a + 2:
            seg = sp[a:b]
            k = int(np.argmin(seg)) + a
            drop = sp[max(0, a)] - sp[k]
            if drop >= min_drop:
                cand = dict(brake_from=float(dist[i]), apex=float(dist[k]),
                            vmin=float(sp[k]), brake_len=float(dist[j] - dist[i]))
                if not out or cand["apex"] - out[-1]["apex"] >= min_gap:
                    out.append(cand)
                elif cand["vmin"] < out[-1]["vmin"]:
                    out[-1] = cand
        i = j + 1
    return out


def analyse(trace, step=5.0):
    import numpy as np

    dist = np.array(trace["dist"])
    grid = np.arange(0.0, dist[-1], step)
    sp = np.interp(grid, dist, trace["speed"])
    th = np.interp(grid, dist, trace["thr"])
    br = np.interp(grid, dist, trace["brake"])
    gear = np.interp(grid, dist, trace["gear"]).round().astype(int)

    half = int(150.0 / step)
    corners = []
    for i in range(half, len(grid) - half):
        seg = sp[i - half:i + half + 1]
        if sp[i] > seg.min() + 1e-9:
            continue
        if sp[i - half] - sp[i] < 15.0 or sp[i + half] - sp[i] < 15.0:
            continue
        if corners and grid[i] - corners[-1]["d"] < 120.0:
            continue
        j = i
        while j > 1 and br[j] < 30.0:
            j -= 1
        corners.append(dict(d=round(float(grid[i]), 1), vmin=round(float(sp[i]), 1),
                            brake_m=round(float(grid[i] - grid[j]) if br[j] >= 30.0 else 0.0, 1),
                            thr_apex=round(float(th[i]), 1), gear=int(gear[i])))

    dt = np.diff(np.array(trace["t"]))
    return dict(lap_length_m=round(float(dist[-1]), 1),
                samples=len(trace["t"]),
                median_dt_ms=round(float(np.median(dt)) * 1000, 1),
                vmax_kmh=round(float(max(trace["speed"])), 1),
                full_throttle_pct=round(100.0 * float(np.mean(np.array(trace["thr"]) > 95)), 1),
                brake_pct=round(100.0 * float(np.mean(np.array(trace["brake"]) > 30)), 1),
                corners=corners)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--year", type=int, default=2025)
    ap.add_argument("--session", default="Qualifying")
    ap.add_argument("--circuit", default="Shanghai")
    ap.add_argument("--top", type=int, default=1, help="对比前 N 快圈")
    ap.add_argument("--out", default="")
    ap.add_argument("--map-dir", default="assets/maps/shanghai_intl",
                    help="给地图目录则按刹车事件切弯（真车弯位）；给空串则退化为速度极小值")
    ap.add_argument("--lap-length", type=float, default=5451.0,
                    help="真实圈长（米），用于把积分出来的里程缩放到我们赛道")
    args = ap.parse_args()

    ses = find_session(args.year, args.session, args.circuit)
    key = ses["session_key"]
    print(f"{args.year} {ses['session_name']} @ {args.circuit}  session_key={key}")
    laps = api("laps", session_key=key)
    clean = [l for l in laps
             if l.get("lap_duration") and not l.get("is_pit_out_lap")
             and l.get("duration_sector_1") and l.get("duration_sector_3")]
    clean.sort(key=lambda l: l["lap_duration"])
    if not clean:
        print("没有干净的圈", file=sys.stderr)
        return 1

    results = []
    for lap in clean[: args.top]:
        tr = build_trace(key, lap["driver_number"], lap["date_start"], lap["lap_duration"])
        if tr is None:
            continue
        res = analyse(tr)
        res.update(year=args.year, session=ses["session_name"],
                   driver=lap["driver_number"], lap_number=lap.get("lap_number"),
                   lap_time_s=round(lap["lap_duration"], 3),
                   sector1=lap.get("duration_sector_1"), sector2=lap.get("duration_sector_2"),
                   sector3=lap.get("duration_sector_3"),
                   i1_speed=lap.get("i1_speed"), i2_speed=lap.get("i2_speed"),
                   trap_speed=lap.get("st_speed"))
        if args.map_dir:
            # 按刹车事件切弯（真车自己的弯位），索引即弯序
            zones = brake_corners(tr)
            scale = args.lap_length / float(tr["dist"][-1])
            res["brake_zones"] = [
                dict(order=i + 1, brake_from=round(z["brake_from"] * scale, 1),
                     apex=round(z["apex"] * scale, 1),
                     vmin=round(z["vmin"], 1),
                     brake_len=round(z["brake_len"] * scale, 1))
                for i, z in enumerate(zones)]
        results.append(res)
        print(f"\n车手 #{res['driver']}  第 {res['lap_number']} 圈  {res['lap_time_s']:.3f}s "
              f"(S {res['sector1']:.3f}/{res['sector2']:.3f}/{res['sector3']:.3f})")
        print(f"  里程 {res['lap_length_m']:.0f} m  采样 {res['samples']} 点 / "
              f"中位 {res['median_dt_ms']:.0f} ms  最高速 {res['vmax_kmh']:.0f} km/h")
        print(f"  全油门占圈 {res['full_throttle_pct']:.1f}%   刹车占圈 {res['brake_pct']:.1f}%"
              f"   测速点 {res['trap_speed']} km/h")
        if res.get("brake_zones"):
            print(f"  {'弯序':>4} {'刹车起点m':>10} {'弯心m':>8} {'最低速km/h':>10} {'刹车长m':>8}")
            for z in res["brake_zones"]:
                print(f"  {z['order']:4d} {z['brake_from']:10.0f} {z['apex']:8.0f} "
                      f"{z['vmin']:10.1f} {z['brake_len']:8.0f}")
        else:
            print(f"  {'#':>3} {'d(m)':>7} {'最低速':>8} {'刹车点m':>8} {'弯心油门%':>9} {'挡':>3}")
            for i, c in enumerate(res["corners"], 1):
                print(f"  {i:3d} {c['d']:7.0f} {c['vmin']:8.1f} {c['brake_m']:8.0f} "
                      f"{c['thr_apex']:9.1f} {c['gear']:3d}")

    os.makedirs(CACHE, exist_ok=True)
    out = args.out or os.path.join(CACHE, f"sic_{args.year}_{args.session}.json")
    with open(out, "w", encoding="utf-8") as f:
        json.dump(results, f, ensure_ascii=False, indent=1)
    print(f"\n写到 {out}（只提交文档里的统计表，原始 trace 不进仓库）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
