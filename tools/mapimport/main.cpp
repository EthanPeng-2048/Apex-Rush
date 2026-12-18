// mapimport — GeoJSON / KML centreline -> v3 author source (docs/track-v3.md §9.3).
//
//   mapimport <in.geojson|in.kml> <out_dir> [--tolerance <m>] [--step <m>] [--profile <name>]
//
// What it does, in order:
//   1. read every coordinate ring in the file (GeoJSON LineString/MultiLineString,
//      or KML <coordinates> blocks);
//   2. pick the longest ring = the race track (a KML file usually also carries
//      pit lanes, run-off outlines and grandstand polygons);
//   3. project lon/lat to local metres (equirectangular around the first point —
//      deterministic and drift-free to well under a metre over a few km);
//   4. Douglas-Peucker simplify: the retained vertices ARE the author source
//      knots, so the error the author sees is the error the track has;
//   5. split any remaining segment longer than --step (default 50 m). DP happily
//      leaves a 700 m straight as two knots, but the ENGINE carries one profile
//      per knot segment, so a coarse knot spacing leaves the author nowhere to
//      hang a banking/width change. Collinear subdivision costs nothing;
//   6. write track.csv / sections.csv / materials.csv, ready for `mapconv`.
//
// Layering: tools -> rush::engine only.

import rush.engine.core;

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

namespace {

using apex::Vec3;

struct Point {
    double x = 0.0;   // 经度或投影后的东向米
    double y = 0.0;   // 纬度或投影后的北向米
    double z = 0.0;
    bool hasZ = false;
};

// ---- 极简 JSON 数字数组扫描 -------------------------------------------------
// 只需要 coordinates 的值，所以不做完整 JSON：一个坐标值一定是嵌套的数组，
// 最内层是 2 或 3 个数字。
bool ParseNumberArray(const std::string& s, size_t& i, std::vector<double>& out) {
    if (i >= s.size() || s[i] != '[') return false;
    const size_t save = i;
    ++i;
    out.clear();
    for (;;) {
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
        if (i >= s.size()) return false;
        if (s[i] == ']') {
            ++i;
            return !out.empty();
        }
        if (s[i] == ',') {
            ++i;
            continue;
        }
        if (!(std::isdigit(static_cast<unsigned char>(s[i])) || s[i] == '-' || s[i] == '+' ||
              s[i] == '.')) {
            i = save;
            return false;
        }
        char* end = nullptr;
        const double v = std::strtod(s.c_str() + i, &end);
        if (end == s.c_str() + i) {
            i = save;
            return false;
        }
        out.push_back(v);
        i = static_cast<size_t>(end - s.c_str());
    }
}

// 一个坐标值：要么是点，要么是点数组，要么是数组的数组。
bool ParseCoordinates(const std::string& s, size_t& i, std::vector<std::vector<Point>>& rings) {
    if (i >= s.size() || s[i] != '[') return false;
    const size_t save = i;
    ++i;
    std::vector<Point> points;
    std::vector<std::vector<Point>> child;
    for (;;) {
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
        if (i >= s.size()) return false;
        if (s[i] == ']') {
            ++i;
            break;
        }
        if (s[i] == ',') {
            ++i;
            continue;
        }
        if (s[i] == '[') {
            const size_t elem = i;
            std::vector<double> nums;
            if (ParseNumberArray(s, i, nums) && (nums.size() == 2 || nums.size() == 3)) {
                Point p;
                p.x = nums[0];
                p.y = nums[1];
                p.hasZ = nums.size() == 3;
                p.z = p.hasZ ? nums[2] : 0.0;
                points.push_back(p);
                continue;
            }
            i = elem;
            if (!ParseCoordinates(s, i, child)) return false;
            continue;
        }
        i = save;
        return false;
    }
    if (!points.empty()) rings.push_back(std::move(points));
    for (std::vector<Point>& r : child) rings.push_back(std::move(r));
    return true;
}

bool ReadFile(const char* path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return !out.empty();
}

// KML：<coordinates>lon,lat,alt lon,lat,alt ...</coordinates>
void ExtractKmlRings(const std::string& text, std::vector<std::vector<Point>>& rings) {
    const std::string open = "<coordinates>";
    const std::string close = "</coordinates>";
    size_t pos = 0;
    while ((pos = text.find(open, pos)) != std::string::npos) {
        const size_t begin = pos + open.size();
        const size_t end = text.find(close, begin);
        if (end == std::string::npos) break;
        std::istringstream ss(text.substr(begin, end - begin));
        std::string token;
        std::vector<Point> ring;
        while (ss >> token) {
            double v[3] = {0.0, 0.0, 0.0};
            int n = 0;
            char* p = &token[0];
            for (;;) {
                char* next = nullptr;
                const double d = std::strtod(p, &next);
                if (next == p || n >= 3) break;
                v[n++] = d;
                p = next;
                if (*p == ',') ++p;
                else break;
            }
            if (n >= 2) {
                Point pt;
                pt.x = v[0];
                pt.y = v[1];
                pt.hasZ = n == 3;
                pt.z = n == 3 ? v[2] : 0.0;
                ring.push_back(pt);
            }
        }
        if (ring.size() >= 2) rings.push_back(std::move(ring));
        pos = end + close.size();
    }
}

void ExtractGeoJsonRings(const std::string& text, std::vector<std::vector<Point>>& rings) {
    const std::string key = "\"coordinates\"";
    size_t pos = 0;
    while ((pos = text.find(key, pos)) != std::string::npos) {
        size_t i = text.find('[', pos + key.size());
        if (i == std::string::npos) break;
        std::vector<std::vector<Point>> found;
        if (ParseCoordinates(text, i, found)) {
            for (std::vector<Point>& r : found) rings.push_back(std::move(r));
            pos = i;
        } else {
            pos += key.size();
        }
    }
}

// ---- 投影：经纬度 -> 本地米（等距圆柱，以首点为原点）-------------------------
void ProjectToMetres(std::vector<Point>& pts) {
    if (pts.empty()) return;
    constexpr double kRad = 3.14159265358979323846 / 180.0;
    constexpr double kEarth = 6378137.0;
    const double lon0 = pts.front().x;
    const double lat0 = pts.front().y;
    for (Point& p : pts) {
        p.x = (p.x - lon0) * kEarth * std::cos(lat0 * kRad) * kRad;
        p.y = (p.y - lat0) * kEarth * kRad;
    }
}

// ---- Douglas-Peucker -------------------------------------------------------
double PerpDistance(const Point& p, const Point& a, const Point& b) {
    const double dx = b.x - a.x;
    const double dy = b.y - a.y;
    const double len2 = dx * dx + dy * dy;
    if (len2 < 1e-12) return std::hypot(p.x - a.x, p.y - a.y);
    const double t = ((p.x - a.x) * dx + (p.y - a.y) * dy) / len2;
    const double cx = a.x + dx * t;
    const double cy = a.y + dy * t;
    return std::hypot(p.x - cx, p.y - cy);
}

void Simplify(const std::vector<Point>& in, size_t first, size_t last, double tolerance,
              std::vector<bool>& keep) {
    if (last <= first + 1) return;
    double worst = -1.0;
    size_t worstIndex = first;
    for (size_t k = first + 1; k < last; ++k) {
        const double d = PerpDistance(in[k], in[first], in[last]);
        if (d > worst) {
            worst = d;
            worstIndex = k;
        }
    }
    if (worst <= tolerance) return;
    keep[worstIndex] = true;
    Simplify(in, first, worstIndex, tolerance, keep);
    Simplify(in, worstIndex, last, tolerance, keep);
}

std::vector<Point> DouglasPeucker(const std::vector<Point>& pts, double tolerance) {
    if (pts.size() < 3) return pts;
    std::vector<bool> keep(pts.size(), false);
    keep.front() = true;
    keep.back() = true;
    Simplify(pts, 0, pts.size() - 1, tolerance, keep);
    std::vector<Point> out;
    for (size_t k = 0; k < pts.size(); ++k) {
        if (keep[k]) out.push_back(pts[k]);
    }
    return out;
}

double RingLength(const std::vector<Point>& pts) {
    double total = 0.0;
    for (size_t k = 1; k < pts.size(); ++k) total += std::hypot(pts[k].x - pts[k - 1].x,
                                                                pts[k].y - pts[k - 1].y);
    return total;
}

// ---- 作者源写出 -------------------------------------------------------------
const char* kSections = R"(# profile_name, lateral, dh, material
# 默认断面：7.5 m 半宽的沥青 + 路缘 + 沥青缓冲 + 草地。导入只给中线，断面要作者调。
main,-30.300,-0.3500,grass
main,-20.300,-0.2000,asphalt_runoff
main,-8.300,-0.0600,kerb
main,-7.500,-0.1000,line
main,-7.250,-0.0967,asphalt
main,0.000,0.0000,asphalt
main,7.250,-0.0967,line
main,7.500,-0.1000,kerb
main,8.300,-0.0600,asphalt_runoff
main,20.300,-0.2000,grass
main,30.300,-0.3500,grass
)";

const char* kMaterials = R"(# id, friction, restitution, r, g, b, a, alt_period, alt_r, alt_g, alt_b, alt_a, surface
asphalt,0.95,0,0.23,0.24,0.27,1,0,0.23,0.24,0.27,1,road
line,0.95,0,0.88,0.88,0.9,1,0,0.88,0.88,0.9,1,road
kerb,0.85,0,0.82,0.22,0.18,1,2,0.92,0.92,0.92,1,road
asphalt_runoff,0.72,0,0.3,0.36,0.52,1,12,0.86,0.88,0.92,1,road
grass,0.7,0,0.24,0.48,0.22,1,0,0.24,0.48,0.22,1,grass
gravel,0.5,0,0.58,0.5,0.36,1,0,0.58,0.5,0.36,1,gravel
wall,0.55,0.12,0.75,0.76,0.78,1,0,0.75,0.76,0.78,1,wall
)";

// 长段切分：共线补点，几何不变，只是给作者留下挂剖面的位置。
std::vector<Point> SplitLongSegments(const std::vector<Point>& knots, double step) {
    std::vector<Point> out;
    out.reserve(knots.size() * 2);
    for (size_t k = 0; k + 1 < knots.size(); ++k) {
        const Point& a = knots[k];
        const Point& b = knots[k + 1];
        out.push_back(a);
        const double len = std::hypot(b.x - a.x, b.y - a.y);
        if (len <= step) continue;
        const int parts = static_cast<int>(std::ceil(len / step));
        for (int i = 1; i < parts; ++i) {
            const double t = static_cast<double>(i) / static_cast<double>(parts);
            Point p;
            p.x = a.x + (b.x - a.x) * t;
            p.y = a.y + (b.y - a.y) * t;
            p.z = a.z + (b.z - a.z) * t;
            p.hasZ = a.hasZ || b.hasZ;
            out.push_back(p);
        }
    }
    out.push_back(knots.back());
    return out;
}

bool WriteText(const std::string& path, const std::string& body) {
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    out << body;
    return out.good();
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr,
                     "usage: mapimport <in.geojson|in.kml> <out_dir>\n"
                     "       [--tolerance <m>] [--step <m>] [--profile <name>]\n");
        return 2;
    }
    const std::string inPath = argv[1];
    std::string outDir = argv[2];
    if (!outDir.empty() && outDir.back() == '/' ) outDir.pop_back();
    if (!outDir.empty() && outDir.back() == '\\') outDir.pop_back();

    double tolerance = 1.5;
    double step = 50.0;
    std::string profile = "main";
    for (int i = 3; i < argc; ++i) {
        if (std::strcmp(argv[i], "--tolerance") == 0 && i + 1 < argc) {
            tolerance = std::atof(argv[++i]);
        } else if (std::strcmp(argv[i], "--step") == 0 && i + 1 < argc) {
            step = std::atof(argv[++i]);
        } else if (std::strcmp(argv[i], "--profile") == 0 && i + 1 < argc) {
            profile = argv[++i];
        } else {
            std::fprintf(stderr, "mapimport: unknown argument '%s'\n", argv[i]);
            return 2;
        }
    }
    if (!(tolerance > 0.0) || !(step > 0.0)) {
        std::fprintf(stderr, "mapimport: --tolerance and --step must be positive\n");
        return 2;
    }

    std::string text;
    if (!ReadFile(inPath.c_str(), text)) {
        std::fprintf(stderr, "mapimport: cannot read '%s'\n", inPath.c_str());
        return 1;
    }

    std::vector<std::vector<Point>> rings;
    if (text.find("<coordinates>") != std::string::npos) {
        ExtractKmlRings(text, rings);
    } else {
        ExtractGeoJsonRings(text, rings);
    }
    if (rings.empty()) {
        std::fprintf(stderr, "mapimport: no coordinate rings found in '%s'\n", inPath.c_str());
        return 1;
    }

    // 最长的那条环 = 赛道。KML 里通常还有 pit lane、缓冲区、看台轮廓。
    size_t best = 0;
    for (size_t k = 1; k < rings.size(); ++k) {
        if (RingLength(rings[k]) > RingLength(rings[best])) best = k;
    }
    std::vector<Point> centerline = rings[best];
    const bool closed = std::hypot(centerline.front().x - centerline.back().x,
                                   centerline.front().y - centerline.back().y) < 1e-6 ||
                        std::hypot(centerline.front().x - centerline.back().x,
                                   centerline.front().y - centerline.back().y) < 5.0;
    if (closed && centerline.size() > 3) centerline.pop_back();   // 闭合点由 closed=1 表达

    ProjectToMetres(centerline);
    const double rawLength = RingLength(centerline);
    std::vector<Point> knots = SplitLongSegments(DouglasPeucker(centerline, tolerance), step);
    double knotLength = RingLength(knots);
    if (closed) {
        knotLength += std::hypot(knots.front().x - knots.back().x,
                                 knots.front().y - knots.back().y);
    }
    if (knots.size() < 3) {
        std::fprintf(stderr, "mapimport: simplification left %zu knots (<3)\n", knots.size());
        return 1;
    }

    std::string track;
    track += "# x, z, y, profile[, corridor[, closed]]   (imported by mapimport)\n";
    char line[200];
    for (const Point& p : knots) {
        std::snprintf(line, sizeof(line), "%.3f,%.3f,%.3f,%s\n", p.x, p.y, p.z, profile.c_str());
        track += line;
    }

    const std::string trackPath = outDir + "/track.csv";
    const std::string sectionsPath = outDir + "/sections.csv";
    const std::string materialsPath = outDir + "/materials.csv";
    if (!WriteText(trackPath, track) || !WriteText(sectionsPath, kSections) ||
        !WriteText(materialsPath, kMaterials)) {
        std::fprintf(stderr,
                     "mapimport: cannot write into '%s' (create the directory first)\n",
                     outDir.c_str());
        return 1;
    }

    std::printf(
        "mapimport: %zu rings, using ring #%zu (%zu points) -> %zu knots "
        "(tolerance %.2f m), length %.0f m -> %.0f m, %s\n"
        "mapimport: wrote %s, %s, %s\n"
        "mapimport: 这里是 v3 作者源（折线）——v4 引擎不读它，下一步要走一次升级：\n"
        "mapimport:   mapconv --upgrade %s <v4_dir> && mapconv <v4_dir> assets/maps/<name>.rushmap\n",
        rings.size(), best, centerline.size(), knots.size(), tolerance, rawLength,
        knotLength, closed ? "closed" : "open", trackPath.c_str(),
        sectionsPath.c_str(), materialsPath.c_str(), outDir.c_str(), outDir.c_str());
    return 0;
}
