"""Fixture generator: turn an author-source map's main centreline into a GeoJSON
LineString in lon/lat, so mapimport can be tested as a round trip.

Usage: python tools/make_import_fixture.py assets/maps/shanghai_p0 tools/testdata/shanghai_line.geojson

读的是 v4 作者源的 centerline.csv（x, z, y, corridor, closed, terrain_blend）；v3 的
track.csv 在 P3 之后已经不存在了。
"""
import json
import math
import os
import sys

LON0 = 121.2203
LAT0 = 31.3397
EARTH = 6378137.0


def main():
    src = sys.argv[1] if len(sys.argv) > 1 else "assets/maps/shanghai_p0"
    out = sys.argv[2] if len(sys.argv) > 2 else "tools/testdata/shanghai_line.geojson"
    pts = []
    with open(os.path.join(src, "centerline.csv"), "r", encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            cols = line.split(",")
            if len(cols) >= 4 and cols[3].strip() and cols[3].strip() != "main":
                continue   # 只导主赛道
            x, z = float(cols[0]), float(cols[1])
            pts.append([x, z])
    if not pts:
        raise SystemExit("no main-corridor rows in centerline.csv")
    pts.append(pts[0])   # 闭合

    coords = []
    k = math.pi / 180.0
    for x, z in pts:
        lon = LON0 + x / (EARTH * math.cos(LAT0 * k) * k)
        lat = LAT0 + z / (EARTH * k)
        coords.append([round(lon, 7), round(lat, 7), 0.0])

    doc = {
        "type": "FeatureCollection",
        "features": [
            {
                "type": "Feature",
                "properties": {"name": "import demo centreline"},
                "geometry": {"type": "LineString", "coordinates": coords},
            }
        ],
    }
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, "w", encoding="utf-8", newline="\n") as f:
        json.dump(doc, f, ensure_ascii=False, separators=(",", ":"))
        f.write("\n")
    print(f"wrote {out}: {len(coords)} points")


if __name__ == "__main__":
    main()
