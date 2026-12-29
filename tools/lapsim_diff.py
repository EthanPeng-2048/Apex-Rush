#!/usr/bin/env python3
"""比较引擎 `--lap-sim-trace` 与 `tools/lap_sim.py --trace` 的逐点剖面。

两条剖面沿弧长的相位不同（引擎从计时线开始写，脚本从 u=0 开始），所以这里先按
`lap_line_m` 对齐，再逐点比 v。

    apex-rush --lap-sim --map shanghai_intl --car 2025 --lap-sim-trace .verify/eng.csv
    python tools/lap_sim.py --map shanghai_intl --car 2025 --trace .verify/py.csv
    python tools/lapsim_diff.py .verify/eng_2025.csv .verify/py.csv --lap-line 5133.63
"""
import argparse
import math
import os
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def load(path):
    out = []
    for i, line in enumerate(open(path, encoding="utf-8")):
        s = line.strip()
        if not s or s.startswith("#") or s.lower().startswith("d_m"):
            continue
        f = [p.strip() for p in s.split(",")]
        out.append((float(f[0]), float(f[1])))
    return out


def lap_line(map_name):
    d = os.path.join(REPO, "assets", "maps", map_name, "centerline.csv")
    for line in open(d, encoding="utf-8"):
        s = line.strip().lstrip("\ufeff")
        if not s or s.startswith("#"):
            continue
        f = [p.strip() for p in s.split(",")]
        return float(f[6]) if len(f) >= 7 and f[6] else 0.0
    return 0.0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("engine")
    ap.add_argument("script")
    ap.add_argument("--map", default="shanghai_intl")
    ap.add_argument("--lap-line", type=float, default=None)
    ap.add_argument("--step", type=float, default=2.0)
    ap.add_argument("--top", type=int, default=8)
    ap.add_argument("--auto-align", action="store_true",
                    help="按最小 RMS 自动对齐相位（诊断用，不改变物理）")
    args = ap.parse_args()

    line = args.lap_line if args.lap_line is not None else lap_line(args.map)
    eng = load(args.engine)
    py = load(args.script)
    if len(eng) < 16 or len(py) < 16:
        print("too few samples: engine %d, script %d" % (len(eng), len(py)))
        return 1
    total_e = sum(math.dist(eng[i], eng[i + 1]) for i in range(len(eng) - 1)) * 0 + \
        len(eng) * args.step
    total_p = len(py) * args.step
    total = max(total_e, total_p)

    # 引擎的 d_m 起点是计时线；脚本的起点是 u=0。把脚本的样品映射到引擎的弧长轴。
    py_v = [v for _, v in py]
    n = len(py_v)
    base = int(round(line / args.step))
    best = None
    for off in range(n):
        s = 0.0
        for k in range(0, len(eng), 7):          # 抽样对齐，够稳且快
            dv = eng[k][1] - py_v[(base + off + k) % n]
            s += dv * dv
        if best is None or s < best[0]:
            best = (s, off)
    if args.auto_align:
        base += best[1]
    rows = []
    for d, v in eng:
        idx = int(round((d + (base - int(round(line / args.step))) * args.step + line) /
                        args.step)) % n
        rows.append((d, v, py_v[idx], v - py_v[idx]))
    diffs = sorted(rows, key=lambda r: -abs(r[3]))
    mean = sum(r[3] for r in rows) / len(rows)
    rms = math.sqrt(sum(r[3] * r[3] for r in rows) / len(rows))
    print("[diff] samples engine %d / script %d   lap_line %.1f m   best offset %d samples "
          "(%.1f m, auto-align %s)" % (len(eng), len(py), line, best[1], best[1] * args.step,
                                       "ON" if args.auto_align else "off"))
    print("[diff] Δv: mean %+.3f  rms %.3f  max |Δv| %.3f km/h" %
          (mean, rms, abs(diffs[0][3])))
    print("  %8s %9s %9s %8s" % ("d_m", "engine", "script", "Δ"))
    for r in diffs[:args.top]:
        print("  %8.0f %9.1f %9.1f %+8.2f" % r)
    # 分桶看差异集中在哪（每 500 m 一段）
    buckets = {}
    for d, _, _, dv in rows:
        k = int(d // 500) * 500
        buckets.setdefault(k, []).append(dv)
    print("[diff] 每 500 m 的 max|Δv|:")
    for k in sorted(buckets):
        print("     %4d–%4d m  max|Δv| %6.2f  mean %+6.2f (%d 点)" %
              (k, k + 500, max(abs(x) for x in buckets[k]),
               sum(buckets[k]) / len(buckets[k]), len(buckets[k])))
    return 0


if __name__ == "__main__":
    sys.exit(main())
