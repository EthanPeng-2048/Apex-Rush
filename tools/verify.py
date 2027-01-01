#!/usr/bin/env python3
"""One-shot review harness: gates + maps + visual signatures + hygiene.

    python tools/verify.py            # 全量（约 10-15 分钟）
    python tools/verify.py --quick    # 跳过从零构建与截图

它把"我审过"变成"机器审过"：
  1. 构建产物与零警告（-Werror 由 CMake 保证，这里只查构建是否成功）
  2. 每张地图：mapconv --verify → 烧图 → apex-tests --drive-test 0 failures
  3. 引擎自检：apex-tests --net-selftest / --ui-selftest / ctest
  4. **视觉签名**：每张图出一张实机截图，检查 全白/全黑/颜色过少 —— 这条专抓
     "材质颜色量纲写错导致整条赛道纯白"那类事故（真实发生过一次）
  5. 仓库卫生：没有把 .rushmap 提交进来（工作树是否干净只打印，不判定）
所有维度汇总成一张表，任一 FAIL 退出码非 0。
"""
import os
import re
import shutil
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = os.path.join(REPO, "build-static-avx2", "apex-rush.exe")
# Test entry points live in apex-tests.exe; the game binary carries none of them
# (docs/architecture.md, "游戏二进制不含测试").
TESTS = os.path.join(REPO, "build-static-avx2", "apex-tests.exe")
MAPCONV = os.path.join(REPO, "build-tools", "tools", "mapconv", "mapconv.exe")
SHOTS = os.path.join(REPO, ".verify", "shots")

MAPS = ["", "shanghai_p0", "shanghai_intl"]   # "" = 默认图（test_circuit）

results = []


def run(cmd, cwd=REPO, timeout=1800, env=None):
    full = None
    if env:
        full = dict(os.environ)
        full.update(env)
    p = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True, timeout=timeout, env=full)
    return p.returncode, (p.stdout or "") + (p.stderr or "")


def note(name, ok, detail=""):
    results.append((name, ok, detail))
    print(f"[{'PASS' if ok else 'FAIL'}] {name}" + (f"  {detail}" if detail else ""), flush=True)


def check_gates():
    for m in MAPS:
        label = m or "test_circuit"
        cmd = [TESTS, "--drive-test"] + (["--map", m] if m else [])
        rc, out = run(cmd)
        fails = re.findall(r"^\[FAIL\].*$", out, re.M)
        note(f"drive-test {label}", rc == 0 and not fails,
             f"{len(fails)} failures" if fails else "0 failures")
        for f in fails[:8]:
            print("      " + f.strip())


def check_lapsim():
    """圈速标尺（docs/physics-v3.md §4、docs/lap-sim-trace.md）。

    这条以前**不在日常门里** —— 唯一的圈速判据是一条手动命令，`--quick` 永远绿。
    现在它和 drive-test 同级：`--lap-sim --map shanghai_intl` 的判据是退出码 +
    有没有 [FAIL]。注意必须带 `--map shanghai_intl`，否则跑的是 1.9 km 的
    test_circuit，会得到一个 33 秒的假圈速。
    """
    rc, out = run([EXE, "--lap-sim", "--map", "shanghai_intl"])
    fails = re.findall(r"^\[FAIL\].*$", out, re.M)
    passes = re.findall(r"^\[PASS\] lap: (.{0,60})", out, re.M)
    note("lap-sim shanghai_intl", rc == 0 and not fails,
         f"{len(fails)} failures" if fails else (passes[0] if passes else "OK"))
    for f in fails[:4]:
        print("      " + f.strip())


def check_lapsim_script():
    """`tools/lap_sim.py` 必须自己站得住：车数据与引擎完全一致，圈速落在真实杆位窗口里。

    为什么要有这一条：这个脚本曾经自带一整套车参数（`mu0 1.50` vs CSV 的 1.55、
    `cda_z 2.00` vs 1.78、功率用"轮上"口径而 CSV 是轴上……），还让 2025 在杆位圈
    开了 DRS —— 它跑的其实是**另一台车**（2026 极速 369 km/h，真车约 330），
    而它当时的圈速窗口照样 PASS，因为两套错法凑出了同一个圈速。

    判据**零容差**，两条都是"要么相等要么不等"：
      1. 脚本报告的 mass / ClA / CdA / P 与引擎逐字相同 —— 它们是同一份
         `assets/cars/*.csv`，不同就说明有一边在读别的东西；
      2. 脚本的圈速落在 `assets/maps/<map>/lap_reference.csv` 的窗口里 —— 窗口是
         数据（"模型允许差多少"的声明），不是我在这里挑的容差。

    圈速/尾速/电量的**两者差值**只打印、不判定：两条几何管线（引擎在 `.rushmap`
    走廊折线上插值，取样点还被 `profile.csv` 的剖面场预算牵着走；脚本在作者折点的
    样条上插值）不是同一套离散化，逐点会差到几 km/h 而圈速只差 0.15%。要收敛它
    得把剖面场采样一起搬过去（T38），不是在这里挑一个容差把它盖住。
    `tools/lapsim_diff.py` 是量这个差的工具。
    """
    rc, out = run([EXE, "--lap-sim", "--map", "shanghai_intl"])
    if rc != 0:
        note("lap-sim script", False, "引擎 --lap-sim 没跑起来")
        return
    eng = {}
    season = None
    for line in out.splitlines():
        m = re.search(r"\[lap-sim\] car=(\d{4}) map=.* mass=(\d+) kg  ClA=([\d.]+) "
                      r"CdA=([\d.]+) P=(\d+) kW", line)
        if m:
            season = m.group(1)
            eng[season] = dict(mass=m.group(2), cla=m.group(3), cda=m.group(4), power=m.group(5))
            continue

    rc, out = run([sys.executable, os.path.join(REPO, "tools", "lap_sim.py"),
                   "--map", "shanghai_intl"])
    if rc != 0:
        note("lap-sim script", False, "tools/lap_sim.py 没跑起来")
        if out.strip():
            print("      " + out.strip().splitlines()[-1][:110])
        return

    got = {}
    season = None
    bad = []
    for line in out.splitlines():
        m = re.search(r"\[lap-sim:(\d{4})\] map=.* mass=(\d+) kg  ClA=([\d.]+) "
                      r"CdA=([\d.]+)  P=(\d+) kW", line)
        if m:
            season = m.group(1)
            got[season] = dict(mass=m.group(2), cla=m.group(3), cda=m.group(4), power=m.group(5))
            continue
        if "FAIL" in line and "window" in line:
            bad.append(line.strip())

    if set(got) != set(eng) or not got:
        note("lap-sim script", False, f"赛季对不上：引擎 {sorted(eng)} / 脚本 {sorted(got)}")
        return
    for s in sorted(got):
        for key in ("mass", "cla", "cda", "power"):
            if got[s][key] != eng[s][key]:
                bad.append(f"{s}: {key} 引擎 {eng[s][key]} vs 脚本 {got[s][key]}")
    note("lap-sim script", not bad,
         " / ".join(bad) if bad else "车数据与引擎逐字一致，两季圈速都在真实杆位窗口内")
    for b in bad:
        print("      " + b)
    # 差值只打印（不判定）：它是两条几何管线的离散化差，记在这里方便看趋势。
    for line in out.splitlines():
        if "model-pole" in line:
            print("      script: " + line.strip()[:100])


def check_feel():
    """手感基线回归：两季各自的 205 项必须逐项对齐 `tools/baselines/`。

    以前**这条完全不在门里**：`RunFeelSuite` 恒 return 0，`verify.py` 也不跑它，
    于是"手感基线"只是两份放在仓库里的 JSON，没有任何执行点 —— 改了物理谁都不会
    发现（until 有人手动 diff）。现在它和 drive-test 同级。

    两季都跑：v3.1.0 收版时发现 `feel-baseline-2026.json`（205 项）**没有任何读者** ——
    一份谁都不比的基线等于没有基线（AP-09 的反面：不可证伪）。2026 用
    `APEX_FEEL_SEASON=2026` 切换，同一份 `apex-tests`、同一套激励。

    判据为什么可以零容差：七组激励是确定性的（两次运行逐字节相同，
    `docs/feel-metrics.md` §2 的自证项）。任何一项超 2% 就是物理真的变了 ——
    那时**必须**同时提交基线更新与文档里的 before/after 表，而不是让门自己变绿。
    注意基线是**平台相关**的（见 `docs/physics-defect-audit.md` G-01）：换平台先重记再判。
    """
    os.makedirs(SHOTS, exist_ok=True)
    for season in ("2025", "2026"):
        now = os.path.join(SHOTS, f"feel_now_{season}.json")
        rc, out = run([TESTS, "--feel", now], env={"APEX_FEEL_SEASON": season})
        if rc != 0 or not os.path.exists(now):
            note(f"feel suite ({season})", False, "apex-tests --feel 没跑起来")
            continue
        base = os.path.join(REPO, "tools", "baselines", f"feel-baseline-{season}.json")
        rc, out = run([sys.executable, os.path.join(REPO, "tools", "feel_diff.py"), base, now,
                       "--only-changed"])
        m = re.search(r"共 (\d+) 项，\*\*(\d+) 项超差\*\*", out)
        missing = re.search(r"(\d+) 项只在一侧", out)
        if not m:
            note(f"feel vs baseline ({season})", False, "feel_diff 输出无法解析")
            continue
        over = int(m.group(2))
        miss = int(missing.group(1)) if missing else 0
        note(f"feel vs baseline ({season})", rc == 0 and over == 0 and miss == 0,
             f"{over} 项超差 / {miss} 项只在一侧（超差线 2%）")


def check_balance():
    """平衡三判据（`docs/feel-metrics.md` §7 T-04）—— 替掉"K 落在 0.5–2"。

    以前"平衡好不好"只靠 `Circle.understeerGradientDegPerG` 去比一个 F1 区间，
    而那条区间在本仓 `docs/physics-v3.md` 里搜不到（只有 §2 的一句"F1 ≈ 0.5–2"），
    按 review-protocol 维度 B 与 AP-11 不能当靶。现在换成三条能从几何与物理推出来的
    判据（① 侧偏角随 ay 严格递增且 1.5 g 不退化 ② 前后轴侧偏角差随 ay 严格递增且
    1.5 g 为正 ③ 转向包络余量 ≥15%），阈值推导写在新工具的模块 docstring 里。

    判据只读 `--feel` 的 JSON，不碰物理；`--self-test` 是同一条 AP-09 自证：
    后防倾杆放大 20 倍检查轮荷转移，后胎抓地下降检查过度转向与失稳。
    """
    script = os.path.join(REPO, "tools", "check_balance.py")
    rc, out = run([sys.executable, script])
    fails = re.findall(r"^\[FAIL\].*$", out, re.M)
    passed = re.findall(r"^\[PASS\] (?:①|②|③)", out, re.M)
    note("balance (T-04 三判据)", rc == 0 and not fails and len(passed) == 3,
         f"{len(passed)}/3 判据成立" if not fails else f"{len(fails)} 条判据不成立")
    if fails:
        for line in out.splitlines():
            if line.strip() and not line.startswith("[PASS]"):
                print("      " + line.strip()[:200])
    rc, out = run([sys.executable, script, "--self-test"])
    last = [l for l in out.strip().splitlines() if l.strip()]
    note("balance self-test", rc == 0, (last[-1][:110] if last else ""))
    for line in out.splitlines():
        if line.startswith("[FAIL]"):
            print("      " + line.strip()[:200])


def check_package():
    """交付布局必须自带运行时数据：把打包脚本的产物按玩家看到的样子跑一次自检。

    为什么要有这条：`assets/audio/*.csv` 在 v3.1.0 的包里根本没有，而 DSP 核心
    启动时就要读它 —— 玩家拿到的是**没有声音**的包，仓库里的 `--audio-selftest` 却全绿，
    因为它跑的是工作树。这条门判的是**交付物**，不是工作树（AP-09 的同一个毛病：
    门禁量的对象和用户实际拿到的东西不是一回事）。

    判别力自证（v3.2.0 收版时实测两条路径都红）：去掉打包脚本里的
    `Copy-Asset "assets\\audio"` 重新打包后，本函数先由下面的 `required` 清单报
    「包内缺 4 个运行时文件」；把清单也放宽、直接在产物目录里跑 exe 时，报
    `cannot open audio data file 'assets/audio/tuning.csv'` + `AUDIO gate.failures 1`
    + 退出码 1。两条都记在 `docs/release-v3.2.0.md` §6。
    """
    scratch = os.path.join(REPO, ".verify", "package")
    if os.path.isdir(scratch):
        shutil.rmtree(scratch)
    os.makedirs(scratch, exist_ok=True)
    try:
        package = os.path.join(scratch, "out")
        rc, out = run(["powershell", "-ExecutionPolicy", "Bypass", "-File",
                       os.path.join(REPO, "tools", "package_win.ps1"), "-OutDir", package])
        if rc != 0:
            note("package runtime data", False, "打包脚本失败")
            print("      " + ((out.strip().splitlines() or [""])[-1])[:150])
            return
        staged = [d for d in os.listdir(package) if os.path.isdir(os.path.join(package, d))]
        if len(staged) != 1:
            note("package runtime data", False, f"产物目录数 {len(staged)}（要求 1）")
            return
        stage = os.path.join(package, staged[0])
        required = ["assets/audio/tuning.csv", "assets/audio/engine_harmonics.csv",
                    "assets/audio/events.csv", "assets/audio/engine_level.csv",
                    "assets/maps/shanghai_intl.rushmap", "assets/cars/2025.csv",
                    "assets/models/cars/f1_2025.cvb"]
        missing = [p for p in required
                   if not os.path.exists(os.path.join(stage, p.replace("/", os.sep)))]
        if missing:
            note("package runtime data", False, f"包内缺 {len(missing)} 个运行时文件")
            for p in missing:
                print("      missing: " + p)
            return
        # 只在这个临时布局里放测试二进制：真正的包里绝不带它（package_win.ps1 有断言）。
        shutil.copy2(TESTS, os.path.join(stage, os.path.basename(TESTS)))
        rc, out = run([os.path.join(stage, os.path.basename(TESTS)), "--audio-selftest"], cwd=stage)
        cannot = [l.strip() for l in out.splitlines() if "cannot open" in l]
        note("package runtime data", rc == 0 and not cannot,
             cannot[0][:110] if cannot else ("包内布局跑通音频自检" if rc == 0 else "包内音频自检失败"))
    finally:
        # 一次打包是 ~70 MB；不清理会让日常门的开销堆在工作树里（.verify/ 被 gitignore，卫生门看不见）。
        shutil.rmtree(scratch, ignore_errors=True)


def check_selftests():
    for flag, name in (("--net-selftest", "net-selftest"), ("--ui-selftest", "ui-selftest"),
                       # 音频 DSP 的无头判据（docs/audio.md §5）：退出码即判据结果，
                       # 指标用 tools/audio_stats.py 渲染。
                       ("--audio-selftest", "audio-selftest")):
        rc, out = run([TESTS, flag])
        # 判据只认退出码（两个自检都是"失败即非 0"），不要从日志里猜 OK。
        last = [l for l in out.strip().splitlines() if l.strip()]
        note(name, rc == 0, (last[-1][:90] if last else ""))


def check_maps():
    for m in MAPS:
        if not m:
            continue
        d = os.path.join(REPO, "assets", "maps", m)
        rc, out = run([MAPCONV, "--verify", d])
        note(f"mapconv --verify {m}", rc == 0, out.strip().splitlines()[-1] if out.strip() else "")
        rc, out = run([MAPCONV, d, os.path.join(REPO, "assets", "maps", m + ".rushmap")])
        note(f"mapconv burn {m}", rc == 0, out.strip().splitlines()[-1][:110] if out.strip() else "")


def visual_signature(png):
    """返回 (ok, 说明)。抓全白/全黑/几乎无色三类事故。"""
    try:
        from PIL import Image
    except ImportError:
        return False, "PIL 不可用，视觉门禁无法执行（不是通过）"
    im = Image.open(png).convert("RGB")
    im.thumbnail((320, 320))
    px = list(im.getdata())
    n = len(px)
    white = sum(1 for r, g, b in px if r > 235 and g > 235 and b > 235) / n
    black = sum(1 for r, g, b in px if r < 20 and g < 20 and b < 20) / n
    colors = len({(r // 16, g // 16, b // 16) for r, g, b in px})
    if white > 0.55:
        return False, f"画面 {white * 100:.0f}% 纯白（材质颜色量纲/贴图丢失？）"
    if black > 0.80:
        return False, f"画面 {black * 100:.0f}% 纯黑（相机/清屏？）"
    if colors < 10:
        return False, f"颜色种类只有 {colors}（渲染退化？）"
    return True, f"白 {white * 100:.0f}% 黑 {black * 100:.0f}% 色 {colors}"


def check_visuals(quick):
    if quick:
        return
    os.makedirs(SHOTS, exist_ok=True)
    for m in MAPS:
        label = m or "test_circuit"
        png = os.path.join(SHOTS, f"shot_{label}.png")
        cmd = [EXE, "--shot", png] + (["--map", m] if m else [])
        rc, out = run(cmd)
        if not os.path.exists(png):
            note(f"shot {label}", False, "没有产出截图")
            continue
        ok, detail = visual_signature(png)
        note(f"visual {label}", ok and rc == 0, detail)
        # 离线俯视几何图（--dump-scene → shot_scene.py）
        obj = os.path.join(SHOTS, f"scene_{label}.obj")
        ov = os.path.join(SHOTS, f"overview_{label}.png")
        rc, _ = run([EXE, "--dump-scene", obj] + (["--map", m] if m else []))
        if rc == 0 and os.path.exists(obj):
            rc2, out2 = run([sys.executable, os.path.join(REPO, "tools", "shot_scene.py"), obj, ov])
            note(f"overview {label}", rc2 == 0 and os.path.exists(ov),
                 out2.strip().splitlines()[-1][:90] if out2.strip() else "")
        else:
            note(f"overview {label}", False, "dump-scene 失败")


def check_hygiene():
    rc, out = run(["git", "status", "--porcelain"])
    untracked_maps = [l for l in out.splitlines() if l.strip().endswith(".rushmap")]
    note("git: no .rushmap committed", not untracked_maps, f"{len(untracked_maps)} 个待提交")
    rc, out = run(["git", "diff", "--stat", "HEAD"])
    print("      changed:", (out.strip().splitlines() or ["(clean)"])[-1][:110])


def check_doc_numbers():
    """文档里引用的手感数字必须等于基线 JSON（tools/check_doc_numbers.py）。

    历史：`docs/feel-metrics.md` §5.2 曾长期写着 K = 0.412 / 制动 24.63 m /
    峰值侧偏 1.470°，而基线早已是 0.367 / 23.40 / 3.78 —— 三个数字同出一份 JSON，
    被手抄进文档后各自漂移，谁照旧表调物理就是在打一个不存在的靶子。
    这是 AP-01 在文档层的同一种病：同一个量只许有一处定义。
    """
    script = os.path.join(REPO, "tools", "check_doc_numbers.py")
    rc, out = run([sys.executable, script, "--with-engine"])
    fails = re.findall(r"^\[(?:FAIL|\?)\].*$", out, re.M)
    note("doc numbers vs baseline", rc == 0 and not fails,
         f"{len(fails)} 条不一致" if fails else "文档引用的数逐字等于基线")
    for f in fails[:8]:
        print("      " + f.strip())
    # AP-09：判别力随门一起自证（把每条声明的值改 1%，必须全部报警）。
    rc, out = run([sys.executable, script, "--self-test"])
    note("doc numbers self-test", rc == 0, out.strip().splitlines()[-1][:90] if out else "")


def main():
    quick = "--quick" in sys.argv
    if not quick:
        note("build (incremental)", run(["cmake", "--build", "--preset",
                                         "release-static-avx2"])[0] == 0)
        note("build tools", run(["cmake", "--build", "--preset", "debug-tools"])[0] == 0)
    check_maps()
    check_gates()
    check_package()
    check_lapsim()
    check_lapsim_script()
    check_feel()
    check_balance()
    check_doc_numbers()
    check_selftests()
    check_visuals(quick)
    check_hygiene()

    bad = [r for r in results if not r[1]]
    print(f"\n==== {len(results) - len(bad)}/{len(results)} PASS ====")
    for name, _, detail in bad:
        print(f"  FAIL {name}  {detail}")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
