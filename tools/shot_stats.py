#!/usr/bin/env python3
"""截图统计：单图区域亮度，或两张图的 A/B 差异。

    python tools/shot_stats.py shot.png                # 只看区域 mean/stddev
    python tools/shot_stats.py before.png after.png    # A/B：差异像素 + 区域对照

为什么需要它：本仓库不能用"整帧逐像素相等"当门禁——3D 背景按 GetTime() 动，同一个
exe 连跑两次就能差几十万像素。能当判据的是**区域统计**（mean/stddev 的走向）与
**不透明主题色像素集合**。这个脚本给前者。

注意：两张图的字节数可能完全相等而内容不同（PNG 压缩后的巧合），**不要用文件大小判等**。
"""
import sys

from PIL import Image

REGIONS = {
    "整幅": None,
    "近处路面": (440, 590, 840, 680),      # 车前方路面（避开车身与棋盘格）
    "路面-中距": (500, 430, 780, 520),
    "左侧草地": (20, 300, 200, 420),
    "右侧草地": (1000, 300, 1180, 420),
}


def region_stats(img, box):
    im = img if box is None else img.crop(box)
    px = list(im.convert("RGB").getdata())
    n = len(px)
    lum = [0.2126 * r + 0.7152 * g + 0.0722 * b for (r, g, b) in px]
    mean = sum(lum) / n
    var = sum((v - mean) ** 2 for v in lum) / n
    return mean, var ** 0.5


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 1
    a = Image.open(argv[1]).convert("RGB")
    if len(argv) < 3:
        print(f"图幅 {a.size[0]}x{a.size[1]}")
        print(f"{'区域':<14} {'mean':>8} {'stddev':>8}")
        for name, box in REGIONS.items():
            if box is not None and (box[2] > a.size[0] or box[3] > a.size[1]):
                continue
            mean, sd = region_stats(a, box)
            print(f"{name:<14} {mean:8.2f} {sd:8.2f}")
        return 0

    b = Image.open(argv[2]).convert("RGB")
    if a.size != b.size:
        print(f"尺寸不同：{a.size} vs {b.size}")
        return 1
    pa, pb = list(a.getdata()), list(b.getdata())
    diff = sum(1 for x, y in zip(pa, pb) if x != y)
    print(f"图幅 {a.size[0]}x{a.size[1]}  差异像素 {diff}/{len(pa)} "
          f"= {100.0 * diff / len(pa):.2f}%")
    print(f"{'区域':<14} {'before':>8} {'after':>8} {'Δmean':>8} "
          f"{'sd前':>7} {'sd后':>7} {'Δsd':>7}")
    for name, box in REGIONS.items():
        if box is not None and (box[2] > a.size[0] or box[3] > a.size[1]):
            continue
        ma, sa = region_stats(a, box)
        mb, sb = region_stats(b, box)
        print(f"{name:<14} {ma:8.2f} {mb:8.2f} {mb - ma:+8.2f} "
              f"{sa:7.2f} {sb:7.2f} {sb - sa:+7.2f}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
