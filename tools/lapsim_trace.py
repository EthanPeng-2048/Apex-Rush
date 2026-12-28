#!/usr/bin/env python3
"""把 --lap-sim-trace 的逐点剖面和真实杆位圈（docs/feel-metrics.md §1.3）摆进同一张表。

为什么需要它：总圈速会互相抵消 —— 一个弯快了、另一个弯慢了，圈速看不出来。
逐点表才能回答"哪个弯偏快、哪个弯偏慢"。

用法：
    apex-rush --lap-sim --map shanghai_intl --lap-sim-trace .verify/trace.csv
    python tools/lapsim_trace.py .verify/trace_2025.csv
    python tools/lapsim_trace.py .verify/trace_2025.csv --json .verify/lapsim_2025.json

坐标系：trace 的 d_m 现在从**计时线**起算（引擎按地图的 `lap_line_m` 重排过），
真实遥测的 d 也从计时线起算，所以两条轴已经是同一个零点。本工具仍然做一次自动
对齐并把求出的偏移打印出来 —— 偏移本身就是要被观察的量之一：它现在应当是
±20 m 量级（实测 +21 m，来源见 docs/lap-sim-trace.md §2.5；T25 之前是 −297 m）。
"""

from __future__ import annotations

import argparse
import csv
import json
import math
import sys
from dataclasses import dataclass
from typing import List, Optional

# 真实 2025 上赛杆位圈（Piastri 1:30.641）按刹车事件切出来的五个重刹弯。
# 来源 OpenF1 session_key=9994 第 19 圈，见 docs/feel-metrics.md §1.3。
# 字段：名称, 刹车起点 m, 弯心 m, 最低速 km/h, 刹车持续 m
REFERENCE = [
    ("T1-T2 snail", 526.0, 887.0, 97.0, 188.0),
    ("T6 slow left", 1467.0, 1571.0, 82.0, 84.0),
    ("T9/T10", 2197.0, 2522.0, 122.0, 49.0),
    ("T11-T13 snail", 3026.0, 3120.0, 99.0, 66.0),
    ("T14 hairpin", 4643.0, 4771.0, 65.0, 115.0),
]
REFERENCE_LAP_S = 90.641
REFERENCE_VMAX_KMH = 330.0
REFERENCE_FULL_THROTTLE = 0.580   # 占圈时间比
REFERENCE_BRAKE = 0.162

BRAKE_THRESHOLD = -1.0     # m/s^2：低于这个才算"在刹车"
THROTTLE_FRACTION = 0.9    # a / a_avail 超过这个算"全油门"
APEX_DROP_KMH = 8.0        # 局部极小两侧都要掉这么多才算一个弯
APEX_WINDOW_M = 150.0      # 判断局部极小的半窗口
APEX_DEDUP_M = 60.0        # 两个弯心至少隔这么远（相邻弯在 60 m 以内会被并掉）
EVENT_GAP_M = 40.0         # 刹车事件合并间隔


@dataclass
class Sample:
    d: float
    v_kmh: float
    a: float
    a_avail: float
    low_drag: bool
    deploy: bool

    @property
    def v(self) -> float:
        return self.v_kmh / 3.6


def load(path: str) -> List[Sample]:
    out: List[Sample] = []
    with open(path, newline="", encoding="utf-8") as f:
        for row in csv.DictReader(f):
            out.append(
                Sample(
                    d=float(row["d_m"]),
                    v_kmh=float(row["v_kmh"]),
                    a=float(row["a_ms2"]),
                    a_avail=float(row["a_avail_ms2"]),
                    low_drag=row["low_drag"].strip() == "1",
                    deploy=row["deploy"].strip() == "1",
                )
            )
    if len(out) < 16:
        raise SystemExit(f"{path}: 样品太少（{len(out)}），不像是剖面文件")
    return out


def lap_length(s: List[Sample]) -> float:
    step = s[1].d - s[0].d
    return (s[-1].d - s[0].d) + step


def lap_time(s: List[Sample]) -> float:
    total = 0.0
    for i, cur in enumerate(s):
        nxt = s[(i + 1) % len(s)]
        ds = (nxt.d - cur.d) if i + 1 < len(s) else (lap_length(s) - cur.d + s[0].d)
        total += ds / max(cur.v, 1.0)
    return total


def brake_regions(s: List[Sample]) -> List[dict]:
    """连续的减速段合并成一个刹车型区域。只保留有意义的（够长、够狠）。"""
    raw: List[dict] = []
    cur: Optional[dict] = None
    for smp in s:
        if smp.a < BRAKE_THRESHOLD:
            if cur is None:
                cur = {"start": smp.d, "end": smp.d, "peak": smp.a}
            else:
                cur["end"] = smp.d
                cur["peak"] = min(cur["peak"], smp.a)
        elif cur is not None:
            raw.append(cur)
            cur = None
    if cur is not None:
        raw.append(cur)

    merged: List[dict] = []
    for ev in raw:
        if merged and ev["start"] - merged[-1]["end"] <= EVENT_GAP_M:
            merged[-1]["end"] = ev["end"]
            merged[-1]["peak"] = min(merged[-1]["peak"], ev["peak"])
        else:
            merged.append(dict(ev))

    out = []
    for ev in merged:
        ev["length"] = ev["end"] - ev["start"]
        if ev["length"] < 15.0:
            continue
        ev["peak_g"] = abs(ev["peak"]) / 9.81
        out.append(ev)
    return out


def apex_list(s: List[Sample], min_drop: float = APEX_DROP_KMH) -> List[dict]:
    n = len(s)
    step = s[1].d - s[0].d
    half = max(1, int(APEX_WINDOW_M / step))
    out = []
    for i, smp in enumerate(s):
        if smp.v_kmh != min(s[(i + k) % n].v_kmh for k in range(-half, half + 1)):
            continue
        left_max = max(s[(i - k) % n].v_kmh for k in range(1, half + 1))
        right_max = max(s[(i + k) % n].v_kmh for k in range(1, half + 1))
        drop = min(left_max, right_max) - smp.v_kmh
        if drop >= min_drop:
            out.append({"d": smp.d, "v": smp.v_kmh, "drop": drop})
    dedup: List[dict] = []
    for a in out:
        if dedup and a["d"] - dedup[-1]["d"] < APEX_DEDUP_M:
            if a["v"] < dedup[-1]["v"]:
                dedup[-1] = a
            continue
        dedup.append(a)
    return dedup


def corners(s: List[Sample]) -> List[dict]:
    """一个弯 = 一个弯心（速度局部极小）+ 它前面够近的那次刹车。

    这样每个刹车只属于一个弯心，不会出现"两次刹车都算在同一个弯上"。
    """
    regs = brake_regions(s)
    out = []
    for ap in apex_list(s):
        prev = [r for r in regs if r["end"] <= ap["d"] + 1e-6]
        ev = prev[-1] if prev else None
        attach = ev is not None and (ap["d"] - ev["end"]) <= 300.0
        out.append(
            {
                "apex_d": ap["d"],
                "apex_v": ap["v"],
                "drop": ap["drop"],
                "brake_start": ev["start"] if attach else None,
                "brake_len": ev["length"] if attach else 0.0,
                "brake_g": ev["peak_g"] if attach else 0.0,
            }
        )
    return out


def shares(s: List[Sample]) -> dict:
    """按**时间**加权：真实遥测的 58.0% 也是时间占比，不能拿距离占比硬比。"""
    brake_t = full_t = total = 0.0
    length = lap_length(s)
    for i, smp in enumerate(s):
        nxt = s[(i + 1) % len(s)]
        ds = (nxt.d - smp.d) if i + 1 < len(s) else (length - smp.d + s[0].d)
        dt = ds / max(smp.v, 1.0)
        total += dt
        if smp.a < BRAKE_THRESHOLD:
            brake_t += dt
        if smp.a_avail > 0.5 and smp.a >= THROTTLE_FRACTION * smp.a_avail:
            full_t += dt
    return {"brake": brake_t / total, "full_throttle": full_t / total, "time": total}


def hairpin_ref() -> tuple:
    """真实圈的发夹：五个重刹弯里最低速的那一个（全圈唯一极值，不会认错）。"""
    return min(REFERENCE, key=lambda r: r[3])


def align(cs: List[dict], _unused=None) -> float:
    """用**全局最慢弯**（发夹）求常数偏移。

    不变量选它，是因为它在两边都是唯一极值：真实圈 65 km/h、本模型 62 km/h，
    都是全圈唯一的最小值，不存在认错的可能。中位数/最近邻匹配都不行 —— 快弯
    密度太高，会把相邻的弯配错，实测会推出偏差 200 m 的假偏移。
    """
    mine = min(cs, key=lambda c: c["apex_v"])["apex_d"]
    return mine - hairpin_ref()[2]


def wrap_delta(x: float, length: float) -> float:
    while x > length / 2:
        x -= length
    while x < -length / 2:
        x += length
    return x


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("trace", help="--lap-sim-trace 写出来的 CSV")
    ap.add_argument("--label", default="", help="报表标题（缺省取文件名）")
    ap.add_argument("--shift", type=float, default=None,
                    help="强制用这个偏移 [m]（我方 d - 真实 d）；缺省自动对齐")
    ap.add_argument("--json", default="", help="把结果落成 JSON")
    args = ap.parse_args()

    s = load(args.trace)
    length = lap_length(s)
    laps = lap_time(s)
    sh = shares(s)
    vmax = max(x.v_kmh for x in s)
    vmin = min(x.v_kmh for x in s)
    cs = corners(s)
    label = args.label or args.trace

    shift = args.shift
    if shift is None:
        shift = align(cs)

    print(f"# {label}")
    print()
    print("| 项 | 本模型 | 真实 2025 杆位 | 差 |")
    print("|---|---|---|---|")
    print(f"| 圈速 | {laps:.3f} s | {REFERENCE_LAP_S:.3f} s | {laps - REFERENCE_LAP_S:+.3f} s |")
    print(f"| 最高速 | {vmax:.1f} km/h | {REFERENCE_VMAX_KMH:.0f} km/h | {vmax - REFERENCE_VMAX_KMH:+.1f} |")
    print(f"| 里程 | {length:.0f} m | 5451 m（官方） | {length - 5451:+.0f} m |")
    print(f"| 全油门占圈（时间） | {sh['full_throttle'] * 100:.1f}% | {REFERENCE_FULL_THROTTLE * 100:.1f}% | "
          f"不可比：QSS 没有部分油门 |")
    print(f"| 刹车占圈（时间） | {sh['brake'] * 100:.1f}% | {REFERENCE_BRAKE * 100:.1f}% | "
          f"参考量（真车是抬油门，我们是全力制动） |")
    print()

    print(f"## 重刹弯对照（我方距离轴整体偏移 {shift:+.0f} m）")
    print()
    print("| 弯 | 我方刹车起点 | 真实刹车起点 | 我方弯心 | 真实弯心 | 我方最低速 | 真实最低速 | 差 | 我方刹车距离 | 真实 |")
    print("|---|---|---|---|---|---|---|---|---|---|")
    rows = []
    for name, r_start, r_apex, r_v, r_len in REFERENCE:
        target = r_apex + shift
        c = min(cs, key=lambda x: abs(x["apex_d"] - target))
        dv = c["apex_v"] - r_v
        rows.append((name, r_v, c, dv))
        bs = "--" if c["brake_start"] is None else f"{c['brake_start']:.0f} m"
        print(f"| {name} | {bs} | {r_start:.0f} m | {c['apex_d']:.0f} m | {r_apex:.0f} m | "
              f"{c['apex_v']:.1f} | {r_v:.0f} | {dv:+.1f} | {c['brake_len']:.0f} m | {r_len:.0f} m |")
    print()

    print(f"## 我方全部弯心（掉速 ≥ {APEX_DROP_KMH:.0f} km/h，共 {len(cs)} 个）")
    print()
    print("| # | 弯心 | 最低速 | 掉速 | 刹车起点 | 刹车距离 | 峰值减速 | 真实轴弯心 |")
    print("|---|---|---|---|---|---|---|---|")
    for i, c in enumerate(cs, 1):
        has = c["brake_start"] is not None
        bs = f"{c['brake_start']:.0f} m" if has else "收油"
        bg = f"{c['brake_g']:.2f} g" if has else "--"
        print(f"| {i} | {c['apex_d']:.0f} m | {c['apex_v']:.1f} km/h | {c['drop']:.1f} | {bs} | "
              f"{c['brake_len']:.0f} m | {bg} | {(c['apex_d'] - shift) % length:.0f} m |")
    print()

    if args.json:
        payload = {
            "label": label,
            "lap_s": laps,
            "length_m": length,
            "vmax_kmh": vmax,
            "vmin_kmh": vmin,
            "full_throttle_share": sh["full_throttle"],
            "brake_share": sh["brake"],
            "axis_shift_m": shift,
            "corners": cs,
            "reference": [
                {"name": n, "ref_v": rv, "apex_v": c["apex_v"], "delta": dv,
                 "apex_d": c["apex_d"], "brake_len": c["brake_len"]}
                for (n, rv, c, dv) in rows
            ],
        }
        with open(args.json, "w", encoding="utf-8") as f:
            json.dump(payload, f, ensure_ascii=False, indent=2)
        print(f"（JSON 已写入 {args.json}）")

    return 0


if __name__ == "__main__":
    sys.exit(main())
