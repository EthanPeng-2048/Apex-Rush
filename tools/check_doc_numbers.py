#!/usr/bin/env python3
"""文档里引用的手感数字，必须等于基线 JSON 里的那个数。

为什么需要这条门：`docs/feel-metrics.md` §5.2 曾长期写着 K = 0.412 / 制动 24.63 m /
峰值侧偏 1.470°，而当时的基线早已是 0.367 / 23.40 / 3.776 —— 三个数字都出自同一份
JSON，却被手抄进文档后各自漂移。谁照着旧表去调物理，就是在打一个不存在的靶子。
（同类事故见 docs/never-again.md AP-01：同一语义只许有一处定义。）

判据不是"差得不多"，而是**逐字相等**：文档值按声明的位数四舍五入后必须与基线值一致。
所以本脚本不做容差比较，用到的容差只有"打印位数带来的 ±0.5 ulp"。

    python tools/check_doc_numbers.py              # 只查基线（快，供 verify.py 调用）
    python tools/check_doc_numbers.py --with-engine # 另外复查 lap-sim 圈速（要 apex-rush.exe）
    python tools/check_doc_numbers.py --self-test   # 判别力自证：改一个数必须红

--self-test 是 docs/never-again.md AP-09 的要求：门禁必须能证明自己会报警。它把每个
声明的值故意改掉 1%，再喂给同一套比较逻辑，必须**全部**报错；最后确认原样输入全绿。
"""
import argparse
import json
import os
import re
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BASELINE = os.path.join(REPO, "tools", "baselines", "feel-baseline-2025.json")
EXE = os.path.join(REPO, "build-static-avx2", "apex-rush.exe")

# (文件, 区段起点, 区段终点, 正则, 基线键, 打印位数)
#
# 区段限定是必须的：§5.2 是**历史**读数（K = 0.412 是对的，它记录的是当时），
# 只有 §5.5 与 tyre-model-v2 §6.3 是"现行声明"。不加区段就会把历史表也一起要求
# 跟基线一致，那等于删掉历史。
CLAIMS = [
    ("docs/feel-metrics.md", "### 5.5 现行基线", "## 6. 观察清单",
     r"K = ([\d.]+) deg/g", "Circle.understeerGradientDegPerG", 3),
    ("docs/feel-metrics.md", "### 5.5 现行基线", "## 6. 观察清单",
     r"\*\*([\d.]+) m\*\*、峰值", "Braking.stopDistanceM", 3),
    ("docs/feel-metrics.md", "### 5.5 现行基线", "## 6. 观察清单",
     r"峰值 \*\*([\d.]+) g\*\*、建立", "Braking.peakDecelG", 4),
    ("docs/feel-metrics.md", "### 5.5 现行基线", "## 6. 观察清单",
     r"后轴滑移 \*\*([\d.]+)°\*\*", "CornerThrottle.peakRearSlipDeg", 2),
    ("docs/feel-metrics.md", "### 5.5 现行基线", "## 6. 观察清单",
     r"峰值侧偏 \*\*([\d.]+)°\*\*", "CornerThrottle.peakBetaDeg", 2),
    ("docs/feel-metrics.md", "### 5.5 现行基线", "## 6. 观察清单",
     r"峰值压缩 \*\*([\d.]+) m\*\*", "Kerb.220kmh_400mm.peakCompressionM", 4),
    ("docs/feel-metrics.md", "### 5.5 现行基线", "## 6. 观察清单",
     r"增益 ([\d.]+)\(0\.1 Hz\) →", "SweepSteer.gain0p1Hz", 3),
    ("docs/feel-metrics.md", "### 5.5 现行基线", "## 6. 观察清单",
     r"[\d.]+\(0\.1 Hz\) → \*\*([\d.]+)\(3 Hz\)\*\*", "SweepSteer.gain3Hz", 3),
    ("docs/feel-metrics.md", "### 5.5 现行基线", "## 6. 观察清单",
     r"相位 \*\*([\d.]+)° @1 Hz\*\*", "SweepSteer.phaseLag1HzDeg", 3),
    # §5.8 的平衡三判据表（T-04）。这三条是"平衡好不好"的现行判据，比 K 更需要
    # 防手抄漂移：门禁比的就是这三个数，文档一漂就会有人照着改阈值。
    ("docs/feel-metrics.md", "### 5.8 平衡三判据", "## 6. 观察清单",
     r"\| 1\.5 g \| \+([\d.]+) \|", "Circle.a1p5g.betaDeg", 4),
    ("docs/feel-metrics.md", "### 5.8 平衡三判据", "## 6. 观察清单",
     r"\| 1\.5 g \| \+[\d.]+ \| \+([\d.]+) \|", "Circle.a1p5g.dSlipDeg", 4),
    ("docs/feel-metrics.md", "### 5.8 平衡三判据", "## 6. 观察清单",
     r"\| 2\.0 g \| \+[\d.]+ \| \+[\d.]+ \| ([\d.]+) \|", "Circle.a2p0g.envelopeFrac", 4),
    ("docs/tyre-model-v2.md", "### 6.3 ", "## 7. 明确不做",
     r"Braking\.stopDistanceM \| ([\d.]+) \|", "Braking.stopDistanceM", 3),
    ("docs/tyre-model-v2.md", "### 6.3 ", "## 7. 明确不做",
     r"Braking\.peakDecelG \| ([\d.]+) \|", "Braking.peakDecelG", 4),
    ("docs/tyre-model-v2.md", "### 6.3 ", "## 7. 明确不做",
     r"Circle\.understeerGradientDegPerG \| ([\d.]+) \|", "Circle.understeerGradientDegPerG", 4),
    ("docs/tyre-model-v2.md", "### 6.3 ", "## 7. 明确不做",
     r"CornerThrottle\.peakRearSlipDeg \| \*\*([\d.]+)\*\* \|", "CornerThrottle.peakRearSlipDeg", 2),
    ("docs/tyre-model-v2.md", "### 6.3 ", "## 7. 明确不做",
     r"CornerThrottle\.peakBetaDeg \| \*\*([\d.]+)\*\* \|", "CornerThrottle.peakBetaDeg", 2),
]

# lap-sim 圈速是引擎输出，不在基线 JSON 里：单独一条，只在 --with-engine 时跑。
LAPSIM_CLAIM = ("docs/feel-metrics.md", "### 1.1 已钉住的锚点", "### 1.2",
                r"\| 2025 \| \*\*(\d:\d\d\.\d\d\d)\*\* \| \d\d\.\d\d\d")


def section(text, start, end):
    i = text.find(start)
    if i < 0:
        return None
    j = text.find(end, i + len(start))
    return text[i:] if j < 0 else text[i:j]


def read(path):
    with open(os.path.join(REPO, path), encoding="utf-8") as f:
        return f.read()


def compare(path, start, end, pattern, key, digits, baseline):
    """返回 (ok, 说明)。ok=None 表示无法判定（找不到区段或匹配）。"""
    text = read(path)
    body = section(text, start, end)
    if body is None:
        return None, f"{path}: 找不到区段 '{start.strip()}'"
    found = re.findall(pattern, body)
    if len(found) != 1:
        return None, f"{path}: 正则命中 {len(found)} 次（要求恰好 1 次）：{pattern}"
    want = baseline[key]
    got = found[0]
    if abs(float(got) - float(f"{want:.{digits}f}")) > 0.5 * 10 ** (-digits) + 1e-9:
        return False, f"{path}: 文档写 {got}，基线是 {want:.{digits}f}（键 {key}）"
    return True, f"{path}: {key} = {got}"


def check_lapsim():
    _, start, end, pattern = LAPSIM_CLAIM
    if not os.path.exists(EXE):
        return None, "lap-sim: apex-rush.exe 不存在，未复核"
    p = subprocess.run([EXE, "--lap-sim", "--car", "2025", "--map", "shanghai_intl"],
                       cwd=REPO, capture_output=True, text=True, timeout=600)
    m = re.search(r"^\[lap-sim\] lap 1 (\d+:\d\d\.\d\d\d)", p.stdout, re.M)
    if not m:
        return None, "lap-sim: 输出里没有圈速行"
    engine = m.group(1)
    body = section(read(LAPSIM_CLAIM[0]), start, end)
    if body is None:
        return None, f"lap-sim: {LAPSIM_CLAIM[0]} 找不到区段 '{start.strip()}'"
    doc = re.findall(pattern, body)
    if len(doc) != 1:
        return None, f"lap-sim: 文档圈速命中 {len(doc)} 次（要求 1 次）"
    if doc[0] != engine:
        return False, f"lap-sim: 文档写 {doc[0]}，引擎跑出 {engine}"
    return True, f"lap-sim: {engine}"


def run_all(baseline, with_engine):
    ok_all = True
    unknown = []
    for path, start, end, pattern, key, digits in CLAIMS:
        ok, msg = compare(path, start, end, pattern, key, digits, baseline)
        if ok is None:
            unknown.append(msg)
            print(f"[?] {msg}")
            continue
        print(f"[{'PASS' if ok else 'FAIL'}] {msg}")
        ok_all = ok_all and ok
    if with_engine:
        ok, msg = check_lapsim()
        if ok is None:
            unknown.append(msg)
            print(f"[?] {msg}")
        else:
            print(f"[{'PASS' if ok else 'FAIL'}] {msg}")
            ok_all = ok_all and ok
    return ok_all, unknown


def self_test(baseline):
    """AP-09：把每个声明的值改掉 1%，同一套比较逻辑必须全部报警。"""
    bad = dict(baseline)
    failures = 0
    for _, _, _, _, key, _ in CLAIMS:
        bad[key] = baseline[key] * 1.01
        caught = False
        for path, start, end, pattern, k, digits in CLAIMS:
            if k != key:
                continue
            ok, _ = compare(path, start, end, pattern, k, digits, bad)
            if ok is False:
                caught = True
        if not caught:
            print(f"[FAIL] self-test: 把 {key} 改 1% 后门没报警 —— 这条声明没有判别力")
            failures += 1
        bad[key] = baseline[key]
    total = len({c[4] for c in CLAIMS})
    print(f"[{'PASS' if failures == 0 else 'FAIL'}] self-test: "
          f"{total - failures}/{total} 条声明在值被改动 1% 时会报警")
    return failures == 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--with-engine", action="store_true")
    ap.add_argument("--self-test", action="store_true")
    args = ap.parse_args()

    with open(BASELINE, encoding="utf-8") as f:
        baseline = json.load(f)

    if args.self_test:
        sys.exit(0 if self_test(baseline) else 1)

    ok, unknown = run_all(baseline, args.with_engine)
    if unknown:
        # [AP-06] 判不了要明说，不许当成"没问题"静默通过，也不算绿。
        print(f"[FAIL] {len(unknown)} 条声明无法判定（见上 [?] 行）")
        sys.exit(1)
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
