#!/usr/bin/env python3
"""准静态（QSS）圈速标尺的第二份实现（独立交叉核对）。

    python tools/lap_sim.py --map shanghai_intl --car 2025
    python tools/lap_sim.py --map shanghai_intl --car 2026
    python tools/lap_sim.py --car 2025 --sweep      # 参数 ±10% 敏感性表

## 它独立在哪，不独立在哪

独立：语言（Python）、代码、以及**几何管线**——它直接读作者源
`assets/maps/<map>/centerline.csv` + `zones.csv`，引擎读的是 mapconv 烧出来的
`.rushmap` 经 `Track::PositionAt`。两条管线若有一条坏了（重采样、插值、闭包接缝、
曲率差分），圈速/尾速会分开。

不独立：**物理模型是同一条**。这不是遗憾，是设计要求——模型写在
`assets/cars/README.md` 的"进模型的位置"列与 `docs/lap-sim-model.md` §3，两份实现
逐项同名同式。早先这个脚本自带一套"教科书简化版"物理（无摩擦椭圆、无 ERS 电量账、
自带一份车参数），结果是它跑的是**另一台车**：2026 极速 369 km/h（真车约 330），
而 2025 在杆位圈开了 DRS（`assets/cars/2025.csv` 明写 `aero_drs,0`：杆位无前车）。
两份实现"各自 PASS"恰好因为它们错得不一样——这就是 AP-01。

## 数据（两处，都不是这个文件里的常量）

    assets/cars/<season>.csv                 车的唯一源（字段表见 assets/cars/README.md）
    assets/maps/<map>/lap_reference.csv      杆位与窗口（门禁阈值，引擎也读这一份）

车字段缺一个、多一个、写错名字 → 直接退出，不许静默回退默认值（AP-10）。
数字改动只改 CSV；改完两边一起跑，互相对照。

## 模型（每个机制都在下面显式出现，没有藏在函数体里的常数）

  N    = m*g + q*ClA                               总垂直载荷（含下压力）
  mu   = muPeak*(Fz_w/fzRef)^-loadExp              Fz_w = N/4 单轮
  弯   m*v^2*kappa = mu(N)*N                        侧向极限（二分求解）
  推力 = min(P/v, mu*muLonRatio*N*driveShare, sqrt(Fmax^2-Flat^2))   摩擦椭圆
  阻力 = q*CdA + crr*m*g
  制动 = min(brakeG*G, mu*muLonRatio*N, 椭圆剩余) + 阻力
  ERS  : 回收 = sum(min(regenP, F*v)*dt)；预算 = ersContinuous ? ES : min(ES, 回收)
         部署点位按速度升序买（同一焦耳在低速端换来的 Δv 更大）
  低阻位: aero_active 按 R > aero_straight_radius_m；aero_drs 按 zones.csv 的 DRS 区；
         主动空力再按 aero_actuator_ms 的最小驻留长度过滤

口径：同一条中线、同一个驾驶员假设（走中线、每点都用满抓地）、**不做最优走线**。
所以它既不是上界也不是下界，而是"中线口径"的参考圈。
"""
import argparse
import math
import os
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RHO = 1.225          # ISO 标准大气 15 °C
G = 9.81
STEP = 2.0           # 弧长采样步长 [m]，与引擎 SimulateLap 的 step 实参一致
CHORD_M = 6.0        # 曲率差分半窗 [m]，与引擎 --lap-sim-chord 默认值一致
SPEED_CAP = 120.0    # m/s，坏数据护栏，不是物理假设（引擎 kSpeedCapMS）

# --------------------------------------------------------------------------- 数据
# 车字段 → 类型。与 assets/cars/README.md 的字段表一一对应。这个表是**完整清单**：
# 少一个就报错，多一个（拼错）也报错。
def _flag(s):
    return s in ("1", "true", "yes")


CAR_SCHEMA = {
    "label": str,
    "mass_kg": float,
    "wheelbase_mm": float,
    "width_mm": float,
    "tyre_mu_peak": float,
    "tyre_fz_ref_n": float,
    "tyre_load_exp": float,
    "tyre_mu_lon_ratio": float,
    "aero_cla_corner": float,
    "aero_cda_corner": float,
    "aero_cla_straight_ratio": float,
    "aero_cda_straight_ratio": float,
    "aero_active": _flag,
    "aero_drs": _flag,
    "aero_actuator_ms": float,
    "aero_straight_radius_m": float,
    "power_ice_kw": float,
    "power_ers_deploy_kw": float,
    "power_ers_regen_kw": float,
    "ers_energy_mj": float,
    "ers_recover_mj": float,
    "ers_continuous": _flag,
    "drive_share": float,
    "brake_decel_cap_g": float,
    "rolling_resistance": float,
}


def _rows(path):
    for line in open(path, encoding="utf-8"):
        s = line.strip().lstrip("\ufeff")
        if not s or s.startswith("#"):
            continue
        f = [p.strip() for p in s.split(",")]
        if len(f) < 2:
            raise SystemExit("%s: needs at least 'key,value'" % path)
        yield f


def load_car(season):
    path = os.path.join(REPO, "assets", "cars", season + ".csv")
    if not os.path.exists(path):
        raise SystemExit("no car spec: %s" % path)
    raw = {}
    for f in _rows(path):
        if f[0] in raw:
            raise SystemExit("%s: field '%s' appears twice" % (path, f[0]))
        raw[f[0]] = f[1]
    unknown = sorted(set(raw) - set(CAR_SCHEMA))
    if unknown:
        raise SystemExit("%s: unknown field(s): %s" % (path, ", ".join(unknown)))
    missing = sorted(set(CAR_SCHEMA) - set(raw))
    if missing:
        raise SystemExit("%s: missing field(s): %s" % (path, ", ".join(missing)))
    car = {k: conv(raw[k]) for k, conv in CAR_SCHEMA.items()}
    if not car["mass_kg"] > 1.0 or not car["aero_cda_corner"] > 0.0:
        raise SystemExit("%s: mass/drag out of range" % path)
    return car


def load_reference(map_name):
    """lap_reference.csv -> {season: (lo, hi, pole)}。缺文件就是没有标尺，直接报错。"""
    path = os.path.join(REPO, "assets", "maps", map_name, "lap_reference.csv")
    if not os.path.exists(path):
        raise SystemExit("no lap reference: %s" % path)
    out = {}
    for f in _rows(path):
        if len(f) < 4:
            raise SystemExit("%s: needs 'season,window_lo_s,window_hi_s,pole_s'" % path)
        lo, hi, pole = float(f[1]), float(f[2]), float(f[3])
        if not (1.0 < lo < hi and pole > 1.0):
            raise SystemExit("%s: bad window for season %s (need 1 < lo < hi)" % (path, f[0]))
        if f[0] in out:
            raise SystemExit("%s: season '%s' appears twice" % (path, f[0]))
        out[f[0]] = (lo, hi, pole)
    if not out:
        raise SystemExit("%s: no rows" % path)
    return out


def load_map(name):
    d = os.path.join(REPO, "assets", "maps", name)
    pts = []
    for f in _rows(os.path.join(d, "centerline.csv")):
        if f[3] != "main":
            continue
        pts.append((float(f[0]), float(f[1]), float(f[2])))
    return pts


def load_zones(name):
    """zones.csv -> (drs 区段[(d0,d1)], 分段边界[frac])，只读作者源。"""
    d = os.path.join(REPO, "assets", "maps", name, "zones.csv")
    drs, secs = [], []
    for f in _rows(d):
        if f[0] == "drs":
            drs.append((float(f[1]), float(f[2])))
        elif f[0] == "sector":
            secs.append((float(f[1]), float(f[2])))
    return drs, secs


# ---------------------------------------------------------------------- 几何
# 与 Track::Resample / Track::PositionAt 同一条几何管线（rush-engine/src/track/
# track_model.cpp）：作者折点 → 每段 24 细分的**弦长限定三次 Hermite** → 累计弧长
# → 按弧长线性插值取样。不自己换平滑器：换一个插值就换了一条赛道，两份实现的差
# 会变成插值误差而不是物理误差（改前就是这么错的：直接线性插值 10 m 折线，S1/S2
# 各差 0.2–0.3 s，尾速却对得上——这种差最难查）。
K_PER_SEGMENT = 24


def _sub(a, b):
    return (a[0] - b[0], a[1] - b[1], a[2] - b[2])


def _len(v):
    return math.sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2])


def _unit(v):
    l = _len(v)
    return (v[0] / l, v[1] / l, v[2] / l) if l > 1e-9 else (0.0, 0.0, 0.0)


def _hermite(p0, p1, p2, p3, u):
    """Cubic Hermite，切向取邻弦**方向**缩放到本弦长：折点间距突变（长直道挨着
    短弯）时不会像有限差分 Catmull-Rom 那样甩出钩子。"""
    chord = max(_len(_sub(p2, p1)), 1e-4)
    d0 = _sub(p2, p0)
    d1 = _sub(p3, p1)
    m1 = tuple(c * chord for c in _unit(d0))
    m2 = tuple(c * chord for c in _unit(d1))
    u2 = u * u
    u3 = u2 * u
    a = 2 * u3 - 3 * u2 + 1
    b = u3 - 2 * u2 + u
    c = -2 * u3 + 3 * u2
    d = u3 - u2
    return tuple(p1[i] * a + m1[i] * b + p2[i] * c + m2[i] * d for i in range(3))


def _dense_spline(knots):
    """闭环走廊的稠密样条 + 累计弧长。"""
    n = len(knots)

    def knot(k):
        return knots[k % n]

    dense = []
    for s in range(n):
        for k in range(K_PER_SEGMENT):
            dense.append(_hermite(knot(s - 1), knot(s), knot(s + 1), knot(s + 2),
                                  float(k) / K_PER_SEGMENT))
    dense.append(knot(n))          # 闭环：knot(n) == knot(0)，收尾接回原点
    cum = [0.0] * len(dense)
    for k in range(1, len(dense)):
        cum[k] = cum[k - 1] + _len(_sub(dense[k], dense[k - 1]))
    return dense, cum


def _sample_at(dense, cum, d):
    """按弧长在稠密折线上线性插值（Track::PositionAt 也是线性插值）。"""
    lo, hi = 0, len(cum) - 1
    while lo < hi:
        mid = (lo + hi) // 2
        if cum[mid] < d:
            lo = mid + 1
        else:
            hi = mid
    idx = max(1, lo)
    seg = cum[idx] - cum[idx - 1]
    t = (d - cum[idx - 1]) / seg if seg > 1e-6 else 0.0
    a, b = dense[idx - 1], dense[idx]
    return (a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t)


def curvature(pts, half_m, step):
    n = len(pts)
    half = max(1, int(round(half_m / step)))
    k = []
    for i in range(n):
        a = pts[(i - half) % n]
        b = pts[(i + half) % n]
        c = pts[i]
        h1 = math.atan2(b[1] - c[1], b[0] - c[0])
        h0 = math.atan2(c[1] - a[1], c[0] - a[0])
        d = h1 - h0
        while d > math.pi:
            d -= 2 * math.pi
        while d < -math.pi:
            d += 2 * math.pi
        k.append(abs(d) / (2 * half * step))
    return k


def geometry(map_name, chord_m=CHORD_M):
    dense, cum = _dense_spline(load_map(map_name))
    length = cum[-1]
    n = int(length // STEP)
    pts = [_sample_at(dense, cum, i * STEP) for i in range(n)]
    drs_frac, sec_frac = load_zones(map_name)
    return dict(k=curvature(pts, chord_m, STEP), n=n, step=STEP, total=length,
                drs=[(a * length, b * length) for a, b in drs_frac],
                sectors=sec_frac)


# ---------------------------------------------------------------------- 物理
def mu_at(car, total_normal):
    """μ(Fz) 用**单轮**载荷；整车能力 = μ * N（四轮合成一个等效力）。"""
    fz_wheel = max(total_normal * 0.25, 1.0)
    return car["tyre_mu_peak"] * (fz_wheel / car["tyre_fz_ref_n"]) ** (-car["tyre_load_exp"])


def aero_at(car, low):
    if not low:
        return car["aero_cla_corner"], car["aero_cda_corner"]
    return (car["aero_cla_corner"] * car["aero_cla_straight_ratio"],
            car["aero_cda_corner"] * car["aero_cda_straight_ratio"])


def corner_limit(car, kappa, aero):
    """m*v^2*kappa = mu(N)*N 的根。左边随 v 增、右边也增（下压力），所以可能无解，
    此时返回护栏值。excess(v) 在 kappa 足够大时单调增 → 二分。"""
    if not kappa > 1e-7:
        return SPEED_CAP
    cla, _ = aero
    m = car["mass_kg"]
    w = m * G

    def excess(v):
        q = 0.5 * RHO * v * v
        n = w + q * cla
        return m * v * v * kappa - mu_at(car, n) * n

    if excess(SPEED_CAP) <= 0.0:
        return SPEED_CAP
    lo, hi = 1.0, SPEED_CAP
    for _ in range(60):
        mid = 0.5 * (lo + hi)
        if excess(mid) <= 0.0:
            lo = mid
        else:
            hi = mid
    return 0.5 * (lo + hi)


def forward_ax(car, v, kappa, aero, boost):
    """可用纵向加速度与推力：推力取 功率/驱动轴抓地/摩擦椭圆 三者最小值，再减阻力。"""
    cla, cda = aero
    m = car["mass_kg"]
    power_w = (car["power_ice_kw"] + (car["power_ers_deploy_kw"] if boost else 0.0)) * 1000.0
    q = 0.5 * RHO * v * v
    normal = m * G + q * cla
    mu = mu_at(car, normal)
    f_max = mu * normal
    f_lat = m * v * v * kappa
    ellipse = math.sqrt(f_max * f_max - f_lat * f_lat) if f_lat < f_max else 0.0
    traction = mu * car["tyre_mu_lon_ratio"] * normal * car["drive_share"]
    thrust = min(power_w / max(v, 1.0), traction, ellipse)
    drag = q * cda + car["rolling_resistance"] * m * G
    return (thrust - drag) / m, thrust


def build_low_drag(car, k, speed, drs_zones, step):
    """低阻位掩码：主动空力按半径阈值，DRS 按地图里的 DRS 区；主动空力还要过
    aero_actuator_ms 的最小驻留长度（"在直道上来回翻模式"不是物理）。"""
    n = len(k)
    mask = [False] * n
    if not car["aero_active"] and not car["aero_drs"]:
        return mask
    for i in range(n):
        d = i * step
        if car["aero_active"]:
            radius = 1.0 / k[i] if k[i] > 1e-6 else 1e6
            mask[i] = radius > car["aero_straight_radius_m"]
        elif any(a <= d <= b for a, b in drs_zones):
            mask[i] = True
    if not car["aero_active"] or car["aero_actuator_ms"] <= 0.0:
        return mask
    dwell = car["aero_actuator_ms"] * 0.001
    out = [False] * n
    i = 0
    while i < n:
        value = mask[i]
        j = i
        while j < n and mask[j] == value:
            j += 1
        span = (j - i) * step
        v_ref = max(speed[i:j]) if j > i else 0.0
        if (not value) or span >= dwell * max(v_ref, 10.0):
            for q in range(i, j):
                out[q] = value
        i = j
    return out


def simulate(car, geom, low_drag_enabled=True):
    k, step, n = geom["k"], geom["step"], geom["n"]
    m = car["mass_kg"]
    ers_w = car["power_ers_deploy_kw"] * 1000.0
    brake_cap_n = car["brake_decel_cap_g"] * G * m
    budget_j = car["ers_energy_mj"] * 1e6
    drs_zones = geom["drs"] if low_drag_enabled else []

    speed = [SPEED_CAP] * n
    low_drag = []                      # 第 1 轮未知 -> 全 Z 模式
    deploy = [True] * n                # 第 1 轮按"电够用"算
    for _round in range(5):
        cap = [0.0] * n
        for i in range(n):
            low = bool(low_drag) and low_drag[i]
            cap[i] = corner_limit(car, k[i], aero_at(car, low))
            speed[i] = cap[i]

        # 前向：牵引
        for _ in range(30):
            worst = 0.0
            for i in range(n):
                j = (i + 1) % n
                low = bool(low_drag) and low_drag[i]
                v = speed[i]
                a, _ = forward_ax(car, v, k[i], aero_at(car, low), deploy[i])
                allow = min(math.sqrt(max(0.0, v * v + 2 * a * step)), cap[j])
                if allow < speed[j] - 1e-9:
                    worst = max(worst, speed[j] - allow)
                    speed[j] = allow
            if worst < 1e-7:
                break

        # 后向：制动受 系统上限 / 纵向抓地 / 摩擦椭圆 三者约束，另加气动阻力
        for _ in range(40):
            worst = 0.0
            for i in range(n - 1, -1, -1):
                j = (i + 1) % n
                low = bool(low_drag) and low_drag[j]
                cla, cda = aero_at(car, low)
                v = speed[j]
                q = 0.5 * RHO * v * v
                normal = m * G + q * cla
                mu = mu_at(car, normal)
                f_max = mu * normal
                f_lat = m * v * v * k[j]
                ellipse = math.sqrt(f_max * f_max - f_lat * f_lat) if f_lat < f_max else 0.0
                grip = mu * car["tyre_mu_lon_ratio"] * normal
                brake_n = min(brake_cap_n, grip, ellipse)
                drag = q * cda + car["rolling_resistance"] * m * G
                a = (brake_n + drag) / m
                allow = min(math.sqrt(max(0.0, v * v + 2 * a * step)), speed[i])
                if allow < speed[i] - 1e-9:
                    worst = max(worst, speed[i] - allow)
                    speed[i] = allow
            if worst < 1e-7:
                break

        nxt = build_low_drag(car, k, speed, drs_zones, step)
        drag_stable = (nxt == low_drag)
        low_drag = nxt

        # ERS 能量账
        recovered = 0.0
        for i in range(n):
            j = (i + 1) % n
            v0, v1 = speed[i], speed[j]
            accel = (v1 * v1 - v0 * v0) / (2 * step)
            if accel >= 0.0:
                continue
            p_regen = min(car["power_ers_regen_kw"] * 1000.0, m * (-accel) * v0)
            recovered += p_regen * (step / max(v0, 1.0))
            if recovered >= car["ers_recover_mj"] * 1e6:
                recovered = car["ers_recover_mj"] * 1e6
                break
        budget_j = (car["ers_energy_mj"] * 1e6 if car["ers_continuous"]
                    else min(car["ers_energy_mj"] * 1e6, recovered))

        if car["ers_continuous"]:
            next_deploy = [True] * n
        else:
            # 候选 = 功率受限（P/v 就是推力瓶颈）的样品；按 v 升序买到预算用尽。
            slots = []
            power_w = (car["power_ice_kw"] + car["power_ers_deploy_kw"]) * 1000.0
            for i in range(n):
                v = speed[i]
                if v < 1.0:
                    continue
                low = low_drag[i] if low_drag else False
                cla, _cda = aero_at(car, low)
                normal = m * G + 0.5 * RHO * v * v * cla
                traction = (mu_at(car, normal) * car["tyre_mu_lon_ratio"] * normal
                            * car["drive_share"])
                if power_w / v > traction:
                    continue
                slots.append((v, ers_w * (step / v), i))
            slots.sort()
            next_deploy = [False] * n
            spent = 0.0
            for _v, cost, i in slots:
                if spent + cost > budget_j:
                    break
                next_deploy[i] = True
                spent += cost

        deploy_stable = (next_deploy == deploy)
        deploy = next_deploy
        if drag_stable and deploy_stable:
            break

    times = [step / max(v, 1.0) for v in speed]
    lap = sum(times)
    # 分段：读 zones.csv 的 sector 区（引擎读同一套区），没有就三等分。
    bounds = [0.0, 1.0 / 3.0, 2.0 / 3.0, 1.0]
    if len(geom["sectors"]) == 3:
        for s, (start, end) in enumerate(geom["sectors"]):
            bounds[s] = start
            bounds[s + 1] = end
        bounds[0] = min(bounds[0], 0.0)
        bounds[3] = max(bounds[3], 1.0)
    sectors = [0.0, 0.0, 0.0]
    for i in range(n):
        t = i * step / geom["total"]
        s = 0
        while s < 2 and t >= bounds[s + 1]:
            s += 1
        sectors[s] += times[i]
    top_i = max(range(n), key=lambda i: speed[i])
    slow_i = min(range(n), key=lambda i: speed[i])
    deploy_j = sum(ers_w * (step / max(speed[i], 1.0))
                   for i in range(n) if deploy[i])
    return dict(lap=lap, sectors=sectors, vmax=speed, cap=cap,
                top=speed[top_i] * 3.6, top_at=top_i * step,
                slow=speed[slow_i] * 3.6, slow_at=slow_i * step,
                slow_r=1.0 / max(k[slow_i], 1e-9), total=geom["total"],
                deploy_mj=deploy_j * 1e-6, budget_mj=budget_j * 1e-6)


def fmt_time(t):
    return "%d:%06.3f" % (int(t // 60), t % 60)


# ------------------------------------------------------------------------ CLI
SWEEP_KEYS = ("mass_kg", "power_ice_kw", "power_ers_deploy_kw", "aero_cla_corner",
              "aero_cda_corner", "tyre_mu_peak", "tyre_load_exp", "tyre_mu_lon_ratio",
              "rolling_resistance", "brake_decel_cap_g", "drive_share")


def run(map_name, season, low_drag=True, verbose=True, chord_m=CHORD_M, trace=None):
    car = load_car(season)
    refs = load_reference(map_name)
    geom = geometry(map_name, chord_m)
    res = simulate(car, geom, low_drag)
    if trace:
        with open(trace, "w", encoding="utf-8", newline="\n") as f:
            f.write("d_m,v_kmh,kappa_per_m\n")
            for i in range(geom["n"]):
                f.write("%.2f,%.4f,%.6f\n"
                        % (i * geom["step"], res["vmax"][i] * 3.6, geom["k"][i]))
        if verbose:
            print("            trace -> %s (%d samples)" % (trace, geom["n"]))
    if verbose:
        print("[lap-sim:%s] map=%s  length=%.1f m  mass=%.0f kg  ClA=%.2f CdA=%.2f  P=%.0f kW"
              % (season, map_name, res["total"], car["mass_kg"],
                 car["aero_cla_corner"], car["aero_cda_corner"],
                 car["power_ice_kw"] + car["power_ers_deploy_kw"]))
        print("            best=%s   sectors  %.3f  %.3f  %.3f"
              % (fmt_time(res["lap"]), res["sectors"][0], res["sectors"][1],
                 res["sectors"][2]))
        print("            top %.1f km/h @ d=%.0f m   slowest d=%.0f m  v=%.1f km/h  R=%.1f m"
              % (res["top"], res["top_at"], res["slow_at"], res["slow"], res["slow_r"]))
        print("            ers deploy %.2f MJ/lap  budget %.2f MJ"
              % (res["deploy_mj"], res["budget_mj"]))
        if season in refs:
            lo, hi, pole = refs[season]
            ok = "PASS" if lo <= res["lap"] <= hi else "FAIL"
            print("            window [%s, %s]  pole %s  model-pole %+.3f s  %s"
                  % (fmt_time(lo), fmt_time(hi), fmt_time(pole), res["lap"] - pole, ok))
        else:
            print("            window --  (lap_reference.csv 里没有 season %s)" % season)
    return res


def sweep(map_name, season, low_drag=True, chord_m=CHORD_M):
    car = load_car(season)
    geom = geometry(map_name, chord_m)
    base = simulate(car, geom, low_drag)["lap"]
    print("[sweep:%s] baseline %s" % (season, fmt_time(base)))
    print("  %-22s %-10s %9s %9s" % ("field", "value", "-10% (s)", "+10% (s)"))
    for key in SWEEP_KEYS:
        row = []
        for scale in (0.9, 1.1):
            var = dict(car)
            var[key] = car[key] * scale
            row.append(simulate(var, geom, low_drag)["lap"] - base)
        print("  %-22s %-10.4g %+9.3f %+9.3f" % (key, car[key], row[0], row[1]))
    return base


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--map", default="shanghai_intl")
    ap.add_argument("--car", default=None,
                    help="赛季（缺省 = lap_reference.csv 里的全部赛季）")
    ap.add_argument("--no-low-drag", action="store_true",
                    help="强制关掉低阻位（诊断用）")
    ap.add_argument("--sweep", action="store_true", help="参数 ±10%% 敏感性表")
    ap.add_argument("--lap-sim-chord", type=float, default=CHORD_M, dest="chord_m",
                    help="曲率差分半基线 [m]（与引擎同名参数，默认 6）")
    ap.add_argument("--trace", default=None,
                    help="逐点剖面 CSV（d_m,v_kmh）；与引擎 --lap-sim-trace 同一口径")
    args = ap.parse_args()
    seasons = [args.car] if args.car else sorted(load_reference(args.map))
    if args.sweep and not args.car:
        ap.error("--sweep 需要 --car")
    for s in seasons:
        if args.sweep:
            sweep(args.map, s, low_drag=not args.no_low_drag, chord_m=args.chord_m)
        else:
            tr = (args.trace if len(seasons) == 1 else
                  (args.trace.replace(".csv", "_%s.csv" % s) if args.trace else None))
            run(args.map, s, low_drag=not args.no_low_drag, chord_m=args.chord_m, trace=tr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
