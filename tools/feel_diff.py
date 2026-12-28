#!/usr/bin/env python3
"""手感指标的逐项 diff（docs/feel-metrics.md §2.1）。

    python tools/feel_diff.py tools/baselines/feel-baseline.json feel.json
    python tools/feel_diff.py base.json now.json --threshold 5      # 超差线抬到 5%
    python tools/feel_diff.py base.json now.json --group SweepSteer # 只看一组
    python tools/feel_diff.py base.json now.json --only-changed     # 只打超标项

输入是 `apex-tests --feel <out.json>` 落的 `{"Group.metric": value}` 两份快照，输出
一张 markdown 差异表（组 | 指标 | 基线 | 当前 | Δ | Δ%），超过阈值（默认 2%）的行加粗
并带 ⚠。**默认把每一行都打出来**——阈值只决定标记，不决定可见性：把超差线当过滤器
用，等于让没超线的漂移永远没人看（docs/never-again.md AP-03 的同一类错误）。

哨兵值 -999（kNotReached，"未达到/不可定义"）显示成 `n/a`；基线是 n/a、当前有了数字
（或反过来）算**变化**，不是 0%——"尾巴原来不滑，现在滑了"正是要看的那一类。

退出码：0 = 全部在阈值内；1 = 有超差项；2 = 用法/文件错误。
"""

import argparse
import json
import os
import sys

NOT_REACHED = -999.0


def load(path):
    with open(path, encoding="utf-8") as handle:
        data = json.load(handle)
    if not isinstance(data, dict):
        raise ValueError(f"{path}: expected a JSON object of metric -> number")
    out = {}
    for key, value in data.items():
        if not isinstance(value, (int, float)):
            raise ValueError(f"{path}: metric '{key}' is not a number ({value!r})")
        out[key] = float(value)
    return out


def fmt(value):
    """指标值：n/a 留给哨兵，其余按有效位显示（不写科学计数法里的一堆 0）。"""
    if value == NOT_REACHED:
        return "n/a"
    if value == 0.0:
        return "0"
    if abs(value) >= 1000.0 or abs(value) < 0.001:
        return f"{value:.4g}"
    return f"{value:.6g}"


def split_key(key):
    group, _, metric = key.partition(".")
    return group, metric if metric else key


def delta_of(base, now):
    """返回 (Δ 文本, Δ% 值或 None, 是否超差候选)。"""
    if base == NOT_REACHED or now == NOT_REACHED:
        if base == now:
            return "—", 0.0, False
        return "n/a 变化", None, True          # 一边有数一边没有 = 结构性的变化
    diff = now - base
    if base == 0.0:
        if diff == 0.0:
            return "0", 0.0, False
        return fmt(diff), None, abs(diff) > 0.0
    return fmt(diff), diff / abs(base) * 100.0, False


def main(argv):
    parser = argparse.ArgumentParser(
        description="Diff two apex-tests --feel snapshots as a markdown table."
    )
    parser.add_argument("base", help="baseline JSON (tools/baselines/feel-baseline.json)")
    parser.add_argument("now", help="current JSON (apex-tests --feel out.json)")
    parser.add_argument("--threshold", type=float, default=2.0,
                        help="mark rows whose |Δ%%| exceeds this (default 2)")
    parser.add_argument("--group", action="append", default=None,
                        help="only these groups (repeatable)")
    parser.add_argument("--only-changed", action="store_true",
                        help="print only the rows above the threshold")
    parser.add_argument("--out", default=None, help="also write the table to this file")
    args = parser.parse_args(argv[1:])

    try:
        base = load(args.base)
        now = load(args.now)
    except (OSError, ValueError) as exc:
        print(f"feel_diff: {exc}", file=sys.stderr)
        return 2

    groups = set(args.group) if args.group else None
    keys = sorted(set(base) | set(now), key=lambda k: (split_key(k)[0], split_key(k)[1]))
    if groups:
        keys = [k for k in keys if split_key(k)[0] in groups]

    lines = []
    over = []
    missing = []
    for key in keys:
        group, metric = split_key(key)
        has_base = key in base
        has_now = key in now
        if not has_base or not has_now:
            # 只在一边出现的指标：改名、新增、或删掉了一项 —— 都要看得见。
            side = "基线缺失" if not has_base else "当前缺失"
            missing.append(f"{key}（{side}）")
            lines.append(f"| {group} | {metric} | {fmt(base[key]) if has_base else '—'} | "
                         f"{fmt(now[key]) if has_now else '—'} | {side} | — |")
            continue
        diff_text, pct, candidate = delta_of(base[key], now[key])
        exceeded = candidate or (pct is not None and abs(pct) > args.threshold)
        if exceeded:
            over.append(key)
        pct_text = "—" if pct is None else f"{pct:+.2f}%"
        if exceeded:
            lines.append(f"| **{group}** | **{metric}** | **{fmt(base[key])}** | "
                         f"**{fmt(now[key])}** | **{diff_text}** | **{pct_text}** ⚠ |")
        elif args.only_changed:
            continue
        else:
            lines.append(f"| {group} | {metric} | {fmt(base[key])} | {fmt(now[key])} | "
                         f"{diff_text} | {pct_text} |")

    out = []
    out.append(f"# 手感指标 diff — {os.path.basename(args.base)} → {os.path.basename(args.now)}")
    out.append("")
    out.append(f"超差线 **{args.threshold:g}%**；共 {len(keys)} 项，"
               f"**{len(over)} 项超差**" + (f"，{len(missing)} 项只在一侧" if missing else ""))
    out.append("")
    out.append("| 组 | 指标 | 基线 | 当前 | Δ | Δ% |")
    out.append("|---|---|---|---|---|---|")
    out.extend(lines)
    if missing:
        out.append("")
        out.append("只在一侧的指标（改名/新增/删除）：")
        for item in missing:
            out.append(f"- {item}")
    text = "\n".join(out) + "\n"

    print(text, end="")
    if args.out:
        with open(args.out, "w", encoding="utf-8") as handle:
            handle.write(text)
        print(f"feel_diff: wrote {args.out}", file=sys.stderr)
    return 1 if over else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
