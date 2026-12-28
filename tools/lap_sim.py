#!/usr/bin/env python3
"""Quasi-steady-state lap simulator for the SIC map (independent cross-check).

为什么要有第二套实现：引擎里的 `--lap-sim` 会和物理实现共用同一批参数与同一条
路径，那叫自证。这个脚本只吃**作者源**（centerline.csv / zones.csv），按教科书
QSS 方法（弯心极限 → 反向制动 → 正向加速）算单圈，用来独立回答
"当前这套质量/抓地/气动/功率数字在这个几何上应该跑多少"。

    python tools/lap_sim.py --map shanghai_intl --car 2025
    python tools/lap_sim.py --map shanghai_intl --car 2026
    python tools/lap_sim.py --car 2025 --sweep      # 参数 ±10% 敏感性表

模型（每个机制都在下面显式出现，没有藏在函数体里的常数）：

  Fz   = m*g + 0.5*rho*ClA*v^2                     总垂直载荷（含下压力）
  mu   = mu0*(Fz_w/Fz0)^-load_n                    Fz_w = Fz/4 单轮，Fz0 = 2000 N
  弯   v^2 = mu*(Fz)/(m*kappa)                     横向极限
  制动 a = min(brake_g*G, mu_lon*Fz/m)             制动受抓地限制，不是恒定 5 g
  加速 a = min(mu_lon*Fz/m, (P/v - F_drag - F_rr)/m)  牵引受抓地限制
  F_rr = crr*m*g

口径：同一条中线、同一个驾驶员假设（走中线、每点都用满抓地）、**不做最优走线**。
所以它既不是上界也不是下界，而是一个"中线口径"的参考圈：比真实杆位慢的那 0.3–0.4 s
就是走线的价值（上赛约 0.4 s）。参数标定、每个数的依据、以及**模型缺的机制**都写在
docs/lap-sim-calibration.md，改动参数前先读那一份的 §5（缺什么机制）与 §6（曲率的
弦长是最大的未核项，圈速对它有 1.9–2.1 s / 4 m 的敏感度）。
"""
import argparse
import math
import os
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RHO = 1.225          # ISO 标准大气 15 °C
G = 9.81
STEP = 2.0           # 沿弧长重采样步长 (m)；曲率弦长 = 2*STEP*round(HALF_M/STEP)
HALF_M = 6.0         # 曲率差分半窗 (m) -> 12 m 弦长。⚠ 圈速对它敏感 ~2 s / 4 m，
                     # 见 docs/lap-sim-calibration.md §6，不要拿它当调参旋钮。
X_R_MIN = 400.0      # 主动空力 X 模式：曲率半径大于该值的路段视为直道

CARS = {
    # 2025：800 kg（含车手）、1.6L V6 + MGU-K 129 kW、DRS。参数依据见
    # docs/lap-sim-calibration.md §2（每个数的单位/前值/依据）。
    "2025": dict(
        mass=800.0, power_w=715_000.0,
        cla_z=6.60, cda_z=2.00, cla_x=0.85, cda_x=0.78,
        mu0=1.50, load_n=0.30, fz0_n=2000.0, mu_lon=0.85,
        crr=0.012, brake_g=5.5, aero_mode="drs",
        window=(89.5, 92.5), pole=90.641,
    ),
    # 2026：768 kg、轴距 3400、内燃 ~400 kW + MGU-K 350 kW、主动空力 Z/X、电量 8.5 MJ/圈。
    "2026": dict(
        mass=768.0, power_w=680_000.0,
        cla_z=4.62, cda_z=2.05, cla_x=0.60, cda_x=0.449,
        mu0=1.50, load_n=0.30, fz0_n=2000.0, mu_lon=0.85,
        crr=0.012, brake_g=5.5, aero_mode="active",
        window=(91.0, 94.0), pole=92.064,
    ),
}

SWEEP_KEYS = ("mass", "power_w", "cla_z", "cda_z", "cla_x", "cda_x",
              "mu0", "load_n", "mu_lon", "crr", "brake_g")


# --------------------------------------------------------------------------- 源
def load_map(name):
    d = os.path.join(REPO, "assets", "maps", name)
    pts = []
    for line in open(os.path.join(d, "centerline.csv"), encoding="utf-8"):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        f = [p.strip() for p in line.split(",")]
        if f[3] != "main":
            continue
        pts.append((float(f[0]), float(f[1]), float(f[2])))
    return pts


def load_zones(name):
    """zones.csv -> (drs 区段[(d0,d1)], 分段边界[frac])，只读作者源。"""
    d = os.path.join(REPO, "assets", "maps", name, "zones.csv")
    drs, secs = [], []
    for line in open(d, encoding="utf-8"):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        f = [p.strip() for p in line.split(",")]
        if f[0] == "drs":
            drs.append((float(f[1]), float(f[2])))
        elif f[0] == "sector":
            secs.append((float(f[1]), float(f[2])))
    return drs, secs


def resample(pts, step):
    n = len(pts)
    seg = [math.dist(pts[i][:2], pts[(i + 1) % n][:2]) for i in range(n)]
    total = sum(seg)
    out, target, i, acc = [], 0.0, 0, 0.0
    while target < total:
        while acc + seg[i] < target:
            acc += seg[i]
            i += 1
            if i >= n:
                i, acc = 0, acc - total
        t = (target - acc) / seg[i]
        a, b = pts[i], pts[(i + 1) % n]
        out.append((a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t,
                    a[2] + (b[2] - a[2]) * t))
        target += step
    return out


def curvature(dense, half_m, step):
    n = len(dense)
    half = max(1, int(round(half_m / step)))
    k = []
    for i in range(n):
        a = dense[(i - half) % n]
        b = dense[(i + half) % n]
        c = dense[i]
        h1 = math.atan2(b[1] - c[1], b[0] - c[0])
        h0 = math.atan2(c[1] - a[1], c[0] - a[0])
        d = h1 - h0
        while d > math.pi:
            d -= 2 * math.pi
        while d < -math.pi:
            d += 2 * math.pi
        k.append(d / (2 * half * step))
    return k


def geometry(map_name):
    dense = resample(load_map(map_name), STEP)
    n = len(dense)
    total = n * STEP
    drs_frac, sec_frac = load_zones(map_name)
    return dict(k=curvature(dense, HALF_M, STEP), n=n, step=STEP, total=total,
                drs=[(a * total, b * total) for a, b in drs_frac],
                sectors=[(a * total, b * total) for a, b in sec_frac])


# ---------------------------------------------------------------------- 物理
def simulate(car, geom, drs=True):
    k, n, step = geom["k"], geom["n"], geom["step"]
    m = car["mass"]
    w = m * G
    fz0 = car["fz0_n"]                  # mu0 定义在**单轮**载荷 2000 N 上
    mu0, nn, mu_lon = car["mu0"], car["load_n"], car["mu_lon"]
    brake_g, crr, power = car["brake_g"], car["crr"], car["power_w"]
    cla_z, cda_z = car["cla_z"], car["cda_z"]
    active = car["aero_mode"] == "active"

    def tyre_mu(fz_wheel, lateral=False):
        mu = mu0 * (max(fz_wheel, 1.0) / fz0) ** (-nn)
        return mu if lateral else mu * mu_lon

    # X 模式（DRS / 主动空力低阻位）启用点
    low_drag = [False] * n
    if drs:
        for i in range(n):
            d = i * step
            if any(a <= d <= b for a, b in geom["drs"]):
                low_drag[i] = True
            elif active and abs(k[i]) < 1.0 / X_R_MIN:
                low_drag[i] = True

    def aero(v, i):
        cla = cla_z * (car["cla_x"] if low_drag[i] else 1.0)
        cda = cda_z * (car["cda_x"] if low_drag[i] else 1.0)
        return cla * 0.5 * RHO * v * v, cda * 0.5 * RHO * v * v

    def grip(kappa, v, i):
        """v 使 mu(Fz/4)*(m*g + 0.5*rho*ClA*v^2) = m*v^2*kappa（不动点迭代）。"""
        if kappa < 1e-7:
            return 1e9
        cla = cla_z * (car["cla_x"] if low_drag[i] else 1.0)
        for _ in range(80):
            fz = w + cla * 0.5 * RHO * v * v
            v_new = math.sqrt(tyre_mu(fz / 4.0, True) * fz / (m * kappa))
            if abs(v_new - v) < 1e-6:
                return v_new
            v = 0.5 * (v + v_new)
        return v

    # 1) 弯心极限（预计算，后面只做 min，避免内层反复迭代）
    cap = [grip(abs(k[i]), 60.0, i) for i in range(n)]
    vmax = list(cap)

    # 2) 反向：制动受抓地限制（低抓地时自动低于 brake_g）
    for i in range(n - 1, -1, -1):
        j = (i + 1) % n
        v = vmax[j]
        cla = cla_z * (car["cla_x"] if low_drag[i] else 1.0)
        fz = w + cla * 0.5 * RHO * v * v
        a = min(brake_g * G, tyre_mu(fz / 4.0) * fz / m)
        vmax[i] = min(vmax[i], math.sqrt(v * v + 2 * a * step))

    # 3) 正向：受牵引（抓地）与功率限制，环状迭代到收敛
    for _ in range(400):
        worst = 0.0
        for i in range(n):
            j = (i + 1) % n
            v = vmax[i]
            cla, cda = aero(v, i)
            fz = w + cla
            a_pow = (power / max(v, 1.0) - cda - crr * w) / m
            a = max(0.2, min(tyre_mu(fz / 4.0) * fz / m, a_pow))
            allowed = min(math.sqrt(v * v + 2 * a * step), cap[j])
            if allowed < vmax[j] - 1e-9:
                worst = max(worst, vmax[j] - allowed)
                vmax[j] = allowed
        if worst < 1e-7:
            break

    times = [step / max(v, 3.0) for v in vmax]
    lap = sum(times)
    sectors = []
    bounds = [0] + [int(a / step) for a, _ in geom["sectors"][1:]] + [n]
    for i in range(len(bounds) - 1):
        sectors.append(sum(times[bounds[i]:bounds[i + 1]]))
    top_i = max(range(n), key=lambda i: vmax[i])
    slow_i = min(range(n), key=lambda i: vmax[i])
    return dict(lap=lap, sectors=sectors, vmax=vmax, vmax_cap=cap,
                top=vmax[top_i] * 3.6, top_at=top_i * step,
                slow=vmax[slow_i] * 3.6, slow_at=slow_i * step,
                slow_r=1.0 / max(abs(k[slow_i]), 1e-9), total=geom["total"])


def fmt_time(t):
    return "%d:%06.3f" % (int(t // 60), t % 60)


def corners(res, geom):
    """把速度剖面的局部极小合并成"弯"，返回 [(d, v_km/h, R)]。"""
    v, k, n, step = res["vmax"], geom["k"], geom["n"], geom["step"]
    out = []
    for i in range(n):
        if abs(k[i]) < 1e-4:
            continue
        if v[i] <= min(v[(i + d) % n] for d in range(-8, 9)) + 1e-9:
            out.append((i * step, v[i] * 3.6, 1.0 / abs(k[i])))
    merged = []
    for d, spd, r in out:
        if merged and d - merged[-1][0] < 40:
            if spd < merged[-1][1]:
                merged[-1] = (d, spd, r)
        else:
            merged.append((d, spd, r))
    return merged


# ------------------------------------------------------------------------ CLI
def run(map_name, car_key, drs=True, verbose=True):
    car = CARS[car_key]
    geom = geometry(map_name)
    res = simulate(car, geom, drs)
    if verbose:
        lo, hi = car["window"]
        ok = "PASS" if lo <= res["lap"] <= hi else "FAIL"
        print("[lap-sim:%s] map=%s  length=%.1f m  best=%s"
              % (car_key, map_name, res["total"], fmt_time(res["lap"])))
        print("            sectors  %.3f  %.3f  %.3f"
              % (res["sectors"][0], res["sectors"][1], res["sectors"][2]))
        print("            slowest point d=%.0f m  v=%.1f km/h  R=%.1f m"
              % (res["slow_at"], res["slow"], res["slow_r"]))
        print("            top speed %.1f km/h @ d=%.0f m" % (res["top"], res["top_at"]))
        print("            window [%s, %s]  pole %s  %s"
              % (fmt_time(lo), fmt_time(hi), fmt_time(car["pole"]), ok))
    return res


def sweep(map_name, car_key, drs=True):
    car = CARS[car_key]
    geom = geometry(map_name)
    base = simulate(car, geom, drs)["lap"]
    print("[sweep:%s] baseline %s" % (car_key, fmt_time(base)))
    print("  %-9s %-10s %8s %8s" % ("param", "value", "-10% (s)", "+10% (s)"))
    for key in SWEEP_KEYS:
        row = []
        for scale in (0.9, 1.1):
            var = dict(car)
            var[key] = car[key] * scale
            row.append(simulate(var, geom, drs)["lap"] - base)
        print("  %-9s %-10.4g %+8.3f %+8.3f" % (key, car[key], row[0], row[1]))
    return base


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--map", default="shanghai_intl")
    ap.add_argument("--car", default="2025", choices=sorted(CARS))
    ap.add_argument("--no-drs", action="store_true",
                    help="关掉低阻位（DRS / 主动空力 X 模式）")
    ap.add_argument("--sweep", action="store_true", help="参数 ±10%% 敏感性表")
    args = ap.parse_args()
    if args.sweep:
        sweep(args.map, args.car, not args.no_drs)
    else:
        run(args.map, args.car, not args.no_drs)
    return 0


if __name__ == "__main__":
    sys.exit(main())
