#!/usr/bin/env python3
"""从上赛真实 F1 遥测里量出"绝对标尺"：每个弯的最低速、刹车点、全油门比例。

    python tools/f1_reference_lap.py [--year 2025] [--event "Chinese Grand Prix"] [--session Q]

为什么只用这个（而不是直接对轨迹）：FastF1 给的 car data 只有几赫兹，**推不出**阶跃响应、
横摆增益这类"手感"量。它能定的是**包络与节奏**——同一弯的最低速、刹车点、全油门占圈比、
刹车与转向重叠比例。这些是绝对量，能判"我们的车是不是同一个性能级"。

依赖 fastf1（**不在** MiMo 运行时里，需要单独 venv）：
    python -m venv %TEMP%\\f1env
    %TEMP%\\f1env\\Scripts\\python -m pip install fastf1
    %TEMP%\\f1env\\Scripts\\python tools\\f1_reference_lap.py

授权：F1 官方遥测不能进仓库。这个脚本只产出**统计数字**（写进 docs/physics-v3.md 的表），
原始 trace 一律留在缓存目录里，不提交。
"""
import argparse
import json
import os
import sys

import numpy as np

CACHE = os.path.join(os.environ.get("TEMP", "."), "f1cache")


def load_session(year, event, ident):
    import fastf1

    os.makedirs(CACHE, exist_ok=True)
    fastf1.Cache.enable_cache(CACHE)
    ses = fastf1.get_session(year, event, ident)
    ses.load(telemetry=True, weather=False, messages=False)
    return ses


def pick_lap(ses):
    """选一条干净且快的圈：非进站圈、全绿、本 session 最快。"""
    best = None
    for drv in ses.drivers:
        try:
            laps = ses.laps.pick_drivers(drv)
        except Exception:
            continue
        for _, lap in laps.iterlaps():
            if lap["PitInTime"] is not None or lap["PitOutTime"] is not None:
                continue
            if str(lap["TrackStatus"]) != "1":
                continue
            if lap["LapTime"] is None or lap["LapTime"] != lap["LapTime"]:
                continue
            if best is None or lap["LapTime"] < best[1]["LapTime"]:
                best = (drv, lap)
    return best


def analyse(lap):
    tel = lap.get_car_data().add_distance()
    t = tel.to_pandas() if hasattr(tel, "to_pandas") else tel
    dist = np.asarray(t["Distance"], dtype=float)
    speed = np.asarray(t["Speed"], dtype=float)          # km/h
    brake = np.asarray(t["Brake"], dtype=float)
    thr = np.asarray(t["Throttle"], dtype=float)
    gear = np.asarray(t["nGear"], dtype=float)

    # 等距重采样（遥测本身不均匀，按 5 m 摊平便于找极值）
    grid = np.arange(dist[0], dist[-1], 5.0)
    sp = np.interp(grid, dist, speed)
    br = np.interp(grid, dist, brake)
    th = np.interp(grid, dist, thr)

    dt = np.diff(dist) / np.maximum(np.diff(t["Time"].dt.total_seconds()) if hasattr(t["Time"], "dt")
                                    else np.arange(1, len(dist)) * 0.2, 1e-6)

    # 弯心 = 速度局部极小（窗口 150 m 内最低，且比两侧低 15 km/h 以上）
    w = 30   # 30 * 5 m = 150 m 半窗
    corners = []
    for i in range(w, len(grid) - w):
        seg = sp[i - w:i + w + 1]
        if sp[i] > seg.min() + 1e-9:
            continue
        if sp[i - w] - sp[i] < 15.0 or sp[i + w] - sp[i] < 15.0:
            continue
        if corners and grid[i] - corners[-1]["d"] < 120.0:
            continue
        # 刹车点：从弯心往前找刹车第一次 >30% 的位置
        j = i
        while j > 1 and br[j] < 30.0:
            j -= 1
        brake_m = grid[i] - grid[j] if br[j] >= 30.0 else 0.0
        corners.append(dict(d=float(grid[i]), vmin=float(sp[i]), brake_m=float(brake_m),
                            thr_at_apex=float(th[i]), gear=int(gear[min(len(gear) - 1,
                                                                     np.searchsorted(dist, grid[i]))])))

    total = float(dist[-1] - dist[0])
    out = dict(
        lap_length_m=total,
        samples=int(len(dist)),
        median_dt_s=float(np.median(np.diff(t["Time"].dt.total_seconds()))),
        vmax=float(speed.max()),
        full_throttle_frac=float((thr > 95).mean()),
        brake_frac=float((brake > 30).mean()),
        corners=corners,
    )
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--year", type=int, default=2025)
    ap.add_argument("--event", default="Chinese Grand Prix")
    ap.add_argument("--session", default="Q")
    ap.add_argument("--out", default="")
    args = ap.parse_args()

    ses = load_session(args.year, args.event, args.session)
    best = pick_lap(ses)
    if best is None:
        print("没找到干净的快圈", file=sys.stderr)
        return 1
    drv, lap = best
    print(f"{args.year} {args.event} {args.session}: {drv}  "
          f"{lap['LapTime']}  (lap {lap['LapNumber']})")
    res = analyse(lap)
    res.update(year=args.year, session=args.session, driver=drv,
               lap_time_s=float(lap["LapTime"].total_seconds()))
    print(f"圈长 {res['lap_length_m']:.0f} m  采样 {res['samples']} 点  "
          f"中位采样间隔 {res['median_dt_s'] * 1000:.0f} ms")
    print(f"最高速 {res['vmax']:.0f} km/h   全油门占 {res['full_throttle_frac'] * 100:.1f}%   "
          f"刹车占 {res['brake_frac'] * 100:.1f}%")
    print(f"\n{'#':>3} {'d(m)':>7} {'最低速':>8} {'刹车点(m)':>9} {'弯心油门%':>9} {'挡':>3}")
    for i, c in enumerate(res["corners"], 1):
        print(f"{i:3d} {c['d']:7.0f} {c['vmin']:8.1f} {c['brake_m']:9.0f} "
              f"{c['thr_at_apex']:9.0f} {c['gear']:3d}")
    out = args.out or os.path.join(CACHE, f"sic_{args.year}_{args.session}.json")
    with open(out, "w", encoding="utf-8") as f:
        json.dump(res, f, ensure_ascii=False, indent=1)
    print(f"\n写到 {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
