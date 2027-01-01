#!/usr/bin/env python3
"""平衡（配平）的三条真门禁 —— 替掉"K 落在 0.5–2"这个没有出处的靶子。

为什么换掉 K：`docs/physics-v3.md` 里搜不到那条 F1 区间，它只在本仓
`docs/feel-metrics.md` §2 有一句"F1 ≈ 0.5–2"，再往前就断了。按 `review-protocol.md`
维度 B 与 `never-again.md` AP-11，没有出处的数不能当靶；而且 aero 车的 K 随下压力
漂（100–200 km/h 之间下压力差 4 倍），单一 deg/g 数字本来就不是合适的判据。
K 仍然打印（`Circle.understeerGradientDegPerG`），但它只是**参考方向**。

三条判据全部读 `--feel` 的 JSON（`src/tests/feel_tests.cpp` 的 RunCircle 四个稳态圆档）：

  ① betaDeg 随 ay **严格递增**，且 1.5 g 档 |betaDeg| ≥ 0.1°
  ② dSlipDeg 随 ay **严格递增**，且 1.5 g 档 > 0
  ③ envelopeFrac ≤ 0.85（包络余量 ≥ 15%）@ 1.0 / 1.5 / 2.0 g

阈值怎么从参数推出来的（不许拿本次实测值当阈值，AP-11）：

① 的 0.1°：1.5 g 档车速 v = sqrt(1.5·9.81·150) = 46.97 m/s（`feel_tests.cpp` 的
   `kCircleRadius` + `kLevels`）。车身侧偏的几何下界是横摆臂项 β ≈ l_r/R − α_r，
   l_r 取轴距的 40–60%（任何前后配重比都落在区间内）→ 1.44–2.16 m，R = 150 m
   → **0.55–0.83°**。0.1° 是它的 1/6，等价于 46.97 m/s 下 0.082 m/s 的横向速度
   （车速的 0.17%）：比"同一次运行两次逐字节相同"的数值噪声高两个数量级以上，
   只用来排除"量不到 / 传感器卡死"这类退化读数，不给"应该有多少"设靶。
   **为什么还要"严格递增"**：只判"非零"的话，一个卡在 0.6° 的常数偏置也能过；
   而侧偏角随侧向加速度变大是配平的物理事实，形状约束比幅值约束更便宜也更硬。

② 的"严格递增 + 1.5 g 处 > 0"：dSlipDeg = 前轴两侧滑移角模均值 − 后轴同量
   （轮序 0/1 = 前、2/3 = 后）。正号 = 前轴先用完摩擦圆 = 推头。这里**没有可挑的
   幅值**：判据是符号与形状（前轴先滑是稳定侧；1.5 g 处反号意味着这台车离极限还
   有一截时就已经是后轴先滑）。

③ 的 0.85：转向包络本身（`rush-engine/src/physics/vehicle_impl.cpp:276`）
       aMax(v)   = 9.81·μ̄·0.92 + ½ρ·ClA/m·v²        （LateralGripLimit）
       δ_env(v)  = min(21°, 1.2·L·aMax(v)/(v²+1))    （SteerEnvelopeDeg）
   稳态圆周里 δ ≈ L/R + K·ay（阿克曼 + 不足转向梯度），而所需 ay = v²/R。
   取到抓地极限 ay = aMax（即 R = v²/aMax）且车是中性（K=0）时
   δ = L·aMax/v² = δ_env/1.2，即 **刚好开到极限的中性车 envelopeFrac = 0.833**。
   所以 0.85 = 0.833 × 1.02 —— 意思是"所需转角最多到极限转角的 1.02 倍"，
   也就是四个稳态圆档必须落在抓地极限以内、包络至少留 15% 余量。超过它时
   RadiusPilot 已经压不到 150 m（`radiusErrPct` 同步变大，本文件只当旁证打印：
   它和判据③量的是同一件事，设两条门等于对同一件事挑两次阈值）。

    python tools/check_balance.py                # 跑一次 --feel，判三条
    python tools/check_balance.py --json f.json  # 用已有的 --feel JSON
    python tools/check_balance.py --self-test    # AP-09 判别力自证

`--self-test`（AP-09：门禁必须自证会报警）四个用例：
  1. `synthetic-legal`：手写的合法读数 → 三条必须全绿（**不误报**那一半）；
  2. `synthetic-stuck-beta`：把 betaDeg 四档都改成常数（传感器卡死/常偏置）→ ① 必须红；
  3. `synthetic-envelope`：把 envelopeFrac 乘 1.25（包络吃掉）→ ③ 必须红；
  4. 后防倾杆 ×20，后轴轮荷差必须增大、前轴轮荷差缩小。防倾杆抑制侧倾，
     在这个工况下仅靠刚度不能保证失稳。
  5. 后轴抓地下降 15%，在四档真实加速度递增时必须检出后轴先滑。
  6. 后轴抓地减半，稳态圆不再可跟踪，必须拒收这组测量。
"""
import argparse
import json
import os
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = os.path.join(REPO, "build-static-avx2", "apex-tests.exe")

# 四档是 feel_tests.cpp 的 kLevels（0.5/1.0/1.5/2.0 g @ 150 m）；键名是基线契约。
LEVELS = [("a0p5g", 0.5), ("a1p0g", 1.0), ("a1p5g", 1.5), ("a2p0g", 2.0)]
REFERENCE_LEVEL = "a1p5g"                      # ① ② 的要求落在 1.5 g 档
ENVELOPE_LEVELS = ("a1p0g", "a1p5g", "a2p0g")  # ③ 要求落在 1.0 / 1.5 / 2.0 g
BETA_FLOOR_DEG = 0.1                           # 推导见文件头 ①
ENVELOPE_MAX_FRAC = 0.85                       # 推导见文件头 ③


class MissingSink(Exception):
    """`--feel` 的输出里没有新 sink：判不了要说出来，不许静默通过（AP-06）。"""


def load(path):
    with open(path, encoding="utf-8") as f:
        return json.load(f)


def series(data):
    """按档取出四个量，顺带验证"四档的实测 ay 递增"这个前提。"""
    rows = []
    for label, nominal in LEVELS:
        row = {"label": label, "nominal": nominal}
        for key, field in (("ayG", "ay"), ("betaDeg", "beta"),
                           ("dSlipDeg", "dslip"), ("envelopeFrac", "frac"),
                           ("radiusErrPct", "radius_err")):
            name = f"Circle.{label}.{key}"
            try:
                row[field] = float(data[name])
            except KeyError as exc:
                raise MissingSink(name) from exc
        rows.append(row)
    for r in rows:
        for field in ("ay", "beta", "dslip", "frac", "radius_err"):
            if r[field] <= -900.0:
                raise MissingSink(
                    f"Circle.{r['label']} 的 {field} 是 kNotReached（-999），这一档没量到")
    for a, b in zip(rows, rows[1:]):
        if b["ay"] <= a["ay"]:
            raise MissingSink(
                f"实测 ay 不递增：{a['label']} {a['ay']:.4f} g -> {b['label']} {b['ay']:.4f} g"
                "（四档的台阶没了，'随 ay 递增'这句话就不成立）")
    return rows


def strictly_increasing(values):
    return all(b > a for a, b in zip(values, values[1:]))


def criteria(rows):
    """返回三条判据的结果 [(编号, 名字, ok, 说明)]。"""
    ay = [r["ay"] for r in rows]
    beta = [r["beta"] for r in rows]
    dslip = [r["dslip"] for r in rows]
    frac = [r["frac"] for r in rows]
    ref = [r for r in rows if r["label"] == REFERENCE_LEVEL][0]

    out = []
    # ① 侧偏角：严格递增 + 1.5 g 不再退化
    inc1 = strictly_increasing(beta)
    floor1 = abs(ref["beta"]) >= BETA_FLOOR_DEG
    out.append((
        "①",
        "① betaDeg 严格递增且 1.5 g |beta| >= %.2f deg" % BETA_FLOOR_DEG,
        inc1 and floor1,
        "beta " + " / ".join(f"{v:+.4f}" for v in beta)
        + f"  (ay {' / '.join(f'{v:.3f}' for v in ay)} g); "
        + ("递增 OK" if inc1 else "**不递增**")
        + f", 1.5 g |beta| {abs(ref['beta']):.4f} "
        + ("OK" if floor1 else "**低于地板**"),
    ))
    # ② 前后轴侧偏差：严格递增 + 1.5 g 为正（推头侧）
    inc2 = strictly_increasing(dslip)
    pos2 = ref["dslip"] > 0.0
    out.append((
        "②",
        "② dSlipDeg 严格递增且 1.5 g > 0（前轴先滑）",
        inc2 and pos2,
        "dSlip " + " / ".join(f"{v:+.4f}" for v in dslip)
        + ("; 递增 OK" if inc2 else "; **不递增**")
        + f", 1.5 g {ref['dslip']:+.4f} " + ("OK" if pos2 else "**非正**"),
    ))
    # ③ 包络余量：三档都 <= 0.85
    over = [r for r in rows if r["label"] in ENVELOPE_LEVELS and r["frac"] > ENVELOPE_MAX_FRAC]
    detail = ", ".join(f"{r['nominal']:.1f} g {r['frac']:.4f}" for r in rows)
    out.append((
        "③",
        f"③ envelopeFrac <= {ENVELOPE_MAX_FRAC} @ 1.0/1.5/2.0 g",
        not over,
        detail + "".join(f"  (余量 {100 * (1 - r['frac']):.1f}%)" for r in rows)
        + ("" if not over else "  **超限：" + ", ".join(r["label"] for r in over) + "**"),
    ))
    return out


def notes(rows):
    """旁证：只打印不判定。

    `radiusErrPct` 与判据③量的是同一件事（转角吃满包络才压不到 150 m），再给它设一条
    门等于同一件事挑两次阈值（AP-11）——这里只摆出来当交叉证据。
    """
    print("      旁证（不判定，与③同源）: " + ", ".join(
        f"{r['nominal']:.1f} g 档 ay {r['ay']:.4f} g / 半径误差 {r['radius_err']:+.2f}%"
        for r in rows))


def run_feel(exe, out_path, env=None):
    e = dict(os.environ)
    if env:
        e.update(env)
    p = subprocess.run([exe, "--feel", out_path], cwd=REPO, capture_output=True,
                       text=True, timeout=900, env=e)
    if p.returncode != 0 or not os.path.exists(out_path):
        raise MissingSink(f"{exe} --feel 没跑起来（退出码 {p.returncode}）")
    return load(out_path)


def report(rows):
    ok_all = True
    for _, name, ok, detail in criteria(rows):
        print(f"[{'PASS' if ok else 'FAIL'}] {name}")
        print(f"      {detail}")
        ok_all = ok_all and ok
    notes(rows)
    return ok_all


# --- AP-09：判别力自证 -------------------------------------------------------
#
# 合成用例都是"手写的读数"，不来自任何一次实测 —— 它们的用途是证明这套判据在
# 已知缺陷上会红、在合法读数上不红，而不是证明这辆车怎么样（那是 report() 的事）。

def synthetic_legal():
    """一条合法读数：ay 递增、两条滑移量随 ay 单调增、包络留 25% 以上余量。"""
    data = {}
    for (label, nominal), beta, dslip, frac in zip(
            LEVELS,
            (0.18, 0.36, 0.54, 0.72),      # beta 随 ay 递增，1.5 g 远高于 0.1° 地板
            (0.06, 0.18, 0.32, 0.46),      # dSlip 递增且为正是"前轴先滑"
            (0.28, 0.44, 0.60, 0.74)):     # 三档都 <= 0.85
        data[f"Circle.{label}.ayG"] = nominal
        data[f"Circle.{label}.betaDeg"] = beta
        data[f"Circle.{label}.dSlipDeg"] = dslip
        data[f"Circle.{label}.envelopeFrac"] = frac
        data[f"Circle.{label}.radiusErrPct"] = 0.5   # 只在旁证里打印，不参与判定
    return data


def mutate(data, fn):
    out = dict(data)
    fn(out)
    return out


def red_set(data):
    return {cid for cid, _, ok, _ in criteria(series(data)) if not ok}


def self_test(exe):
    cases = []
    legal = synthetic_legal()
    cases.append(("synthetic-legal（手写合法读数，不误报）", legal, set()))

    def stuck(d):
        for label, _ in LEVELS:
            d[f"Circle.{label}.betaDeg"] = 0.6   # 常偏置：非零但不随 ay 变
    cases.append(("synthetic-stuck-beta（beta 卡在 0.6°，常偏置）", mutate(legal, stuck), {"①"}))

    def envelope(d):
        for label, _ in LEVELS:
            d[f"Circle.{label}.envelopeFrac"] *= 1.25
    cases.append(("synthetic-envelope（envelopeFrac ×1.25，包络吃满）",
                  mutate(legal, envelope), {"③"}))

    try:
        def measure(name, **env):
            return run_feel(exe, os.path.join(REPO, ".verify", "balance_" + name + ".json"), env)
        baseline = measure("base")
        stiff = measure("arb", APEX_FEEL_ARB_R="20")
        loose = measure("loose", APEX_FEEL_REAR_GRIP="0.85")
        lost = measure("lost", APEX_FEEL_REAR_GRIP="0.5")
        if red_set(baseline):
            print("[FAIL] self-test: 基线未通过三条判据")
            return False
        series(stiff)
        red_set(loose)
    except (MissingSink, OSError) as exc:
        print(f"[FAIL] self-test: {exc}")
        return False

    failures = 0
    for name, data, want in cases:
        got = red_set(data)
        ok = got == want
        failures += 0 if ok else 1
        print(f"[{'PASS' if ok else 'FAIL'}] self-test {name}: 报红 {sorted(got) or '无'}"
              + ("" if ok else f"（应为 {sorted(want) or '无'}）"))

    def transfer(data, label, axle):
        key = "Circle." + label + ".loadFrac"
        return abs(data[key + str(axle)] - data[key + str(axle + 1)])

    arb_ok = all(transfer(stiff, label, 2) > transfer(baseline, label, 2)
                 and transfer(stiff, label, 0) < transfer(baseline, label, 0)
                 for label in ENVELOPE_LEVELS)
    loose_ok = "②" in red_set(loose) and loose["Circle.a1p5g.dSlipDeg"] < 0
    # A loss of the acceleration staircase is a failed measurement, never
    # evidence of good balance. Verify the actual loss of control as well.
    lost_ok = False
    try:
        series(lost)
    except MissingSink:
        ay = [lost[f"Circle.{label}.ayG"] for label, _ in LEVELS]
        beta = [lost[f"Circle.{label}.betaDeg"] for label, _ in LEVELS]
        lost_ok = (all(v > 0 for v in ay) and not strictly_increasing(ay)
                   and all(abs(v) < 180 for v in beta) and not strictly_increasing(beta)
                   and -180 < lost["Circle.a1p5g.dSlipDeg"] < 0)
    physical = [("rear-arb-load-transfer", arb_ok), ("rear-grip-oversteer", loose_ok),
                ("lost-circle", lost_ok)]
    for name, ok in physical:
        failures += int(not ok)
        print(f"[{'PASS' if ok else 'FAIL'}] self-test {name}")
    total = len(cases) + len(physical)
    print(f"[{'PASS' if not failures else 'FAIL'}] self-test: {total-failures}/{total}")
    return failures == 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--json", help="已有的 --feel JSON（缺省则现跑一次）")
    ap.add_argument("--exe", default=EXE)
    ap.add_argument("--self-test", action="store_true")
    args = ap.parse_args()

    if args.self_test:
        os.makedirs(os.path.join(REPO, ".verify"), exist_ok=True)
        sys.exit(0 if self_test(args.exe) else 1)

    try:
        if args.json:
            data = load(args.json)
        else:
            os.makedirs(os.path.join(REPO, ".verify"), exist_ok=True)
            data = run_feel(args.exe, os.path.join(REPO, ".verify", "balance_now.json"))
        rows = series(data)
    except MissingSink as exc:
        print(f"[FAIL] balance: {exc}")
        sys.exit(1)
    sys.exit(0 if report(rows) else 1)


if __name__ == "__main__":
    main()
