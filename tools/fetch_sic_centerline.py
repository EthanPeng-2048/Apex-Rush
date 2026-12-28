#!/usr/bin/env python3
"""复核（并可在 OSM 更新后重取）上赛中线的来源：tools/data/sic_centerline.geojson。

**已经查过的结论（别再重推一遍）**：这份 geojson 就是 OSM 的完整 way
`156328670`，256 个节点，一个点都没丢 —— 它不是降采样，OSM 上游就只有这么多点
（平均点距约 21 m）。所以"换一版更细的 OSM 数据"这条路是**不存在的**，中线的
几何分辨率到此为止。

这件事的后果写在 docs/lap-sim-trace.md §3.1：T1–T2 蜗牛一带我们的半径比真实大
1.4–1.7 倍，弯心速度高 24 km/h，属于数据分辨率的硬限制，不是模型错。要用更好的
几何只有两条路，都受授权限制：外部权威几何（F1 官方/商业扫描）、或自己按卫星
影像重绘（影像授权）。两条都明确不做。

所以这个脚本现在的用途是**数据可追溯**：

    $env:MIMO_PYTHON tools/fetch_sic_centerline.py --check   # 比对仓库文件与 OSM，漂了就非 0 退出
    $env:MIMO_PYTHON tools/fetch_sic_centerline.py           # 用 OSM 当前数据覆盖（要先确认值得）

数据来源 OSM，ODbL-1.0。
"""

from __future__ import annotations

import argparse
import json
import math
import os
import sys
import urllib.parse
import urllib.request

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_OUT = os.path.join(REPO, "tools", "data", "sic_centerline.geojson")
OVERPASS = "https://overpass-api.de/api/interpreter"

# 上海国际赛车场外接矩形（含缓冲），单位 (south, west, north, east)
SIC_BBOX = (31.320, 121.200, 31.360, 121.245)


def fetch_overpass(bbox) -> dict:
    s, w, n, e = bbox
    query = ('[out:json][timeout:120];'
             f'way["highway"="raceway"]({s},{w},{n},{e});'
             'out geom tags;')
    data = urllib.parse.urlencode({"data": query}).encode()
    req = urllib.request.Request(OVERPASS, data=data,
                                 headers={"User-Agent": "apex-rush-track-import/1.0"})
    with urllib.request.urlopen(req, timeout=180) as r:
        return json.loads(r.read().decode("utf-8"))


def perimeter(coords) -> float:
    """近似周长（米）。只用来挑"最长的那条闭环"，不需要精确。"""
    lat0 = sum(c[1] for c in coords) / len(coords)
    k = math.cos(math.radians(lat0)) * 111320.0
    total = 0.0
    for a, b in zip(coords, coords[1:]):
        total += math.hypot((b[0] - a[0]) * k, (b[1] - a[1]) * 111320.0)
    return total


def is_closed(coords) -> bool:
    return len(coords) > 3 and coords[0] == coords[-1]


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", default=DEFAULT_OUT)
    ap.add_argument("--way-id", type=int, default=0, help="指定 OSM way id（缺省自动挑最长闭环）")
    ap.add_argument("--check", action="store_true",
                    help="只比对，不写文件；仓库文件与 OSM 不一致时非 0 退出")
    args = ap.parse_args()

    data = fetch_overpass(SIC_BBOX)
    ways = [e for e in data.get("elements", []) if e.get("type") == "way" and "geometry" in e]
    if not ways:
        raise SystemExit("Overpass 没返回 raceway。检查网络或 bbox。")

    print(f"Overpass 返回 {len(ways)} 条 highway=raceway：")
    for w in ways:
        g = w["geometry"]
        coords = [(p["lon"], p["lat"]) for p in g]
        tags = w.get("tags", {})
        print(f"  way {w['id']:>10}  {len(g):>4} 节点  周长 {perimeter(coords):>7.1f} m  "
              f"闭环={is_closed(coords)}  name={tags.get('name', '-')!r}  "
              f"area={tags.get('area', '-')}")

    if args.way_id:
        picked = [w for w in ways if w["id"] == args.way_id]
        if not picked:
            raise SystemExit(f"没找到 way {args.way_id}")
    else:
        closed = [w for w in ways if is_closed([(p["lon"], p["lat"]) for p in w["geometry"]])]
        if not closed:
            raise SystemExit("没有闭环 way，无法当中线")
        picked = [max(closed, key=lambda w: perimeter([(p["lon"], p["lat"]) for p in w["geometry"]]))]

    w = picked[0]
    coords = [(p["lon"], p["lat"]) for p in w["geometry"]]
    if is_closed(coords):
        coords = coords[:-1]     # 生成器按闭环处理，重复末点会让首尾多一段
    total = perimeter(coords + [coords[0]])
    print()
    print(f"选中 way {w['id']}：{len(coords)} 个点，周长 {total:.1f} m")

    if args.check:
        if not os.path.exists(args.out):
            raise SystemExit(f"仓库里没有 {args.out}")
        with open(args.out, encoding="utf-8") as f:
            old = json.load(f)
        oldc = old["features"][0]["geometry"]["coordinates"]
        sa = {(round(x, 7), round(y, 7)) for x, y in oldc}
        sb = {(round(x, 7), round(y, 7)) for x, y in coords}
        same = sa == sb
        print(f"仓库 {len(oldc)} 点 / OSM {len(coords)} 点，重合 {len(sa & sb)} 点")
        if same:
            print("[PASS] 中线与 OSM 当前数据逐点一致")
            return 0
        print("[FAIL] 中线与 OSM 当前数据不一致 —— OSM 更新过？"
              "确认后再去掉 --check 重取，并重烧全部 CSV 与 .rushmap")
        return 1

    if os.path.exists(args.out):
        with open(args.out, encoding="utf-8") as f:
            old = json.load(f)
        oldn = len(old["features"][0]["geometry"]["coordinates"])
        print(f"现有 {os.path.relpath(args.out, REPO)}：{oldn} 个点 → 新文件多 {len(coords) - oldn} 个点")

    fc = {
        "type": "FeatureCollection",
        "features": [
            {
                "type": "Feature",
                "properties": {
                    "source": "OpenStreetMap contributors",
                    "license": "ODbL-1.0",
                    "osm_way_id": w["id"],
                    "nodes": len(coords),
                    "approx_perimeter_m": round(total, 1),
                },
                "geometry": {"type": "LineString", "coordinates": coords},
            }
        ],
    }
    os.makedirs(os.path.dirname(args.out), exist_ok=True)
    with open(args.out, "w", encoding="utf-8") as f:
        json.dump(fc, f, ensure_ascii=False)
    print(f"已写入 {args.out}")
    print()
    print("注意：换了中线之后必须重跑 tools/make_shanghai_intl.py 重烧全部 CSV 与 .rushmap，"
          "并复核：圈速窗口、tessellate 三条门禁、prop 摆放、逐点 trace。")
    return 0


if __name__ == "__main__":
    sys.exit(main())
