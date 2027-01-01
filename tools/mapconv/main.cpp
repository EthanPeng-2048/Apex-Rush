// mapconv — convert a CSV map directory (from tools/make_*.py or hand-authored)
// into a runtime .rushmap.
//
//   mapconv <in_csv_dir> <out.rushmap>        author source -> v4 map + gates
//   mapconv --verify <in_csv_dir>            structural check only, no output
//   mapconv --preview <in_csv_dir> <out.svg>  deterministic top-down SVG
//   mapconv --upgrade <v3_dir> <v4_dir>       v3 author source -> v4 author source
//
// Layering: tools -> rush::engine only (no direct kvrec include).

import rush.engine.core;
import rush.engine.track;

#include "upgrade.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <tuple>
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

bool SameParams(const apex::ProfileParams& a, const apex::ProfileParams& b) {
    const float* pa = reinterpret_cast<const float*>(&a);
    const float* pb = reinterpret_cast<const float*>(&b);
    for (int k = 0; k < apex::kProfileParamCount; ++k) {
        if (!SameFloat(pa[k], pb[k])) return false;
    }
    return true;
}

// 点在某条走廊的给定 u 处：参数场 + 带表 ⇒ 横断面（preview / upgrade 共用）。
apex::CrossProfile CrossAt(const apex::Corridor& corridor, const std::vector<apex::BandDef>& bands,
                           float u) {
    return apex::EvaluateProfile(apex::ParamsAtFraction(corridor, u), bands);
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

    // ---- 带表（拓扑契约）----
    if (a.bands.size() != b.bands.size()) {
        why = "bands count";
        return false;
    }
    for (size_t i = 0; i < a.bands.size(); ++i) {
        if (a.bands[i].kind != b.bands[i].kind || a.bands[i].material != b.bands[i].material) {
            why = "band " + std::to_string(i);
            return false;
        }
    }

    // ---- corridors：控制点 + 剖面关键帧 ----
    if (a.corridors.size() != b.corridors.size()) {
        why = "corridors count";
        return false;
    }
    for (size_t i = 0; i < a.corridors.size(); ++i) {
        const apex::Corridor& x = a.corridors[i];
        const apex::Corridor& y = b.corridors[i];
        if (x.name != y.name || x.closed != y.closed || x.terrainBlend != y.terrainBlend ||
            x.points.size() != y.points.size() || x.profile.size() != y.profile.size() ||
            x.zones.size() != y.zones.size()) {
            why = "corridor '" + x.name + "' header";
            return false;
        }
        for (size_t k = 0; k < x.points.size(); ++k) {
            if (!SameFloat(x.points[k].position.x, y.points[k].position.x) ||
                !SameFloat(x.points[k].position.y, y.points[k].position.y) ||
                !SameFloat(x.points[k].position.z, y.points[k].position.z)) {
                why = "corridor '" + x.name + "' point " + std::to_string(k);
                return false;
            }
        }
        for (size_t k = 0; k < x.profile.size(); ++k) {
            if (!SameFloat(x.profile[k].u, y.profile[k].u) ||
                !SameParams(x.profile[k].params, y.profile[k].params)) {
                why = "corridor '" + x.name + "' profile key " + std::to_string(k);
                return false;
            }
        }
        for (size_t k = 0; k < x.zones.size(); ++k) {
            if (x.zones[k].kind != y.zones[k].kind ||
                x.zones[k].material != y.zones[k].material ||
                !SameFloat(x.zones[k].startFrac, y.zones[k].startFrac) ||
                !SameFloat(x.zones[k].endFrac, y.zones[k].endFrac)) {
                why = "corridor '" + x.name + "' zone " + std::to_string(k);
                return false;
            }
        }
    }

    // ---- 墙要素 ----
    if (a.walls.size() != b.walls.size()) {
        why = "walls count";
        return false;
    }
    for (size_t i = 0; i < a.walls.size(); ++i) {
        const apex::WallSegment& x = a.walls[i];
        const apex::WallSegment& y = b.walls[i];
        if (x.corridor != y.corridor || x.side != y.side || x.material != y.material ||
            !SameFloat(x.u0, y.u0) || !SameFloat(x.u1, y.u1) ||
            !SameFloat(x.offset, y.offset) || !SameFloat(x.height, y.height) ||
            !SameFloat(x.thickness, y.thickness)) {
            why = "wall " + std::to_string(i);
            return false;
        }
    }

    // ---- markings（要素表，V4-P2）----
    if (a.markings.size() != b.markings.size()) {
        why = "markings count";
        return false;
    }
    for (size_t i = 0; i < a.markings.size(); ++i) {
        const apex::MarkingSegment& x = a.markings[i];
        const apex::MarkingSegment& y = b.markings[i];
        if (x.corridor != y.corridor || x.kind != y.kind || x.material != y.material ||
            x.material2 != y.material2 || !SameFloat(x.u0, y.u0) || !SameFloat(x.u1, y.u1) ||
            !SameFloat(x.lateral0, y.lateral0) || !SameFloat(x.lateral1, y.lateral1)) {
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
            x.textureBytes != y.textureBytes || x.normalBytes != y.normalBytes ||
            x.armBytes != y.armBytes || x.colliders.size() != y.colliders.size()) {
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

    // ---- environment / terrain ----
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
    size_t points = 0;
    size_t keys = 0;
    size_t corridorZones = 0;
    for (const apex::Corridor& c : map.corridors) {
        points += c.points.size();
        keys += c.profile.size();
        corridorZones += c.zones.size();
    }
    std::printf(
        "mapconv: %s -> %s (%zu corridors/%zu control points, %zu profile keys, %zu bands, "
        "%zu materials, %zu walls, %zu markings, %zu zones, %zu prop protos, %zu props, "
        "%zu terrain posts)\n",
        in, out, map.corridors.size(), points, keys, map.bands.size(), map.materials.size(),
        map.walls.size(), map.markings.size(), corridorZones, map.propProtos.size(),
        map.props.size(), map.gridY.size());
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

// prop 原型必须是**闭合实体**：每条无向边上，两个方向的有向边各出现一次。
//
// 有洞的网格在 headless 里一切正常（碰撞体是手写的 box，射线照样打得中，碰撞
// 门禁全绿），只有真机上从侧面看得见洞——"房子顶棚只能看到一侧、两侧干脆没有"
// 就是这么来的（屋顶两端少了两块山墙三角）。检 dl 用**位置**而不是索引去数边：
// loader 按 (位置, uv, 法线) 去重，同一位置在不同面上本来就是不同索引。
bool MeshEdgeReport(const apex::PropProto& proto, int& openEdges, int& doubledEdges) {
    openEdges = 0;
    doubledEdges = 0;
    const size_t verts = proto.positions.size() / 3;
    if (verts < 4 || proto.indices.size() < 12) return false;
    std::map<std::tuple<long long, long long, long long>, int> ids;
    auto idOf = [&](uint32_t v) {
        const std::tuple<long long, long long, long long> key{
            static_cast<long long>(std::llround(proto.positions[v * 3 + 0] * 10000.0)),
            static_cast<long long>(std::llround(proto.positions[v * 3 + 1] * 10000.0)),
            static_cast<long long>(std::llround(proto.positions[v * 3 + 2] * 10000.0))};
        const auto found = ids.find(key);
        if (found != ids.end()) return found->second;
        const int id = static_cast<int>(ids.size());
        ids.emplace(key, id);
        return id;
    };
    std::map<std::pair<int, int>, int> directed;
    for (size_t k = 0; k + 2 < proto.indices.size(); k += 3) {
        const int i0 = idOf(proto.indices[k]);
        const int i1 = idOf(proto.indices[k + 1]);
        const int i2 = idOf(proto.indices[k + 2]);
        const int tri[3] = {i0, i1, i2};
        for (int e = 0; e < 3; ++e) {
            if (tri[e] == tri[(e + 1) % 3]) continue;   // 退化边
            ++directed[{tri[e], tri[(e + 1) % 3]}];
        }
    }
    // 一条无向边上，两个方向的用量必须相等。闭合实体里这条恒成立（每个面贡献
    // 一次），拼在一起的多个实体也一样（相邻盒子的公共边两侧各用一次）——只有
    // "有洞"或"某面绕序反了"才会出现 1 对 0 或 2 对 1。
    doubledEdges = 0;
    for (const auto& [edge, count] : directed) {
        const auto rev = directed.find({edge.second, edge.first});
        const int back = rev == directed.end() ? 0 : rev->second;
        if (count == back) continue;
        doubledEdges += count > back ? count - back : back - count;
        if (back == 0) ++openEdges;
    }
    return true;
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
        int openEdges = 0, doubledEdges = 0;
        // 参考基准：早期这道检查是硬错，因为道具单面绘制、开口等于"看得见的洞"。
        // v3.0.1 起道具按**双面**绘制（track/geometry.cpp 的 Draw::twoSided），开口
        // 看到的是壳的内壁而不是天，所以这里降为提示——但仍然打印计数，不许静默。
        if (MeshEdgeReport(proto, openEdges, doubledEdges) && openEdges > 0) {
            std::fprintf(stderr,
                         "mapconv: 提示 prop '%s' 有 %d 条开放边（薄壳自由边；道具双面绘制，"
                         "不判失败）\n",
                         proto.name.c_str(), openEdges);
        }
        if (doubledEdges > 0) {
            // 两个方向都存在但不平衡 = 三个以上的面共用一条边（隔板立在地板上、
            // 细节件贴在大墙面上这类 T 型接缝）。这**不是洞**：面是盖满的，只是不
            // 是流形。原来和"开放边"一起当硬错，结果把正常资产也挡在门外
            // （实测外包的 15 栋建筑开放边全为 0，却因为这条路被整图拒绝）。
            std::fprintf(stderr,
                         "mapconv: 提示 prop '%s' 有 %d 条非流形边（三个面以上共用，"
                         "T 型接缝；不是缺口，仅提示）\n",
                         proto.name.c_str(), doubledEdges);
        }
    }
    // 墙必须整体待在平台外沿之外（docs/track-v4.md §4.3）：墙不在剖面里，所以
    // 它只能靠 offset ≥ 0 和"平台外沿"这个几何量对齐。这里把两条都钉住。
    const std::vector<apex::BandDef>& bands = apex::BandTable(map);
    for (size_t wi = 0; wi < map.walls.size(); ++wi) {
        const apex::WallSegment& w = map.walls[wi];
        const apex::Corridor& c = map.corridors[static_cast<size_t>(w.corridor)];
        for (int i = 0; i <= 8; ++i) {
            const float t = static_cast<float>(i) / 8.f;
            const float u = apex::Lerp(w.u0, w.u1, t);
            const apex::CrossProfile cp = CrossAt(c, bands, u);
            if (!cp.valid) {
                std::fprintf(stderr, "mapconv: walls[%zu]: 走廊 '%s' 在 u=%.4f 处的剖面无效\n", wi,
                             c.name.c_str(), u);
                return 1;
            }
            // Asymmetric hairpins have different left and right half-widths.
            // Test each wall against its own asphalt edge, including both sides
            // of a paired wall. Use the same offset curve as WallStrip::OffsetAt.
            const float offset = apex::Lerp(w.offset, w.offsetEnd, t * t * (3.f - 2.f * t));
            for (const bool left : {true, false}) {
                if (w.side == (left ? apex::WallSide::Right : apex::WallSide::Left)) continue;
                const float inner = (left ? -cp.lateral[0] : cp.lateral[apex::kBandBoundaryCount - 1]) + offset;
                const float road = left ? -cp.lateral[4] : cp.lateral[6];
                if (inner + 1e-3f < road) {
                    std::fprintf(stderr, "mapconv: walls[%zu] %s u=%.4f: wall %.2f m inside road %.2f m\n",
                                 wi, left ? "left" : "right", u, inner, road);
                    return 1;
                }
            }
        }
    }
    return 0;
}

// ---- 俯视图预览（docs/track-v4.md §6）------------------------------------
// 确定性输出：没有时间戳、没有随机数，同一份作者源跑两次字节完全相同，所以它
// 能进目检清单也能进 diff。画的东西：走廊中线、平台两条外沿、墙、标线、props，
// 以及"某条走廊的中线落进另一条走廊的平台里"——这是走廊重叠里唯一真会打架的一种。
struct PreviewReport {
    int samples = 0;
    int overlaps = 0;
    int props = 0;
    int markings = 0;
    int walls = 0;
    float x0 = 1e30f, x1 = -1e30f, z0 = 1e30f, z1 = -1e30f;
};

apex::Vec3 PreviewRight(const apex::Vec3& a, const apex::Vec3& b) {
    const apex::Vec3 fwd = apex::Normalize(b - a);
    const apex::Vec3 right = apex::Normalize(apex::Cross(apex::Vec3{0.f, 1.f, 0.f}, fwd));
    return apex::LengthSq(right) > 1e-8f ? right : apex::Vec3{1.f, 0.f, 0.f};
}

// 把 keyframe 化的剖面展开成逐折点的平台外沿（预览是俯视图，只需要横向范围）。
std::vector<float> SampleFractions(const apex::Corridor& c) {
    return apex::KnotFractions(c);
}

int CountOverlaps(const apex::MapData& map, PreviewReport& report) {
    const std::vector<apex::BandDef>& bands = apex::BandTable(map);
    // 每条走廊的折点弧长比例各算一份：下标是**各自**走廊的折点下标，拿 A 的
    // 比例去查 B 的折点会把剖面读到错的位置（假装出重叠或漏掉真重叠）。
    std::vector<std::vector<float>> fracs(map.corridors.size());
    for (size_t c = 0; c < map.corridors.size(); ++c) {
        fracs[c] = SampleFractions(map.corridors[c]);
    }
    int overlaps = 0;
    for (size_t ci = 0; ci < map.corridors.size(); ++ci) {
        const apex::Corridor& a = map.corridors[ci];
        if (a.points.empty()) continue;
        for (size_t k = 0; k < a.points.size(); k += 4) {
            const apex::Vec3 p = a.points[k].position;
            for (size_t cj = 0; cj < map.corridors.size(); ++cj) {
                if (cj == ci) continue;
                const apex::Corridor& b = map.corridors[cj];
                if (b.points.size() < 2) continue;
                const std::vector<float>& frac = fracs[cj];
                size_t best = 0;
                float bestErr = 1e30f;
                for (size_t m = 0; m < b.points.size(); ++m) {
                    const float err = apex::LengthSq(b.points[m].position - p);
                    if (err < bestErr) {
                        bestErr = err;
                        best = m;
                    }
                }
                const apex::CrossProfile cp = CrossAt(b, bands, frac[best]);
                const apex::Vec3 toNext =
                    b.points[(best + 1) % b.points.size()].position - b.points[best].position;
                const apex::Vec3 right = PreviewRight(b.points[best].position,
                                                      b.points[best].position + toNext);
                const float lateral =
                    apex::Dot(p - b.points[best].position, right);
                if (lateral >= cp.lateral[0] && lateral <= cp.lateral[apex::kBandBoundaryCount - 1] &&
                    std::fabs(p.y - b.points[best].position.y) < 0.5f) {
                    if (overlaps == 0) {
                        std::fprintf(stderr,
                                     "mapconv: 第一处重叠：走廊 %zu('%.*s') 的折点 %zu (%.1f, %.1f) "
                                     "落在走廊 %zu('%.*s') 的平台里（lateral %.2f，平台 [%.2f, %.2f]）\n",
                                     ci, static_cast<int>(a.name.size()), a.name.c_str(), k, p.x,
                                     p.z, cj, static_cast<int>(b.name.size()), b.name.c_str(),
                                     lateral, cp.lateral[0],
                                     cp.lateral[apex::kBandBoundaryCount - 1]);
                    }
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
    const std::vector<apex::BandDef>& bands = apex::BandTable(map);
    CountOverlaps(map, report);
    for (const apex::Corridor& c : map.corridors) {
        report.samples += static_cast<int>(c.points.size());
        for (const apex::CorridorPoint& s : c.points) {
            report.x0 = std::min(report.x0, s.position.x);
            report.x1 = std::max(report.x1, s.position.x);
            report.z0 = std::min(report.z0, s.position.z);
            report.z1 = std::max(report.z1, s.position.z);
        }
    }
    report.props = static_cast<int>(map.props.size());
    report.markings = static_cast<int>(map.markings.size());
    report.walls = static_cast<int>(map.walls.size());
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
        if (c.points.empty()) continue;
        const std::vector<float> frac = SampleFractions(c);
        const char* color = kColors[ci % 4];
        std::string center, edgeA, edgeB;
        char buf[160];
        // 闭环要画到 n+1 个顶点（最后一个 = 首点），否则收尾段没画出来：作者源不
        // 重复写首点、引擎按 closed 隐式闭合，预览少画这一段就正好在起终点上留
        // 一道假缝——看图的人会以为赛道没接上。
        const size_t ns = c.points.size();
        const size_t segCount = c.closed ? ns : ns - 1;
        for (size_t k = 0; k <= segCount; ++k) {
            const size_t kAt = (k < ns) ? k : 0;
            const apex::CrossProfile cp = CrossAt(c, bands, frac[kAt]);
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
            const apex::Vec3 right =
                PreviewRight(c.points[kFrom].position, c.points[kNext].position);
            const apex::Vec3 p = c.points[kAt].position;
            const float hi = cp.lateral[apex::kBandBoundaryCount - 1];
            const float lo = cp.lateral[0];
            std::snprintf(buf, sizeof(buf), "%.1f,%.1f ", px(p.x), py(p.z));
            center += buf;
            std::snprintf(buf, sizeof(buf), "%.1f,%.1f ", px(p.x + right.x * hi),
                          py(p.z + right.z * hi));
            edgeA += buf;
            std::snprintf(buf, sizeof(buf), "%.1f,%.1f ", px(p.x + right.x * lo),
                          py(p.z + right.z * lo));
            edgeB += buf;
        }
        std::fprintf(f,
                     "<polyline points=\"%s\" fill=\"none\" stroke=\"%s\" stroke-opacity=\"0.35\" "
                     "stroke-width=\"1\" stroke-dasharray=\"6 6\"/>\n",
                     edgeA.c_str(), color);
        std::fprintf(f,
                     "<polyline points=\"%s\" fill=\"none\" stroke=\"%s\" stroke-opacity=\"0.35\" "
                     "stroke-width=\"1\" stroke-dasharray=\"6 6\"/>\n",
                     edgeB.c_str(), color);
        std::fprintf(f,
                     "<polyline points=\"%s\" fill=\"none\" stroke=\"%s\" stroke-width=\"2.5\"%s/>\n",
                     center.c_str(), color, c.closed ? "" : " stroke-dasharray=\"18 8\"");
    }

    // ---- 细分误差着色（V4-P3）----
    // 读的是引擎自己那份细分结果（Track::BuildTessellation → Cells()），所以
    // "预览说够"和"真机说够"是同一个答案，不是另写一套估算。
    // 着色量取**该段需要切几片**（sliceCount）：1 片 = 这一段的四角本来就共面；
    // 片数越大，这一段的路面/倾角/带宽变化越急，也就是真机上最容易看出折痕的位置。
    {
        apex::Track tess;
        tess.BuildTessellation(map);
        const size_t nc = map.corridors.size();
        std::vector<std::vector<int>> segSlices(nc);
        std::vector<std::vector<float>> segTwist(nc);
        for (size_t ci = 0; ci < nc; ++ci) {
            const size_t n = tess.CorridorAt(static_cast<int>(ci)).samples.size();
            segSlices[ci].assign(n, 0);
            segTwist[ci].assign(n, 0.f);
        }
        int maxSlices = 0;
        int hotSegments = 0;
        for (const apex::TrackCell& cell : tess.Cells()) {
            if (cell.corridor < 0 || static_cast<size_t>(cell.corridor) >= nc) continue;
            const size_t n = segSlices[static_cast<size_t>(cell.corridor)].size();
            if (cell.segment >= n) continue;
            auto& slices = segSlices[static_cast<size_t>(cell.corridor)][cell.segment];
            auto& twist = segTwist[static_cast<size_t>(cell.corridor)][cell.segment];
            slices = std::max(slices, cell.sliceCount);
            twist = std::max(twist, cell.twist);
            maxSlices = std::max(maxSlices, cell.sliceCount);
        }
        auto heatColor = [](int slices) -> const char* {
            if (slices <= 1) return "#3fb950";   // 共面，一片就够
            if (slices <= 3) return "#d29922";
            if (slices <= 8) return "#f0883e";
            return "#f85149";                    // 急变段：这里最容易出折痕
        };
        for (size_t ci = 0; ci < nc; ++ci) {
            const apex::TrackCorridor& c = tess.CorridorAt(static_cast<int>(ci));
            const size_t n = c.samples.size();
            if (n < 2) continue;
            std::string run;
            int runSlices = -1;
            auto flush = [&]() {
                if (run.empty()) return;
                std::fprintf(f,
                             "<polyline points=\"%s\" fill=\"none\" stroke=\"%s\" "
                             "stroke-width=\"3\" stroke-opacity=\"0.9\"/>\n",
                             run.c_str(), heatColor(runSlices));
                run.clear();
            };
            const size_t segCount = c.closed ? n : n - 1;
            for (size_t k = 0; k < segCount; ++k) {
                const size_t j = (k + 1 < n) ? k + 1 : 0;
                const int slices = segSlices[ci][k];
                if (slices > 3) ++hotSegments;
                const apex::Vec3& a = c.samples[k].position;
                const apex::Vec3& b = c.samples[j].position;
                const int bucket = slices <= 1 ? 1 : (slices <= 3 ? 3 : (slices <= 8 ? 8 : 99));
                if (bucket != runSlices) {
                    flush();
                    runSlices = bucket;
                    char seg[96];
                    std::snprintf(seg, sizeof(seg), "%.1f,%.1f ", px(a.x), py(a.z));
                    run += seg;
                }
                char seg[96];
                std::snprintf(seg, sizeof(seg), "%.1f,%.1f ", px(b.x), py(b.z));
                run += seg;
            }
            flush();
        }
        std::fprintf(stderr,
                     "mapconv: 细分着色：最多 %d 片/格，%d 个样品段需要 >3 片"
                     "（绿=1 片，黄≤3，橙≤8，红>8）\n",
                     maxSlices, hotSegments);
    }

    // 墙：要素区间按弧长比例落点，画成一小段横向粗线。
    for (const apex::WallSegment& w : map.walls) {
        const apex::Corridor& c = map.corridors[static_cast<size_t>(w.corridor)];
        if (c.points.empty()) continue;
        const std::vector<float> frac = SampleFractions(c);
        std::string pts;
        for (size_t k = 0; k < c.points.size(); ++k) {
            if (frac[k] + 1e-6f < w.u0 || frac[k] - 1e-6f > w.u1) continue;
            const apex::CrossProfile cp = CrossAt(c, bands, frac[k]);
            const apex::Vec3 toNext =
                c.points[(k + 1) % c.points.size()].position - c.points[k].position;
            const apex::Vec3 right =
                PreviewRight(c.points[k].position, c.points[k].position + toNext);
            auto emit = [&](bool left) {
                const float lat = left ? cp.lateral[0] - w.offset
                                       : cp.lateral[apex::kBandBoundaryCount - 1] + w.offset;
                char b2[160];
                std::snprintf(b2, sizeof(b2), "%.1f,%.1f ",
                              px(c.points[k].position.x + right.x * lat),
                              py(c.points[k].position.z + right.z * lat));
                pts += b2;
            };
            if (w.side != apex::WallSide::Right) emit(true);
            if (w.side != apex::WallSide::Left) emit(false);
        }
        if (!pts.empty()) {
            std::fprintf(f,
                         "<polyline points=\"%s\" fill=\"none\" stroke=\"#f85149\" "
                         "stroke-width=\"1.5\" stroke-opacity=\"0.9\"/>\n",
                         pts.c_str());
        }
    }

    // 标线：要素表（V4-P2）——画在走廊的 u0 处，长度按横向范围换算成线宽。
    for (const apex::MarkingSegment& m : map.markings) {
        if (m.corridor < 0 ||
            static_cast<size_t>(m.corridor) >= map.corridors.size()) {
            continue;
        }
        const apex::Corridor& c = map.corridors[static_cast<size_t>(m.corridor)];
        if (c.points.size() < 2) continue;
        const std::vector<float> frac = SampleFractions(c);
        size_t idx = 0;
        for (size_t k = 0; k < frac.size(); ++k) {
            if (frac[k] <= apex::Clampf(m.u0, 0.f, 1.f)) idx = k;
        }
        const size_t next = (idx + 1) % c.points.size();
        const apex::Vec3 p = c.points[idx].position;
        const apex::Vec3 right = PreviewRight(p, c.points[next].position);
        const float mid = 0.5f * (m.lateral0 + m.lateral1);
        const float half = 0.5f * std::fabs(m.lateral1 - m.lateral0);
        std::fprintf(f,
                     "<line x1=\"%.1f\" y1=\"%.1f\" x2=\"%.1f\" y2=\"%.1f\" "
                     "stroke=\"#e6edf3\" stroke-opacity=\"0.85\" stroke-width=\"%.1f\"/>\n",
                     px(p.x + right.x * (mid - half)), py(p.z + right.z * (mid - half)),
                     px(p.x + right.x * (mid + half)), py(p.z + right.z * (mid + half)),
                     std::max(2.0f * half * scale, 2.f));
    }

    for (const apex::PropInstance& p : map.props) {
        std::fprintf(f,
                     "<circle cx=\"%.1f\" cy=\"%.1f\" r=\"2\" fill=\"#7ee787\" fill-opacity=\"0.8\"/>\n",
                     px(p.position.x), py(p.position.z));
    }

    // 重叠点直接标红：预览的价值就在这一眼。
    {
        const std::vector<apex::BandDef>& bandsRef = apex::BandTable(map);
        for (size_t ci = 0; ci < map.corridors.size(); ++ci) {
            const apex::Corridor& a = map.corridors[ci];
            const std::vector<float> fracA = SampleFractions(a);
            for (size_t k = 0; k < a.points.size(); k += 4) {
                const apex::Vec3 p = a.points[k].position;
                for (size_t cj = 0; cj < map.corridors.size(); ++cj) {
                    if (cj == ci) continue;
                    const apex::Corridor& b = map.corridors[cj];
                    if (b.points.size() < 2) continue;
                    const std::vector<float> fracB = SampleFractions(b);
                    size_t best = 0;
                    float bestErr = 1e30f;
                    for (size_t m = 0; m < b.points.size(); ++m) {
                        const float err = apex::LengthSq(b.points[m].position - p);
                        if (err < bestErr) {
                            bestErr = err;
                            best = m;
                        }
                    }
                    const apex::CrossProfile cp = CrossAt(b, bandsRef, fracB[best]);
                    const apex::Vec3 toNext =
                        b.points[(best + 1) % b.points.size()].position - b.points[best].position;
                    const apex::Vec3 right =
                        PreviewRight(b.points[best].position, b.points[best].position + toNext);
                    const float lateral = apex::Dot(p - b.points[best].position, right);
                    if (lateral >= cp.lateral[0] &&
                        lateral <= cp.lateral[apex::kBandBoundaryCount - 1] &&
                        std::fabs(p.y - b.points[best].position.y) < 0.5f) {
                        std::fprintf(f,
                                     "<circle cx=\"%.1f\" cy=\"%.1f\" r=\"3\" fill=\"none\" "
                                     "stroke=\"#f85149\" stroke-width=\"1.5\"/>\n",
                                     px(p.x), py(p.z));
                    }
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
            "mapconv: preview '%s' -> '%s' (%d control points, %d props, %d markings, %d walls, "
            "corridor overlaps: %d)\n",
            argv[2], argv[3], report.samples, report.props, report.markings, report.walls,
            report.overlaps);
        return report.overlaps == 0 ? 0 : 1;
    }

    if (argc == 4 && std::strcmp(argv[1], "--upgrade") == 0) {
        return UpgradeV3ToV4(argv[2], argv[3]);
    }

    if (argc != 3) {
        std::fprintf(stderr,
                     "usage: mapconv <in_csv_dir> <out.rushmap>\n"
                     "       mapconv --verify <in_csv_dir>\n"
                     "       mapconv --preview <in_csv_dir> <out.svg>\n"
                     "       mapconv --upgrade <v3_csv_dir> <v4_csv_dir>\n");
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
