// mapconv — convert a CSV map directory (from tools/make_test_track.py or
// hand-authored) into a runtime .rushmap (KVRec v2).
//
//   mapconv <in_csv_dir> <out.rushmap>
//
// Layering: tools -> rush::engine only (no direct kvrec include).

import rush.engine.core;

#include <cstdio>
#include <cstring>
#include <string>

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: mapconv <in_csv_dir> <out.rushmap>\n");
        return 2;
    }

    const std::string inDir = argv[1];
    const std::string outPath = argv[2];

    apex::MapData map = apex::LoadMapFromCsvDir(inDir);
    if (!map.ok) {
        std::fprintf(stderr, "mapconv: failed to load CSV map from '%s'\n", inDir.c_str());
        return 1;
    }

    if (!apex::SaveMapToFile(outPath, map)) {
        std::fprintf(stderr, "mapconv: failed to write '%s'\n", outPath.c_str());
        return 1;
    }

    std::printf("mapconv: %s -> %s (%zu waypoints, %zu decor, %zu drs zones, "
                "%zu building protos, %zu building instances)\n",
                inDir.c_str(), outPath.c_str(), map.centerline.size(), map.decor.size(),
                map.drsZones.size(), map.buildingProtos.size(), map.buildings.size());

    // Round-trip gate: what lands on disk must load back identically. Catches
    // schema/serialization drift (blob lengths, nested proto records).
    const apex::MapData check = apex::LoadMapFromFile(outPath);
    if (!check.ok || check.centerline.size() != map.centerline.size() ||
        check.decor.size() != map.decor.size() ||
        check.buildingProtos.size() != map.buildingProtos.size() ||
        check.buildings.size() != map.buildings.size()) {
        std::fprintf(stderr, "mapconv: round-trip mismatch on '%s'\n", outPath.c_str());
        return 1;
    }
    for (size_t i = 0; i < map.buildingProtos.size(); ++i) {
        const apex::MapData::BuildingProto& a = map.buildingProtos[i];
        const apex::MapData::BuildingProto& b = check.buildingProtos[i];
        if (a.positions.size() != b.positions.size() || a.indices.size() != b.indices.size() ||
            a.textureBytes.size() != b.textureBytes.size() ||
            a.colliders.size() != b.colliders.size() || a.uvs.size() != b.uvs.size()) {
            std::fprintf(stderr, "mapconv: round-trip mismatch in proto '%s'\n", a.name.c_str());
            return 1;
        }
    }
    return 0;
}
