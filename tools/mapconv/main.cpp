// mapconv — convert a CSV map directory (from tools/make_*.py or hand-authored)
// into a runtime .rushmap.
//
//   mapconv <in_csv_dir> <out.rushmap>     author source -> v3 map + gates
//   mapconv --verify <in_csv_dir>          structural check only, no output
//   mapconv --preview <in_csv_dir> <out.svg>  deterministic top-down SVG
//
// Layering: tools -> rush::engine only (no direct kvrec include).

import rush.engine.core;

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

bool SameFloat(float a, float b) {
    // Values round-trip as raw IEEE bits, so bit-exact equality is the right
    // test: a rounding difference here means the format loses precision.
    return a == b;
}

bool CompareFloats(const std::vector<float>& a, const std::vector<float>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (!SameFloat(a[i], b[i])) return false;
    }
    return true;
}

// Round-trip gate: what lands on disk must load back identically,段 by 段.
// Anything the file format silently drops or truncates shows up here instead of
// as a weird-looking track.
bool Equivalent(const apex::MapData& a, const apex::MapData& b, std::string& why) {
    // ---- materials ----
    if (a.materials.size() != b.materials.size()) {
        why = "materials count";
        return false;
    }
    for (size_t i = 0; i < a.materials.size(); ++i) {
        const apex::Material& x = a.materials[i];
        const apex::Material& y = b.materials[i];
        if (x.id != y.id || !SameFloat(x.friction, y.friction) ||
            !SameFloat(x.restitution, y.restitution) || !SameFloat(x.altPeriod, y.altPeriod) ||
            x.surface != y.surface) {
            why = "material '" + x.id + "'";
            return false;
        }
        for (int k = 0; k < 4; ++k) {
            if (!SameFloat(x.color[k], y.color[k]) || !SameFloat(x.altColor[k], y.altColor[k])) {
                why = "material '" + x.id + "' colour";
                return false;
            }
        }
    }

    // ---- sections ----
    if (a.sections.size() != b.sections.size()) {
        why = "sections count";
        return false;
    }
    for (size_t i = 0; i < a.sections.size(); ++i) {
        const apex::CrossSection& x = a.sections[i];
        const apex::CrossSection& y = b.sections[i];
        if (x.name != y.name || x.points.size() != y.points.size()) {
            why = "section '" + x.name + "'";
            return false;
        }
        for (size_t k = 0; k < x.points.size(); ++k) {
            if (!SameFloat(x.points[k].lateral, y.points[k].lateral) ||
                !SameFloat(x.points[k].dh, y.points[k].dh) ||
                x.points[k].material != y.points[k].material) {
                why = "section '" + x.name + "' point " + std::to_string(k);
                return false;
            }
        }
    }

    // ---- corridors ----
    if (a.corridors.size() != b.corridors.size()) {
        why = "corridors count";
        return false;
    }
    for (size_t i = 0; i < a.corridors.size(); ++i) {
        const apex::Corridor& x = a.corridors[i];
        const apex::Corridor& y = b.corridors[i];
        if (x.name != y.name || x.closed != y.closed || x.terrainBlend != y.terrainBlend ||
            x.samples.size() != y.samples.size() || x.zones.size() != y.zones.size()) {
            why = "corridor '" + x.name + "' header";
            return false;
        }
        for (size_t k = 0; k < x.samples.size(); ++k) {
            if (!SameFloat(x.samples[k].position.x, y.samples[k].position.x) ||
                !SameFloat(x.samples[k].position.y, y.samples[k].position.y) ||
                !SameFloat(x.samples[k].position.z, y.samples[k].position.z) ||
                x.samples[k].section != y.samples[k].section) {
                why = "corridor '" + x.name + "' sample " + std::to_string(k);
                return false;
            }
        }
        for (size_t k = 0; k < x.zones.size(); ++k) {
            if (x.zones[k].kind != y.zones[k].kind ||
                !SameFloat(x.zones[k].startFrac, y.zones[k].startFrac) ||
                !SameFloat(x.zones[k].endFrac, y.zones[k].endFrac)) {
                why = "corridor '" + x.name + "' zone " + std::to_string(k);
                return false;
            }
        }
    }

    // ---- markings ----
    if (a.markings.size() != b.markings.size()) {
        why = "markings count";
        return false;
    }
    for (size_t i = 0; i < a.markings.size(); ++i) {
        if (a.markings[i].kind != b.markings[i].kind ||
            !SameFloat(a.markings[i].startFrac, b.markings[i].startFrac) ||
            !SameFloat(a.markings[i].endFrac, b.markings[i].endFrac) ||
            !SameFloat(a.markings[i].param0, b.markings[i].param0) ||
            !SameFloat(a.markings[i].param1, b.markings[i].param1)) {
            why = "marking " + std::to_string(i);
            return false;
        }
    }

    // ---- props ----
    if (a.propProtos.size() != b.propProtos.size()) {
        why = "propProtos count";
        return false;
    }
    for (size_t i = 0; i < a.propProtos.size(); ++i) {
        const apex::PropProto& x = a.propProtos[i];
        const apex::PropProto& y = b.propProtos[i];
        if (x.name != y.name || x.builtin != y.builtin ||
            !CompareFloats(x.positions, y.positions) || !CompareFloats(x.normals, y.normals) ||
            !CompareFloats(x.uvs, y.uvs) || x.colors != y.colors || x.indices != y.indices ||
            x.textureBytes != y.textureBytes || x.colliders.size() != y.colliders.size()) {
            why = "propProto '" + x.name + "'";
            return false;
        }
        for (size_t k = 0; k < x.colliders.size(); ++k) {
            if (!SameFloat(x.colliders[k].center.x, y.colliders[k].center.x) ||
                !SameFloat(x.colliders[k].center.y, y.colliders[k].center.y) ||
                !SameFloat(x.colliders[k].center.z, y.colliders[k].center.z) ||
                !SameFloat(x.colliders[k].halfExtents.x, y.colliders[k].halfExtents.x) ||
                !SameFloat(x.colliders[k].halfExtents.y, y.colliders[k].halfExtents.y) ||
                !SameFloat(x.colliders[k].halfExtents.z, y.colliders[k].halfExtents.z)) {
                why = "propProto '" + x.name + "' collider " + std::to_string(k);
                return false;
            }
        }
    }
    if (a.props.size() != b.props.size()) {
        why = "props count";
        return false;
    }
    for (size_t i = 0; i < a.props.size(); ++i) {
        if (a.props[i].proto != b.props[i].proto ||
            !SameFloat(a.props[i].position.x, b.props[i].position.x) ||
            !SameFloat(a.props[i].position.y, b.props[i].position.y) ||
            !SameFloat(a.props[i].position.z, b.props[i].position.z) ||
            !SameFloat(a.props[i].yawDeg, b.props[i].yawDeg) ||
            !SameFloat(a.props[i].scale, b.props[i].scale)) {
            why = "prop instance " + std::to_string(i);
            return false;
        }
    }

    // ---- environment / terrain / v2 mirror ----
    if (a.hasEnvironment != b.hasEnvironment) {
        why = "environment presence";
        return false;
    }
    if (a.hasEnvironment) {
        const apex::Environment& x = a.environment;
        const apex::Environment& y = b.environment;
        if (!SameFloat(x.fogDensity, y.fogDensity) || !SameFloat(x.sunIntensity, y.sunIntensity)) {
            why = "environment scalars";
            return false;
        }
        for (int k = 0; k < 3; ++k) {
            if (!SameFloat(x.skyTop[k], y.skyTop[k]) ||
                !SameFloat(x.skyBottom[k], y.skyBottom[k]) ||
                !SameFloat(x.fogColor[k], y.fogColor[k]) ||
                !SameFloat(x.sunDir[k], y.sunDir[k]) || !SameFloat(x.ambient[k], y.ambient[k])) {
                why = "environment vector " + std::to_string(k);
                return false;
            }
        }
    }
    if (!CompareFloats(a.gridX, b.gridX) || !CompareFloats(a.gridZ, b.gridZ) ||
        !CompareFloats(a.gridY, b.gridY)) {
        why = "terrain grid";
        return false;
    }
    return true;
}

void PrintSummary(const char* in, const char* out, const apex::MapData& map) {
    size_t samples = 0;
    size_t corridorZones = 0;
    for (const apex::Corridor& c : map.corridors) {
        samples += c.samples.size();
        corridorZones += c.zones.size();
    }
    std::printf(
        "mapconv: %s -> %s (%zu corridors/%zu samples, %zu sections, %zu materials, "
        "%zu markings, %zu zones, %zu prop protos, %zu props, %zu terrain posts)\n",
        in, out, map.corridors.size(), samples, map.sections.size(), map.materials.size(),
        map.markings.size(), corridorZones, map.propProtos.size(), map.props.size(),
        map.gridY.size());
}

// 内嵌网格的绕序：闭合网格的有符号体积为负 = 内外翻。这类数据在 headless 里
// 一切正常（射线打得中、碰撞对得上、OBJ 导得出来），只有真机上被背面剔除吃掉，
// 看台/房子变成空壳。所以它在作者源门禁里必须是错误，不是警告。
bool InvertedMesh(const apex::PropProto& proto, double& volume) {
    volume = 0.0;
    const size_t verts = proto.positions.size() / 3;
    if (verts < 4 || proto.indices.size() < 12) return false;
    for (size_t k = 0; k + 2 < proto.indices.size(); k += 3) {
        const size_t ia = proto.indices[k], ib = proto.indices[k + 1], ic = proto.indices[k + 2];
        if (ia >= verts || ib >= verts || ic >= verts) return false;
        const double ax = proto.positions[ia * 3], ay = proto.positions[ia * 3 + 1],
                     az = proto.positions[ia * 3 + 2];
        const double bx = proto.positions[ib * 3], by = proto.positions[ib * 3 + 1],
                     bz = proto.positions[ib * 3 + 2];
        const double cx = proto.positions[ic * 3], cy = proto.positions[ic * 3 + 1],
                     cz = proto.positions[ic * 3 + 2];
        volume += (ax * (by * cz - bz * cy) + ay * (bz * cx - bx * cz) +
                   az * (bx * cy - by * cx)) / 6.0;
    }
    return volume < -1e-3;
}

int Verify(const apex::MapData& map) {
    std::string why;
    if (!apex::ValidateMap(map, why)) {
        std::fprintf(stderr, "mapconv: 结构校验失败: %s\n", why.c_str());
        return 1;
    }
    for (const apex::PropProto& proto : map.propProtos) {
        double volume = 0.0;
        if (InvertedMesh(proto, volume)) {
            std::fprintf(stderr,
                         "mapconv: prop '%s' 的内嵌网格内外翻（有符号体积 %.1f）："
                         "真机上会被背面剔除吃掉，改成外向绕序再烘焙\n",
                         proto.name.c_str(), volume);
            return 1;
        }
    }
    return 0;
}

// ---- 俯视图预览（docs/track-v3.md §9.2）----------------------------------
// 确定性输出：没有时间戳、没有随机数，同一份作者源跑两次字节完全相同，所以它
// 能进目检清单也能进 diff。画的东西：走廊中线、剖面外沿、标线、props，以及
// "某条走廊的中线落进另一条走廊的剖面带里"——这是走廊重叠里唯一真会打架的一种。
struct PreviewReport {
    int samples = 0;
    int overlaps = 0;
    int props = 0;
    int markings = 0;
    float x0 = 1e30f, x1 = -1e30f, z0 = 1e30f, z1 = -1e30f;
};

apex::Vec3 PreviewRight(const apex::CorridorSample& a, const apex::CorridorSample& b) {
    const apex::Vec3 fwd = apex::Normalize(b.position - a.position);
    const apex::Vec3 right = apex::Normalize(apex::Cross(apex::Vec3{0.f, 1.f, 0.f}, fwd));
    return apex::LengthSq(right) > 1e-8f ? right : apex::Vec3{1.f, 0.f, 0.f};
}

// 剖面带的横向区间 [lo, hi]（升序折点的首末 lateral）。左右不对称是常态：
// 上海夹具的 straight_pit 只在负侧裁到 -8.3，正侧仍然铺到 +30.3。
struct PreviewBand {
    float lo = 0.f;
    float hi = 0.f;
};

PreviewBand PreviewBandOf(const apex::MapData& map, int section) {
    PreviewBand band;
    if (section < 0 || static_cast<size_t>(section) >= map.sections.size()) return band;
    const std::vector<apex::ProfilePoint>& pts = map.sections[static_cast<size_t>(section)].points;
    if (pts.empty()) return band;
    band.lo = pts.front().lateral;
    band.hi = pts.back().lateral;
    return band;
}

// 中线落进别的走廊剖面带（并且高度也对得上）→ 两条走廊在这块地方重叠。
int CountButterOverlaps(const apex::MapData& map, PreviewReport& report) {
    int overlaps = 0;
    for (size_t ci = 0; ci < map.corridors.size(); ++ci) {
        const apex::Corridor& a = map.corridors[ci];
        if (a.samples.empty()) continue;
        for (size_t k = 0; k < a.samples.size(); k += 4) {
            const apex::Vec3 p = a.samples[k].position;
            for (size_t cj = 0; cj < map.corridors.size(); ++cj) {
                if (cj == ci) continue;
                const apex::Corridor& b = map.corridors[cj];
                if (b.samples.size() < 2) continue;
                size_t best = 0;
                float bestErr = 1e30f;
                for (size_t m = 0; m < b.samples.size(); ++m) {
                    const float err = apex::LengthSq(b.samples[m].position - p);
                    if (err < bestErr) {
                        bestErr = err;
                        best = m;
                    }
                }
                const size_t next = best + 1 < b.samples.size() ? best + 1 : best;
                const apex::Vec3 right = PreviewRight(b.samples[best], b.samples[next]);
                const float lateral = apex::Dot(p - b.samples[best].position, right);
                const PreviewBand band = PreviewBandOf(map, b.samples[best].section);
                if (lateral >= band.lo && lateral <= band.hi &&
                    std::fabs(p.y - b.samples[best].position.y) < 0.5f) {
                    ++overlaps;
                    report.overlaps = overlaps;
                }
            }
        }
    }
    return overlaps;
}

bool WritePreviewSvg(const apex::MapData& map, const std::string& outPath,
                     PreviewReport& report) {
    CountButterOverlaps(map, report);
    for (const apex::Corridor& c : map.corridors) {
        report.samples += static_cast<int>(c.samples.size());
        for (const apex::CorridorSample& s : c.samples) {
            report.x0 = std::min(report.x0, s.position.x);
            report.x1 = std::max(report.x1, s.position.x);
            report.z0 = std::min(report.z0, s.position.z);
            report.z1 = std::max(report.z1, s.position.z);
        }
    }
    report.props = static_cast<int>(map.props.size());
    report.markings = static_cast<int>(map.markings.size());
    if (report.samples == 0) return false;
    // props 也要算进视野：树/看台常常在走廊外沿之外。
    for (const apex::PropInstance& p : map.props) {
        report.x0 = std::min(report.x0, p.position.x);
        report.x1 = std::max(report.x1, p.position.x);
        report.z0 = std::min(report.z0, p.position.z);
        report.z1 = std::max(report.z1, p.position.z);
    }

    constexpr float kSize = 1400.f;
    constexpr float kMargin = 30.f;
    const float spanX = std::max(report.x1 - report.x0, 1.f);
    const float spanZ = std::max(report.z1 - report.z0, 1.f);
    const float scale = (kSize - 2.f * kMargin) / std::max(spanX, spanZ);
    const float width = spanX * scale + 2.f * kMargin;
    const float height = spanZ * scale + 2.f * kMargin;
    auto px = [&](float x) { return kMargin + (x - report.x0) * scale; };
    // SVG 的 y 轴朝下，世界 z 朝上：翻转一下，俯视图才和作者的心智模型一致。
    auto py = [&](float z) { return height - kMargin - (z - report.z0) * scale; };

    FILE* f = std::fopen(outPath.c_str(), "wb");
    if (!f) return false;
    std::fprintf(f,
                 "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"%.0f\" height=\"%.0f\" "
                 "viewBox=\"0 0 %.0f %.0f\">\n",
                 width, height, width, height);
    std::fprintf(f, "<rect width=\"100%%\" height=\"100%%\" fill=\"#0d1117\"/>\n");
    const char* kColors[] = {"#58a6ff", "#f0883e", "#3fb950", "#db61a2"};
    for (size_t ci = 0; ci < map.corridors.size(); ++ci) {
        const apex::Corridor& c = map.corridors[ci];
        if (c.samples.empty()) continue;
        const char* color = kColors[ci % 4];
        std::string center, edgeA, edgeB;
        char buf[160];
        // 闭环要画到"最后样品 -> samples[0]"这一收尾段上：作者源不重复写首点，
        // 引擎按 closed 隐式闭合，预览要是只画到倒数第二个样品，就正好在起终点
        // 上留一道假缝——看图的人会以为赛道没接上。
        // 闭环要画到 n+1 个顶点（最后一个 = samples[0]），否则收尾段没画出来：
        // 作者源不重复写首点、引擎按 closed 隐式闭合，预览少画这一段就正好在起终点
        // 上留一道假缝——看图的人会以为赛道没接上。
        const size_t ns = c.samples.size();
        const size_t segCount = c.closed ? ns : ns - 1;
        for (size_t k = 0; k <= segCount; ++k) {
            const size_t kAt = (k < ns) ? k : 0;
            size_t kFrom = kAt;
            size_t kNext = kAt + 1;
            if (kNext >= ns) {
                if (c.closed) {
                    kNext = 0;
                } else {
                    kNext = kAt;                       // 开口走廊：用进入它的那一段定方向
                    kFrom = kAt > 0 ? kAt - 1 : kAt;
                }
            }
            const apex::Vec3 p = c.samples[kAt].position;
            const apex::Vec3 right = PreviewRight(c.samples[kFrom], c.samples[kNext]);
            const PreviewBand band = PreviewBandOf(map, c.samples[kAt].section);
            std::snprintf(buf, sizeof(buf), "%.1f,%.1f ", px(p.x), py(p.z));
            center += buf;
            std::snprintf(buf, sizeof(buf), "%.1f,%.1f ", px(p.x + right.x * band.hi),
                          py(p.z + right.z * band.hi));
            edgeA += buf;
            std::snprintf(buf, sizeof(buf), "%.1f,%.1f ", px(p.x + right.x * band.lo),
                          py(p.z + right.z * band.lo));
            edgeB += buf;
        }
        const bool closed = c.closed;
        std::fprintf(f,
                     "<polyline points=\"%s\" fill=\"none\" stroke=\"%s\" stroke-opacity=\"0.35\" "
                     "stroke-width=\"1\" stroke-dasharray=\"6 6\" %s/>\n",
                     edgeA.c_str(), color, closed ? "" : "");
        std::fprintf(f,
                     "<polyline points=\"%s\" fill=\"none\" stroke=\"%s\" stroke-opacity=\"0.35\" "
                     "stroke-width=\"1\" stroke-dasharray=\"6 6\"/>\n",
                     edgeB.c_str(), color);
        std::fprintf(f,
                     "<polyline points=\"%s\" fill=\"none\" stroke=\"%s\" stroke-width=\"2.5\"%s/>\n",
                     center.c_str(), color, closed ? "" : " stroke-dasharray=\"18 8\"");
    }

    // 标线：按走廊 0 的弧长比例放，长度取 param1（米）转像素。
    if (!map.corridors.empty() && map.corridors.front().samples.size() > 1) {
        const apex::Corridor& c = map.corridors.front();
        for (const apex::Marking& m : map.markings) {
            const size_t idx = static_cast<size_t>(
                std::min(static_cast<float>(c.samples.size() - 2),
                         std::max(0.f, m.startFrac * static_cast<float>(c.samples.size() - 1))));
            const apex::Vec3 p = c.samples[idx].position;
            const apex::Vec3 right = PreviewRight(c.samples[idx], c.samples[idx + 1]);
            const float half = 0.5f * std::max(m.param0, 1.f) * scale;
            const float len = std::max(m.param1, 0.5f) * scale;
            std::fprintf(f,
                         "<line x1=\"%.1f\" y1=\"%.1f\" x2=\"%.1f\" y2=\"%.1f\" stroke=\"#e6edf3\" "
                         "stroke-width=\"%.1f\"/>\n",
                         px(p.x - right.x * 0.5f * std::max(m.param0, 1.f)),
                         py(p.z - right.z * 0.5f * std::max(m.param0, 1.f)),
                         px(p.x + right.x * 0.5f * std::max(m.param0, 1.f)),
                         py(p.z + right.z * 0.5f * std::max(m.param0, 1.f)), len);
            (void)half;
        }
    }

    for (const apex::PropInstance& p : map.props) {
        std::fprintf(f,
                     "<circle cx=\"%.1f\" cy=\"%.1f\" r=\"2\" fill=\"#7ee787\" fill-opacity=\"0.8\"/>\n",
                     px(p.position.x), py(p.position.z));
    }

    // 重叠点直接标红：预览的价值就在这一眼。
    for (size_t ci = 0; ci < map.corridors.size(); ++ci) {
        const apex::Corridor& a = map.corridors[ci];
        for (size_t k = 0; k < a.samples.size(); k += 4) {
            const apex::Vec3 p = a.samples[k].position;
            for (size_t cj = 0; cj < map.corridors.size(); ++cj) {
                if (cj == ci) continue;
                const apex::Corridor& b = map.corridors[cj];
                if (b.samples.size() < 2) continue;
                size_t best = 0;
                float bestErr = 1e30f;
                for (size_t m = 0; m < b.samples.size(); ++m) {
                    const float err = apex::LengthSq(b.samples[m].position - p);
                    if (err < bestErr) {
                        bestErr = err;
                        best = m;
                    }
                }
                const size_t next = best + 1 < b.samples.size() ? best + 1 : best;
                const apex::Vec3 right = PreviewRight(b.samples[best], b.samples[next]);
                const float lateral = apex::Dot(p - b.samples[best].position, right);
                const PreviewBand band = PreviewBandOf(map, b.samples[best].section);
                if (lateral >= band.lo && lateral <= band.hi &&
                    std::fabs(p.y - b.samples[best].position.y) < 0.5f) {
                    std::fprintf(f,
                                 "<circle cx=\"%.1f\" cy=\"%.1f\" r=\"3\" fill=\"none\" "
                                 "stroke=\"#f85149\" stroke-width=\"1.5\"/>\n",
                                 px(p.x), py(p.z));
                }
            }
        }
    }
    std::fclose(f);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::strcmp(argv[1], "--verify") == 0) {
        const apex::MapData map = apex::LoadMapFromCsvDir(argv[2]);
        if (!map.ok) {
            std::fprintf(stderr, "mapconv: failed to load CSV map from '%s'\n", argv[2]);
            return 1;
        }
        if (Verify(map) != 0) return 1;
        std::printf("mapconv: '%s' OK\n", argv[2]);
        return 0;
    }

    if (argc == 4 && std::strcmp(argv[1], "--preview") == 0) {
        const apex::MapData map = apex::LoadMapFromCsvDir(argv[2]);
        if (!map.ok) {
            std::fprintf(stderr, "mapconv: failed to load CSV map from '%s'\n", argv[2]);
            return 1;
        }
        if (Verify(map) != 0) return 1;
        PreviewReport report;
        if (!WritePreviewSvg(map, argv[3], report)) {
            std::fprintf(stderr, "mapconv: failed to write '%s'\n", argv[3]);
            return 1;
        }
        std::printf(
            "mapconv: preview '%s' -> '%s' (%d samples, %d props, %d markings, "
            "corridor overlaps: %d)\n",
            argv[2], argv[3], report.samples, report.props, report.markings, report.overlaps);
        return report.overlaps == 0 ? 0 : 1;
    }

    if (argc != 3) {
        std::fprintf(stderr,
                     "usage: mapconv <in_csv_dir> <out.rushmap>\n"
                     "       mapconv --verify <in_csv_dir>\n"
                     "       mapconv --preview <in_csv_dir> <out.svg>\n");
        return 2;
    }

    const std::string inDir = argv[1];
    const std::string outPath = argv[2];

    apex::MapData map = apex::LoadMapFromCsvDir(inDir);
    if (!map.ok) {
        std::fprintf(stderr, "mapconv: failed to load CSV map from '%s'\n", inDir.c_str());
        return 1;
    }
    if (Verify(map) != 0) return 1;

    if (!apex::SaveMapToFile(outPath, map)) {
        std::fprintf(stderr, "mapconv: failed to write '%s'\n", outPath.c_str());
        return 1;
    }
    PrintSummary(inDir.c_str(), outPath.c_str(), map);

    const apex::MapData check = apex::LoadMapFromFile(outPath);
    if (!check.ok) {
        std::fprintf(stderr, "mapconv: round-trip load failed on '%s'\n", outPath.c_str());
        return 1;
    }
    std::string why;
    if (!Equivalent(map, check, why)) {
        std::fprintf(stderr, "mapconv: round-trip mismatch on '%s' (%s)\n", outPath.c_str(),
                     why.c_str());
        return 1;
    }
    return 0;
}
