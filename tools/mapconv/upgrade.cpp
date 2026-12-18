// mapconv --upgrade：v3 作者源 → v4 作者源。规则与阈值见 docs/track-v4.md §5。

import rush.engine.core;
import rush.engine.track;

#include "upgrade.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

// 拟合残差阈值（米）：主赛道要严（真机症状全长在主赛道上），支路的折线常常
// 是手写的过渡形状，允许大一些但必须打出来让人复核。
constexpr float kMainResidualLimit = 0.05f;
constexpr float kOtherResidualLimit = 0.25f;

// ---------------- CSV 读写 ----------------
std::vector<std::string> SplitCsv(const std::string& line) {
    std::vector<std::string> out;
    std::string field;
    for (size_t i = 0; i <= line.size(); ++i) {
        if (i == line.size() || line[i] == ',') {
            const size_t b = field.find_first_not_of(" \t\r\n");
            const size_t e = field.find_last_not_of(" \t\r\n");
            out.push_back(b == std::string::npos ? "" : field.substr(b, e - b + 1));
            field.clear();
        } else {
            field.push_back(line[i]);
        }
    }
    return out;
}

bool IsCommentOrEmpty(const std::string& line) {
    for (char c : line) {
        if (c == '#') return true;
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') return false;
    }
    return true;
}

std::vector<std::vector<std::string>> ReadRows(const fs::path& path) {
    std::vector<std::vector<std::string>> rows;
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line)) {
        if (IsCommentOrEmpty(line)) continue;
        rows.push_back(SplitCsv(line));
    }
    return rows;
}

// 参数按 1e-4 吸附：作者源要能读、diff 要能看，噪声位不该进文件。
float Snap(float v, float step) { return std::round(v / step) * step; }

// ---------------- v3 作者源 ----------------
struct V3Point {
    float lateral = 0.f;
    float dh = 0.f;
    std::string material;
};

struct V3Section {
    std::string name;
    std::vector<V3Point> points;   // lateral 升序
};

struct V3Knot {
    float x = 0.f, z = 0.f, y = 0.f;
    std::string section;
};

struct V3Corridor {
    std::string name;
    std::vector<V3Knot> knots;
    bool closed = true;
    bool terrainBlend = true;
};

struct V3Map {
    std::vector<V3Section> sections;
    std::vector<V3Corridor> corridors;
    bool ok = false;
};

V3Map LoadV3(const fs::path& dir) {
    V3Map map;
    std::map<std::string, int> sectionIndex;
    for (const auto& f : ReadRows(dir / "sections.csv")) {
        if (f.size() < 4) continue;
        auto it = sectionIndex.find(f[0]);
        if (it == sectionIndex.end()) {
            V3Section s;
            s.name = f[0];
            sectionIndex[f[0]] = static_cast<int>(map.sections.size());
            map.sections.push_back(s);
            it = sectionIndex.find(f[0]);
        }
        V3Point p;
        p.lateral = std::stof(f[1]);
        p.dh = std::stof(f[2]);
        p.material = f[3];
        map.sections[static_cast<size_t>(it->second)].points.push_back(p);
    }
    for (V3Section& s : map.sections) {
        std::sort(s.points.begin(), s.points.end(),
                  [](const V3Point& a, const V3Point& b) { return a.lateral < b.lateral; });
    }
    if (map.sections.empty()) return map;

    std::map<std::string, int> corridorIndex;
    for (const auto& f : ReadRows(dir / "track.csv")) {
        if (f.size() < 4) continue;
        const std::string corridorName = f.size() >= 5 && !f[4].empty() ? f[4] : "main";
        auto it = corridorIndex.find(corridorName);
        if (it == corridorIndex.end()) {
            V3Corridor c;
            c.name = corridorName;
            if (f.size() >= 6 && !f[5].empty()) c.closed = std::stof(f[5]) != 0.f;
            if (f.size() >= 7 && !f[6].empty()) c.terrainBlend = std::stof(f[6]) != 0.f;
            corridorIndex[corridorName] = static_cast<int>(map.corridors.size());
            map.corridors.push_back(c);
            it = corridorIndex.find(corridorName);
        }
        V3Knot k;
        k.x = std::stof(f[0]);
        k.z = std::stof(f[1]);
        k.y = std::stof(f[2]);
        k.section = f[3];
        map.corridors[static_cast<size_t>(it->second)].knots.push_back(k);
    }
    if (map.corridors.empty()) return map;
    if (map.corridors.front().name != "main") {
        std::fprintf(stderr, "upgrade: track.csv 的 corridors[0] 不是 main\n");
        return map;
    }
    map.ok = true;
    return map;
}

// ---------------- 折线 ↔ 参数（拟合） ----------------
struct Fitted {
    apex::ProfileParams params;
    bool wall[2] = {false, false};        // [0] = 左（-lateral），[1] = 右（+lateral）
    float wallThickness[2] = {0.f, 0.f};
    std::string wallMaterial[2];
    std::string runoffMaterial[4];        // [0]=左内 [1]=左外 [2]=右内 [3]=右外
    float maxDhError = 0.f;               // 与 v3 折线的最大高差偏差（米）
    float worstLat = 0.f;
};

// 折线上某个横向偏移处的 dh 与所在段的材质（越界取端点值）。
float DhAt(const V3Section& s, float lateral) {
    if (s.points.empty()) return 0.f;
    if (lateral <= s.points.front().lateral) return s.points.front().dh;
    for (size_t k = 0; k + 1 < s.points.size(); ++k) {
        if (lateral <= s.points[k + 1].lateral) {
            const float span = s.points[k + 1].lateral - s.points[k].lateral;
            const float t = span > 1e-6f ? (lateral - s.points[k].lateral) / span : 0.f;
            return s.points[k].dh + (s.points[k + 1].dh - s.points[k].dh) * t;
        }
    }
    return s.points.back().dh;
}

// 从 lat 往外（dir=+1 向右，-1 向左）走的第一段。起点正好落在折点上时：
// 向右取"以该折点为左端"的那一段，向左取"以该折点为右端"的那一段。
int SegmentOutward(const V3Section& s, float lat, float dir) {
    const int last = static_cast<int>(s.points.size()) - 1;
    for (int k = 0; k <= last; ++k) {
        if (std::fabs(s.points[static_cast<size_t>(k)].lateral - lat) <= 1e-4f) {
            return dir > 0.f ? std::min(k, last - 1) : k - 1;
        }
    }
    for (int k = 0; k < last; ++k) {
        if (lat > s.points[static_cast<size_t>(k)].lateral &&
            lat < s.points[static_cast<size_t>(k) + 1].lateral) {
            return k;
        }
    }
    return -1;
}

// 从 startLat 往外走（dir=+1 向右，-1 向左），统计缓冲带与墙。
struct SideWalk {
    float innerWidth = 0.f;
    float outerWidth = 0.f;
    std::string innerMat, outerMat;
    float outerLat = 0.f;
    float outerDh = 0.f;
    float innerDh = 0.f;   // 内外缓冲交界处的高度（外段从这里接下去）
    bool hasWall = false;
    float wallThickness = 0.f;
    std::string wallMat;
};

SideWalk WalkOutward(const V3Section& s, float startLat, float startDh, float dir) {
    SideWalk walk;
    walk.outerLat = startLat;
    walk.outerDh = startDh;
    walk.innerDh = startDh;
    int k = SegmentOutward(s, startLat, dir);
    while (k >= 0 && k + 1 < static_cast<int>(s.points.size())) {
        const V3Point& a = s.points[static_cast<size_t>(k)];
        const V3Point& b = s.points[static_cast<size_t>(k) + 1];
        const float width = std::fabs(b.lateral - a.lateral);
        if (a.material == "wall") {
            walk.hasWall = true;
            walk.wallThickness = width;
            walk.wallMat = a.material;
            break;
        }
        if (walk.innerMat.empty()) {
            walk.innerMat = a.material;
            walk.innerWidth = width;
        } else if (walk.outerMat.empty() && a.material != walk.innerMat) {
            walk.outerMat = a.material;
            walk.outerWidth = width;
            // 交界处高度：向右走是 a 端（内侧），向左走是 b 端（内侧）。
            walk.innerDh = dir > 0.f ? a.dh : b.dh;
        } else if (walk.outerMat.empty()) {
            walk.innerWidth += width;   // 同材质的第二段并进内侧
        } else {
            walk.outerWidth += width;   // 第三种材质：并进外侧，偏差由残差报告
        }
        // 外沿在最外那一段的"外端"：向右走是 b，向左走是 a。
        if (dir > 0.f) {
            walk.outerLat = b.lateral;
            walk.outerDh = b.dh;
            k += 1;
        } else {
            walk.outerLat = a.lateral;
            walk.outerDh = a.dh;
            k -= 1;
        }
    }
    return walk;
}

// 一条具名断面折线 → 一组参数场参数。表达不了的部分不在这里妥协：
// 拟合残差（maxDhError）如实返回，由调用方决定是否失败。
bool FitSection(const V3Section& s, Fitted& out, std::string& err) {
    if (s.points.size() < 4) {
        err = "sections['" + s.name + "']: 折点太少";
        return false;
    }
    // 中线基准：最靠近 lateral=0 的折点（v3 的约定是它恒为 0）。
    float centerDh = s.points.front().dh;
    float bestDist = 1e30f;
    for (const V3Point& p : s.points) {
        if (std::fabs(p.lateral) < bestDist) {
            bestDist = std::fabs(p.lateral);
            centerDh = p.dh;
        }
    }

    // 沥青段必须是一条连续区间并跨过中线。
    int aStart = -1, aEnd = -1;
    for (size_t k = 0; k + 1 < s.points.size(); ++k) {
        if (s.points[k].material != "asphalt") continue;
        if (aStart < 0) aStart = static_cast<int>(k);
        aEnd = static_cast<int>(k);
    }
    if (aStart < 0) {
        err = "sections['" + s.name + "']: 没有沥青段";
        return false;
    }
    const float hwL = -s.points[static_cast<size_t>(aStart)].lateral;
    const float hwR = s.points[static_cast<size_t>(aEnd) + 1].lateral;
    if (!(hwL > 0.5f) || !(hwR > 0.5f)) {
        err = "sections['" + s.name + "']: 沥青半宽非正";
        return false;
    }

    // 边线宽：两侧取平均（线是画上去的，模型里只有一条宽度）。边线外沿按**实测
    // 折点**算，不用平均值——不然往外走的第一步就会踩进别的带里。
    float lineOuterR = hwR;
    float lineOuterL = -hwL;
    if (aEnd + 2 < static_cast<int>(s.points.size()) &&
        s.points[static_cast<size_t>(aEnd) + 1].material == "line") {
        lineOuterR = s.points[static_cast<size_t>(aEnd) + 2].lateral;
    }
    if (aStart >= 1 && s.points[static_cast<size_t>(aStart) - 1].material == "line") {
        lineOuterL = s.points[static_cast<size_t>(aStart) - 1].lateral;
    }
    const float lineWidthR = lineOuterR - hwR;
    const float lineWidthL = -hwL - lineOuterL;
    float lineSum = 0.f;
    int lineCount = 0;
    if (lineWidthR > 1e-4f) {
        lineSum += lineWidthR;
        ++lineCount;
    }
    if (lineWidthL > 1e-4f) {
        lineSum += lineWidthL;
        ++lineCount;
    }

    // 路拱与倾角：用沥青两边的实测高差解 2x2。
    const float dhL = DhAt(s, -hwL) - centerDh;
    const float dhR = DhAt(s, hwR) - centerDh;
    const float slope = (dhL - dhR) / (hwL + hwR);          // 倾角正切（+lateral 侧下沉）
    float camber = -dhR - slope * hwR;

    apex::ProfileParams p;
    p.halfWidthL = Snap(hwL, 1e-4f);
    p.halfWidthR = Snap(hwR, 1e-4f);
    p.lineWidth = Snap(lineCount > 0 ? lineSum / static_cast<float>(lineCount) : 0.f, 1e-4f);
    p.camber = Snap(std::max(camber, 0.f), 1e-4f);
    p.bankDeg = Snap(std::atan(slope) * apex::kRadToDeg, 1e-3f);

    const float gradL = camber / hwL - slope;   // 平台左边的横向斜率
    const float gradR = -camber / hwR - slope;  // 平台右边

    // 路缘：边线外沿之后的 kerb 段。
    const int segR = SegmentOutward(s, lineOuterR, +1.f);
    const int segL = SegmentOutward(s, lineOuterL, -1.f);
    float kerbWidthR = 0.f, kerbWidthL = 0.f;
    if (segR >= 0 && s.points[static_cast<size_t>(segR)].material == "kerb") {
        kerbWidthR = s.points[static_cast<size_t>(segR) + 1].lateral - lineOuterR;
    }
    if (segL >= 0 && s.points[static_cast<size_t>(segL)].material == "kerb") {
        kerbWidthL = lineOuterL - s.points[static_cast<size_t>(segL)].lateral;
    }
    p.kerbWidth = Snap(std::max(kerbWidthR, kerbWidthL), 1e-4f);
    const float kerbOuterR = lineOuterR + kerbWidthR;
    const float kerbOuterL = lineOuterL - kerbWidthL;
    // 路缘抬高是"边线外沿 → 路缘外沿"的纯高差（不折平台坡度，见 EvaluateProfile）。
    float kerbRiseSum = 0.f;
    int kerbRiseCount = 0;
    if (kerbWidthR > 1e-4f) {
        kerbRiseSum += DhAt(s, kerbOuterR) - DhAt(s, lineOuterR);
        ++kerbRiseCount;
    }
    if (kerbWidthL > 1e-4f) {
        kerbRiseSum += DhAt(s, kerbOuterL) - DhAt(s, lineOuterL);
        ++kerbRiseCount;
    }
    p.kerbRise = Snap(kerbRiseCount > 0 ? kerbRiseSum / static_cast<float>(kerbRiseCount) : 0.f,
                      1e-4f);

    // 缓冲带 + 墙：从路缘外沿往外走。
    const SideWalk right = WalkOutward(s, kerbOuterR, DhAt(s, kerbOuterR), +1.f);
    const SideWalk left = WalkOutward(s, kerbOuterL, DhAt(s, kerbOuterL), -1.f);
    p.runoffInnerL = Snap(left.innerWidth, 1e-4f);
    p.runoffOuterL = Snap(left.outerWidth, 1e-4f);
    p.runoffInnerR = Snap(right.innerWidth, 1e-4f);
    p.runoffOuterR = Snap(right.outerWidth, 1e-4f);
    const float startDhL = DhAt(s, kerbOuterL);
    const float startDhR = DhAt(s, kerbOuterR);
    // 只有一层缓冲时落差全归内层（外层宽度为 0，它的落差没有地方安放）。
    const bool hasOutL = left.outerWidth > 1e-4f;
    const bool hasOutR = right.outerWidth > 1e-4f;
    p.runoffDropInL = Snap(hasOutL ? startDhL - left.innerDh : startDhL - left.outerDh, 1e-4f);
    p.runoffDropOutL = Snap(hasOutL ? left.innerDh - left.outerDh : 0.f, 1e-4f);
    p.runoffDropInR = Snap(hasOutR ? startDhR - right.innerDh : startDhR - right.outerDh, 1e-4f);
    p.runoffDropOutR = Snap(hasOutR ? right.innerDh - right.outerDh : 0.f, 1e-4f);

    out.params = p;
    out.wall[0] = left.hasWall;
    out.wall[1] = right.hasWall;
    out.wallThickness[0] = left.wallThickness;
    out.wallThickness[1] = right.wallThickness;
    out.wallMaterial[0] = left.wallMat;
    out.wallMaterial[1] = right.wallMat;
    out.runoffMaterial[0] = left.innerMat;
    out.runoffMaterial[1] = left.outerMat;
    out.runoffMaterial[2] = right.innerMat;
    out.runoffMaterial[3] = right.outerMat;

    // 拟合残差：在模型覆盖的横向范围内逐点比对高差。
    const apex::CrossProfile fitted = apex::EvaluateProfile(p, apex::DefaultBands());
    const float lo = fitted.lateral[0];
    const float hi = fitted.lateral[apex::kBandBoundaryCount - 1];
    float worst = 0.f;
    float worstLat = 0.f;
    for (int i = 0; i <= 80; ++i) {
        const float lat = apex::Lerp(lo, hi, static_cast<float>(i) / 80.f);
        const float want = DhAt(s, lat) - centerDh;
        const float got = apex::SampleCrossProfile(fitted, lat).dh;
        if (std::fabs(want - got) > worst) {
            worst = std::fabs(want - got);
            worstLat = lat;
        }
    }
    out.maxDhError = worst;
    out.worstLat = worstLat;
    return true;
}

}  // namespace

int UpgradeV3ToV4(const std::string& inDir, const std::string& outDir) {
    const fs::path in(inDir);
    const fs::path out(outDir);
    std::error_code ec;
    if (fs::equivalent(in, out, ec)) {
        std::fprintf(stderr, "upgrade: 输入与输出目录相同（v3/v4 文件会混在一起），换个目录\n");
        return 1;
    }
    const V3Map v3 = LoadV3(in);
    if (!v3.ok) {
        std::fprintf(stderr, "upgrade: '%s' 不是可读的 v3 作者源（需要 track.csv + sections.csv）\n",
                     inDir.c_str());
        return 1;
    }

    // ---- 逐断面拟合 ----
    // 主赛道的断面不许有拟合台阶（三个真机症状全长在主赛道上）；支路（pit）
    // 的折线常常是手写的过渡形状，允许更大的残差，但必须打出来让人复核。
    std::set<std::string> mainSections;
    for (const V3Knot& k : v3.corridors.front().knots) mainSections.insert(k.section);

    std::map<std::string, Fitted> fitted;
    std::vector<std::pair<float, std::string>> residuals;
    float worstMain = 0.f;
    std::string worstMainSection;
    float worstOther = 0.f;
    std::string worstOtherSection;
    for (const V3Section& s : v3.sections) {
        Fitted f;
        std::string err;
        if (!FitSection(s, f, err)) {
            std::fprintf(stderr, "upgrade: %s\n", err.c_str());
            return 1;
        }
        if (mainSections.count(s.name)) {
            if (f.maxDhError > worstMain) {
                worstMain = f.maxDhError;
                worstMainSection = s.name;
            }
        } else if (f.maxDhError > worstOther) {
            worstOther = f.maxDhError;
            worstOtherSection = s.name;
        }
        residuals.emplace_back(f.maxDhError, s.name);
        fitted[s.name] = f;
    }
    std::sort(residuals.begin(), residuals.end(),
              [](const std::pair<float, std::string>& a,
                 const std::pair<float, std::string>& b) { return a.first > b.first; });
    for (size_t k = 0; k < residuals.size() && k < 3; ++k) {
        std::printf("upgrade: 残差 top%zu: %.4f m（断面 '%s'，最差在 lateral %.2f m）\n", k + 1,
                    residuals[k].first, residuals[k].second.c_str(),
                    fitted[residuals[k].second].worstLat);
    }

    // ---- 带表的材质：同一侧同一层的材质必须全图一致（这是拓扑契约的一部分）----
    const char* kSlotName[4] = {"左内侧缓冲", "左外侧缓冲", "右内侧缓冲", "右外侧缓冲"};
    std::string bandMaterial[4];
    for (int slot = 0; slot < 4; ++slot) {
        std::map<std::string, int> votes;
        for (const auto& [name, f] : fitted) {
            const float width = slot == 0   ? f.params.runoffInnerL
                                : slot == 1 ? f.params.runoffOuterL
                                : slot == 2 ? f.params.runoffInnerR
                                            : f.params.runoffOuterR;
            if (width <= 1e-4f) continue;
            ++votes[f.runoffMaterial[slot]];
        }
        if (votes.empty()) {
            bandMaterial[slot] = "gravel";
            continue;
        }
        int best = -1;
        for (const auto& [mat, count] : votes) {
            if (count > best) {
                best = count;
                bandMaterial[slot] = mat;
            }
        }
        if (votes.size() > 1) {
            std::fprintf(stderr, "upgrade: 警告 — %s 的材质不统一（取了出现最多的 '%s'）：",
                         kSlotName[slot], bandMaterial[slot].c_str());
            for (const auto& [mat, count] : votes) {
                std::fprintf(stderr, " %s×%d", mat.c_str(), count);
            }
            std::fprintf(stderr, "\n");
        }
    }

    // ---- 输出 ----
    fs::create_directories(out, ec);
    // 其余文件格式没变，原样带过去（materials/zones/props/terrain/environment）。
    // markings.csv 不在其中：v3 的标线是"比例点 + 宽/长两个魔法参数"，v4 P2 起是
    // 要素表（走廊 + 弧长区间 + 横向范围 + 材质），下面单独翻译。
    for (const char* name : {"materials.csv", "zones.csv", "props.csv", "terrain.csv",
                             "environment.csv"}) {
        if (fs::exists(in / name, ec)) {
            fs::copy_file(in / name, out / name, fs::copy_options::overwrite_existing, ec);
            if (ec) {
                std::fprintf(stderr, "upgrade: 复制 %s 失败: %s\n", name, ec.message().c_str());
                return 1;
            }
        }
    }
    if (fs::exists(in / "props", ec) && fs::is_directory(in / "props", ec)) {
        fs::copy(in / "props", out / "props",
                 fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
        if (ec) {
            std::fprintf(stderr, "upgrade: 复制 props/ 失败: %s\n", ec.message().c_str());
            return 1;
        }
    }

    // bands.csv：9 条，顺序即契约。
    {
        std::ofstream f(out / "bands.csv", std::ios::binary | std::ios::trunc);
        f << "# role, material   (顺序即契约；宽度为 0 的带等于不存在)\n";
        f << "runoff_l_outer," << bandMaterial[1] << "\n";
        f << "runoff_l_inner," << bandMaterial[0] << "\n";
        f << "kerb_l,kerb\nline_l,line\nasphalt,asphalt\nline_r,line\nkerb_r,kerb\n";
        f << "runoff_r_inner," << bandMaterial[2] << "\n";
        f << "runoff_r_outer," << bandMaterial[3] << "\n";
    }

    int keyframes = 0;
    int wallRows = 0;
    int markingRows = 0;
    {
        // 主赛道弧长：v3 标线的比例要换成**区间**（[u0,u1]），得有长度。
        // 用折点弦长和近似（闭环补上末点→首点）：标线只有一两米长，1% 的长度
        // 误差对应 1 cm 的线宽误差。
        float mainLength = 0.f;
        if (!v3.corridors.empty()) {
            const V3Corridor& m = v3.corridors.front();
            for (size_t k = 0; k + 1 < m.knots.size(); ++k) {
                const float dx = m.knots[k + 1].x - m.knots[k].x;
                const float dz = m.knots[k + 1].z - m.knots[k].z;
                mainLength += std::sqrt(dx * dx + dz * dz);
            }
            if (m.closed && m.knots.size() >= 2) {
                const float dx = m.knots.front().x - m.knots.back().x;
                const float dz = m.knots.front().z - m.knots.back().z;
                mainLength += std::sqrt(dx * dx + dz * dz);
            }
        }
        // v3 标线 → 要素表。start_finish 是唯一在两份数据里真用过的种类：
        // param0 = 宽（米）、param1 = 长（米）→ checker 的横向范围 + 弧长区间。
        // drs_line / sector_line 在 v3 里画的是"整条路宽、沿 u 长 param1"，照原样
        // 翻成 solid；"横向中心偏移"（param0）在 v3 的绘制里根本没被用上。
        float asphHalfL = 8.f, asphHalfR = 8.f;
        if (!v3.corridors.empty() && !v3.corridors.front().knots.empty()) {
            const auto it = fitted.find(v3.corridors.front().knots.front().section);
            if (it != fitted.end()) {
                asphHalfL = it->second.params.halfWidthL;
                asphHalfR = it->second.params.halfWidthR;
            }
        }
        std::ifstream markingIn(in / "markings.csv");
        std::ofstream markingOut(out / "markings.csv", std::ios::binary | std::ios::trunc);
        markingOut << "# corridor, u0, u1, kind, lateral0, lateral1, material[, material2]\n";
        markingOut.precision(9);
        std::string line;
        while (std::getline(markingIn, line)) {
            if (line.empty() || line[0] == '#') continue;
            std::vector<std::string> f;
            {
                std::stringstream ss(line);
                std::string fld;
                while (std::getline(ss, fld, ',')) f.push_back(fld);
            }
            if (f.size() < 3 || mainLength <= 1.f) continue;
            const std::string kind = f[0];
            const float startFrac = std::stof(f[1]);
            const float p0 = f.size() >= 4 ? std::stof(f[3]) : 0.f;
            const float p1 = f.size() >= 5 ? std::stof(f[4]) : 0.f;
            float u0 = apex::Clampf(startFrac, 0.f, 1.f);
            float u1 = apex::Clampf(startFrac + p1 / mainLength, 0.f, 1.f);
            if (!(u1 > u0)) u1 = std::min(1.f, u0 + std::max(p1, 0.5f) / mainLength);
            if (!(u1 > u0)) continue;
            if (kind == "start_finish") {
                const float half = apex::Clampf(p0, 1.f, 2.f * std::min(asphHalfL, asphHalfR)) * 0.5f;
                markingOut << "main," << u0 << ',' << u1 << ",checker," << -half << ',' << half
                           << ",marking,marking_dark\n";
            } else if (kind == "drs_line" || kind == "sector_line") {
                markingOut << "main," << u0 << ',' << u1 << ",solid," << -asphHalfL << ','
                           << asphHalfR << ",marking\n";
            } else {
                std::fprintf(stderr, "upgrade: markings.csv 未知 kind '%s'，跳过\n",
                             kind.c_str());
                continue;
            }
            ++markingRows;
        }
    }
    {
        std::ofstream centerline(out / "centerline.csv", std::ios::binary | std::ios::trunc);
        std::ofstream profile(out / "profile.csv", std::ios::binary | std::ios::trunc);
        std::ofstream walls(out / "walls.csv", std::ios::binary | std::ios::trunc);
        centerline << "# x, z, y, corridor, closed, terrain_blend   (v4 author source)\n";
        profile << "# corridor, u, key=value ...   未写的参数继承上一关键帧\n";
        walls << "# corridor, u0, u1, side, offset, height, thickness, material\n";
        centerline.precision(9);
        profile.precision(9);
        walls.precision(9);

        for (const V3Corridor& c : v3.corridors) {
            for (const V3Knot& k : c.knots) {
                centerline << k.x << ',' << k.z << ',' << k.y << ',' << c.name << ','
                           << (c.closed ? 1 : 0) << ',' << (c.terrainBlend ? 1 : 0) << '\n';
            }

            // 折点弧长比例：必须与引擎对"关键帧落在哪"有同一个答案。
            apex::Corridor probe;
            probe.name = c.name;
            probe.closed = c.closed;
            for (const V3Knot& k : c.knots) {
                apex::CorridorPoint pt;
                pt.position = {k.x, k.y, k.z};
                probe.points.push_back(pt);
            }
            const std::vector<float> frac = apex::KnotFractions(probe);
            if (frac.empty()) continue;

            // profile.csv：第一帧写全，之后只写变了的参数。
            const char* kFields[apex::kProfileParamCount] = {
                "half_width_l",  "half_width_r",      "line_w",
                "camber",        "bank_deg",          "kerb_w",
                "kerb_h",        "runoff_in_l",       "runoff_in_r",
                "runoff_out_l",  "runoff_out_r",      "runoff_drop_in_l",
                "runoff_drop_in_r", "runoff_drop_out_l", "runoff_drop_out_r",
                "blend"};
            apex::ProfileParams prev;
            bool havePrev = false;
            for (size_t k = 0; k < c.knots.size(); ++k) {
                const auto it = fitted.find(c.knots[k].section);
                if (it == fitted.end()) continue;
                const apex::ProfileParams& p = it->second.params;
                float now[apex::kProfileParamCount];
                float before[apex::kProfileParamCount];
                std::memcpy(now, &p, sizeof(now));
                std::memcpy(before, &prev, sizeof(before));
                if (havePrev) {
                    bool same = true;
                    for (int i = 0; i < apex::kProfileParamCount; ++i) {
                        if (std::fabs(now[i] - before[i]) > 1e-6f) same = false;
                    }
                    if (same) continue;
                }
                profile << (c.name.empty() ? "main" : c.name) << ',' << frac[k];
                for (int i = 0; i < apex::kProfileParamCount; ++i) {
                    if (havePrev && std::fabs(now[i] - before[i]) <= 1e-6f) continue;
                    profile << ',' << kFields[i] << '=' << now[i];
                }
                profile << '\n';
                prev = p;
                havePrev = true;
                ++keyframes;
            }

            // walls.csv：先把断面区间摊成候选行，再把**首尾相接且参数相同**的行合并。
            // 测试赛道每个折点换一次断面名，不合并就是 189 段"看起来各自独立"的墙；
            // 合并后它是"整圈一堵墙"，这也正是作者的本意。
            struct WallRow {
                float u0 = 0.f, u1 = 0.f;
                int side = 0;
                float thickness = 0.f;
                std::string material;
            };
            std::vector<WallRow> rows;
            size_t runStart = 0;
            while (runStart < c.knots.size()) {
                size_t runEnd = runStart + 1;
                while (runEnd < c.knots.size() &&
                       c.knots[runEnd].section == c.knots[runStart].section) {
                    ++runEnd;
                }
                const auto it = fitted.find(c.knots[runStart].section);
                if (it != fitted.end()) {
                    const float u0 = frac[runStart];
                    const float u1 = runEnd < frac.size() ? frac[runEnd] : 1.f;
                    for (int side = 0; side < 2; ++side) {
                        if (!it->second.wall[side]) continue;
                        if (!(u1 > u0)) continue;
                        WallRow row;
                        row.u0 = u0;
                        row.u1 = u1;
                        row.side = side;
                        row.thickness = it->second.wallThickness[side];
                        row.material = it->second.wallMaterial[side];
                        rows.push_back(row);
                    }
                }
                runStart = runEnd;
            }
            // 合并必须**按侧**做：候选行是 L0,R0,L1,R1…（每段先左后右），
            // 不分组的话左侧的相邻行永远被右侧那行隔开，一段也合不了。
            std::vector<WallRow> merged;
            for (int side = 0; side < 2; ++side) {
                for (const WallRow& row : rows) {
                    if (row.side != side) continue;
                    const bool joinable =
                        !merged.empty() && merged.back().side == row.side &&
                        std::fabs(merged.back().thickness - row.thickness) < 1e-4f &&
                        merged.back().material == row.material &&
                        std::fabs(merged.back().u1 - row.u0) < 1e-4f;
                    if (joinable) {
                        merged.back().u1 = row.u1;
                    } else {
                        merged.push_back(row);
                    }
                }
            }
            for (const WallRow& row : merged) {
                walls << (c.name.empty() ? "main" : c.name) << ',' << row.u0 << ',' << row.u1 << ','
                      << (row.side == 0 ? "left" : "right") << ",0,1.2," << row.thickness << ','
                      << row.material << '\n';
                ++wallRows;
            }
        }
    }

    std::printf(
        "upgrade: %s -> %s (%zu sections, %d profile keyframes, %d wall rows, %d markings)\n"
        "upgrade: 主赛道拟合残差 max |dh| = %.4f m（断面 '%s'，阈值 %.2f m）\n"
        "upgrade: 支路拟合残差   max |dh| = %.4f m（断面 '%s'，阈值 %.2f m）\n",
        inDir.c_str(), outDir.c_str(), v3.sections.size(), keyframes, wallRows, markingRows,
        worstMain, worstMainSection.c_str(), kMainResidualLimit, worstOther,
        worstOtherSection.c_str(), kOtherResidualLimit);
    if (worstMain > kMainResidualLimit || worstOther > kOtherResidualLimit) {
        std::fprintf(stderr,
                     "upgrade: 拟合残差超限：参数场表达不了这条折线（多半是多层缓冲/堤坡）。"
                     "先简化那条断面，或者手工改 profile.csv —— 但别让它悄悄变成一条"
                     "看着不对的赛道\n");
        return 1;
    }
    return 0;
}
