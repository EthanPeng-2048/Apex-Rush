#!/usr/bin/env python3
"""把 `apex-tests --audio-selftest` 的指标渲染成 markdown 表（docs/audio.md §5）。

用法（PowerShell，先写文件再跑——内联 python 会被吃引号）：

    & $env:MIMO_PYTHON tools/audio_stats.py "$env:TEMP\\audio_selftest.json"
    & $env:MIMO_PYTHON tools/audio_stats.py --run          # 顺手跑一次 selftest
    & $env:MIMO_PYTHON tools/audio_stats.py --run --update-doc docs/audio.md

输入是 `{"metric": value}` 的 JSON（--audio-selftest <out.json> 的输出）；
不给 --run 时只读 JSON，不碰任何二进制。

分组规则：指标名以第一个 '.' 之前的部分分组（gate.* 归到 "门禁"）。
每个门禁（gate.<name>）如果存在对应指标（<name>），会并排放出来，所以"判据"和
"实测值"永远在同一行——这正是"不许把阈值写成刚好能过的常数"要看见的东西。
"""

from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
import tempfile

GATE_PREFIX = "gate."

# 每组一行的说明（写进 markdown 的"HOW"列），键是分组名。
GROUP_NOTES = {
    "engine": "点火频率 / 转速-响度曲线 / 谐波结构",
    "octave": "倍频程能量分布（全场混音）",
    "event": "事件 -> 出声延迟与包络",
    "turbo": "涡轮迟滞 / 啸叫频段 / 收油喘振",
    "ers": "MGU-K 啸叫：2025 与 2026 两套规则",
    "tyre": "滑移连续噪声 / 越滑越亮 / 锁死尖叫",
    "wind": "风噪 v² 定律",
    "gearbox": "直齿啸叫与挡位比",
    "neighbor": "邻车多普勒 / 距离衰减 / 距离低通",
    "mix": "总线末级：真峰值与限幅器",
    "determinism": "确定性（逐位相同）",
    "cpu": "DSP 的 CPU 预算",
    "port": "设备层信息",
}


def run_selftest(repo_root: str, tests_exe: str) -> dict:
    """跑一次 --audio-selftest，把 JSON 读回来。"""
    out_json = os.path.join(tempfile.gettempdir(), "audio_selftest.json")
    cmd = [tests_exe, "--audio-selftest", out_json]
    proc = subprocess.run(cmd, cwd=repo_root, capture_output=True, text=True)
    if proc.returncode != 0:
        sys.stderr.write(proc.stdout)
        sys.stderr.write(proc.stderr)
        raise SystemExit(f"audio selftest failed (exit {proc.returncode})")
    with open(out_json, "r", encoding="utf-8") as handle:
        return json.load(handle)


def fmt(value: float) -> str:
    if value == int(value) and abs(value) < 1e6:
        return f"{int(value)}"
    if abs(value) >= 1000:
        return f"{value:.1f}"
    if abs(value) >= 1:
        return f"{value:.2f}"
    if abs(value) >= 0.01:
        return f"{value:.3f}"
    return f"{value:.4f}"


def group_of(metric: str) -> str:
    return metric.split(".", 1)[0]


def gate_target(gate_key: str) -> str:
    return gate_key[len(GATE_PREFIX):] if gate_key.startswith(GATE_PREFIX) else gate_key


def render(metrics: dict) -> str:
    gates = {gate_target(k): v for k, v in metrics.items() if k.startswith(GATE_PREFIX)}
    failures = int(metrics.get("gate.failures", 0))

    groups: dict[str, list[str]] = {}
    for key in metrics:
        if key.startswith(GATE_PREFIX):
            continue
        groups.setdefault(group_of(key), []).append(key)

    lines: list[str] = []
    lines.append(f"判据结果：**{'PASS' if failures == 0 else f'FAIL（{failures} 条）'}**")
    lines.append("")

    # 先列每次都会看的四组，再按字母序列出其余。
    order = ["engine", "octave", "event", "turbo", "ers", "tyre", "wind", "gearbox",
             "neighbor", "mix", "determinism", "cpu"]
    ordered = [g for g in order if g in groups] + sorted(g for g in groups if g not in order)

    lines.append("| 组 | 指标 | 实测 | 门禁 | 判据 |")
    lines.append("|---|---|---|---|---|")
    for group in ordered:
        first = True
        for key in groups[group]:
            target = gate_target(key)
            gate = gates.get(key)
            if gate is None and target in gates:
                gate = gates[target]
            gate_cell = "—" if gate is None else ("PASS" if gate >= 1.0 else "**FAIL**")
            name = key.split(".", 1)[1] if "." in key else key
            note = GROUP_NOTES.get(group, "") if first else ""
            first = False
            lines.append(f"| {group if note else ''} | `{name}` | {fmt(metrics[key])} | {gate_cell} | {note} |")

    # 单独把没有对应指标的纯门禁列出来（例如 per_source / seasons_differ）。
    loose = [k for k in gates if k not in metrics]
    if loose:
        lines.append("")
        lines.append("| 纯门禁 | 结果 |")
        lines.append("|---|---|")
        for name in sorted(loose):
            lines.append(f"| `{name}` | {'PASS' if gates[name] >= 1.0 else '**FAIL**'} |")

    return "\n".join(lines) + "\n"


def replace_section(doc_path: str, markdown: str) -> None:
    """把生成的表塞进 docs/audio.md 的 markers 之间（只改 markers 之内）。"""
    begin = "<!-- audio-stats:begin -->"
    end = "<!-- audio-stats:end -->"
    with open(doc_path, "r", encoding="utf-8") as handle:
        text = handle.read()
    if begin not in text or end not in text:
        raise SystemExit(f"{doc_path} 没有 {begin} / {end} 标记")
    head, rest = text.split(begin, 1)
    _, tail = rest.split(end, 1)
    with open(doc_path, "w", encoding="utf-8", newline="\n") as handle:
        handle.write(head + begin + "\n" + markdown + end + tail)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("json_path", nargs="?", help="--audio-selftest 输出的 JSON")
    parser.add_argument("--run", action="store_true", help="先跑一次 selftest")
    parser.add_argument("--tests", default=None, help="apex-tests.exe 路径")
    parser.add_argument("--update-doc", default=None, help="把表写回 docs/audio.md 的标记之间")
    args = parser.parse_args()

    repo_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    if args.run:
        tests = args.tests or os.path.join(repo_root, "build-audio", "apex-tests.exe")
        metrics = run_selftest(repo_root, tests)
    elif args.json_path:
        with open(args.json_path, "r", encoding="utf-8") as handle:
            metrics = json.load(handle)
    else:
        parser.error("要么给 JSON 路径，要么用 --run")

    markdown = render(metrics)
    print(markdown)
    if args.update_doc:
        replace_section(args.update_doc, markdown)
        print(f"[audio-stats] 已更新 {args.update_doc}")
    return 0 if int(metrics.get("gate.failures", 1)) == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
