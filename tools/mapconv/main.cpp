// mapconv — convert a CSV map directory (from tools/make_*.py or hand-authored)
// into a runtime .rushmap.
//
//   mapconv <in_csv_dir> <out.rushmap>     author source -> v3 map + gates
//   mapconv --verify <in_csv_dir>          structural check only, no output
//
// Layering: tools -> rush::engine only (no direct kvrec include).

import rush.engine.core;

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
    if (a.centerline.size() != b.centerline.size() || a.decor.size() != b.decor.size() ||
        a.buildingProtos.size() != b.buildingProtos.size() ||
        a.buildings.size() != b.buildings.size() || a.drsZones.size() != b.drsZones.size()) {
        why = "v2 mirror";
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
        "mapconv: %s -> %s (%zu waypoints, %zu corridors/%zu samples, %zu sections, "
        "%zu materials, %zu markings, %zu zones, %zu prop protos, %zu props, %zu decor, "
        "%zu legacy drs)\n",
        in, out, map.centerline.size(), map.corridors.size(), samples, map.sections.size(),
        map.materials.size(), map.markings.size(), corridorZones, map.propProtos.size(),
        map.props.size(), map.decor.size(), map.drsZones.size());
}

int Verify(const apex::MapData& map) {
    if (map.corridors.empty()) {
        // v2 author source: the v3 sections simply are not there yet. The L2
        // switch removes this branch together with the v2 mirror (§10).
        std::printf("mapconv: v2 作者源 — 跳过 v3 结构校验\n");
        return 0;
    }
    std::string why;
    if (!apex::ValidateMap(map, why)) {
        std::fprintf(stderr, "mapconv: 结构校验失败: %s\n", why.c_str());
        return 1;
    }
    return 0;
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

    if (argc != 3) {
        std::fprintf(stderr,
                     "usage: mapconv <in_csv_dir> <out.rushmap>\n"
                     "       mapconv --verify <in_csv_dir>\n");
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
