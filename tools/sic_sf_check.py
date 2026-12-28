#!/usr/bin/env python3
"""独立验证上赛计时线（S/F）在地图里的位置。

背景：`tools/make_shanghai_intl.py` 的 `build_geometry()` 里，
`rotate_to_origin(dense, 312.0 * scale, ...)` 这一行的 `312.0` 是个**手工常数** ——
"从中线起点沿弧长挪 312 m 作为 u=0"。同文件里所有按"距 u=0 的米数"写的数据
（`PIT_LANE_START=4900`、`drs,3600,4400`、`drs,0.002,0.075`）都假定 u=0 就是 S/F。

本工具用一条**与里程积分无关**的判据来查这件事：从计时线到全圈最慢弯（发夹）的
**弧长占整圈比例**。比例是相似变换不变量，所以不需要知道 OpenF1 的坐标单位，
也不受它积分误差影响。

    python tools/sic_sf_check.py --year 2025 --session Qualifying

判读：真实比例和我方 u 参数的比例之差 × 圈长 = 计时线的位置误差。
"""

from __future__ import annotations

import argparse
import json
import math
import sys
import urllib.parse
import urllib.request

BASE = "https://api.openf1.org/v1/"
LAP_LENGTH_M = 5451.24


def api(path: str, **params):
    """OpenF1 的时间过滤参数写作 `date>=...`，不能被 urlencode 转义，所以手工拼。"""
    url = BASE + path
    plain, encoded = [], []
    for k, v in params.items():
        if k.endswith((">", "<", ">=", "<=")):
            plain.append(f"{k}{urllib.parse.quote(str(v), safe=':+')}")
        else:
            encoded.append(f"{urllib.parse.quote(k)}={urllib.parse.quote(str(v), safe=':+')}")
    query = "&".join(encoded + plain)
    with urllib.request.urlopen(url + ("?" + query if query else ""), timeout=90) as r:
        return json.loads(r.read().decode("utf-8"))


def secs(iso: str) -> float:
    """'2025-03-22T07:58:40.095000+00:00' -> 当天秒数（够用来做差）。"""
    return int(iso[11:13]) * 3600 + int(iso[14:16]) * 60 + float(iso[17:26])


def add_secs(iso: str, dt: float) -> str:
    t = secs(iso) + dt
    hh = int(t // 3600)
    mm = int((t - hh * 3600) // 60)
    ss = t - hh * 3600 - mm * 60
    return f"{iso[:11]}{hh:02d}:{mm:02d}:{ss:09.6f}+00:00"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--year", type=int, default=2025)
    ap.add_argument("--session", default="Qualifying")
    ap.add_argument("--circuit", default="Shanghai")
    ap.add_argument("--driver", type=int, default=81)
    ap.add_argument("--lap-target", type=float, default=90.641, help="要找的那一圈的圈速")
    ap.add_argument("--our-frac", type=float, default=0.8208,
                    help="我方地图里发夹所在的 u（缺省 4474/5451）")
    args = ap.parse_args()

    sessions = api("sessions", year=args.year, circuit_short_name=args.circuit)
    hit = [s for s in sessions if s.get("session_name") == args.session]
    if not hit:
        raise SystemExit(f"没找到 {args.year} {args.circuit} {args.session}")
    sk = hit[0]["session_key"]

    laps = api("laps", session_key=sk, driver_number=args.driver)
    cand = [l for l in laps if l.get("lap_duration")]
    if not cand:
        raise SystemExit("这位车手没有可用圈")
    lap = min(cand, key=lambda l: abs(l["lap_duration"] - args.lap_target))
    t0, dur = lap["date_start"], lap["lap_duration"]
    t1 = add_secs(t0, dur)
    print(f"session_key={sk}  车 {args.driver}  第 {lap['lap_number']} 圈  {dur:.3f} s")

    loc = api("location", session_key=sk, driver_number=args.driver, **{"date>=": t0, "date<=": t1})
    car = api("car_data", session_key=sk, driver_number=args.driver, **{"date>=": t0, "date<=": t1})
    print(f"定位 {len(loc)} 点 / 车辆数据 {len(car)} 点（同一段时间）")
    if len(loc) < 50 or len(car) < 50:
        raise SystemExit("数据不足，换个源重试")

    pts = [(float(r["x"]), float(r["y"])) for r in loc]
    s = [0.0]
    for i in range(1, len(pts)):
        s.append(s[-1] + math.dist(pts[i], pts[i - 1]))
    total = s[-1]

    slow = min(car, key=lambda r: r["speed"])
    frac_time = (secs(slow["date"]) - secs(t0)) / dur
    ti = min(len(pts) - 1, max(0, int(round(frac_time * (len(pts) - 1)))))
    frac = s[ti] / total

    print()
    print(f"全圈最慢点 {slow['speed']} km/h，出现在圈内时间比 {frac_time:.4f}")
    print(f"→ 该点沿 GPS 轨迹的弧长占比 = {frac:.4f}")
    print()
    print("| 来源 | 发夹所在的圈内比例 |")
    print("|---|---|")
    print(f"| OpenF1 GPS 轨迹（本次） | {frac:.4f} |")
    print(f"| 我方地图的 u 参数 | {args.our_frac:.4f} |")
    err = (frac - args.our_frac) * LAP_LENGTH_M
    print()
    print(f"差值 × 圈长（{LAP_LENGTH_M:.0f} m）= **{err:+.0f} m**")
    print("正数表示：真实计时线在我方 u=0 **之前** 这么多米。")
    print("对照 tools/make_shanghai_intl.py 里硬编码的 312.0 m —— 两者应基本相等。")
    return 0


if __name__ == "__main__":
    sys.exit(main())
