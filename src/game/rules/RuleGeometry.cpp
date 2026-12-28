#include "game/rules/RuleGeometry.h"

#include <algorithm>
#include <cmath>

namespace apex::rules {

size_t FindSampleIndex(const TrackCorridor& corridor, float distance, float* t) {
    const size_t n = corridor.samples.size();
    if (t != nullptr) *t = 0.f;
    if (n < 2 || corridor.length <= 0.f) return 0;
    float d = distance;
    if (corridor.closed) {
        d = std::fmod(d, corridor.length);
        if (d < 0.f) d += corridor.length;
    } else {
        d = Clampf(d, 0.f, corridor.length);
    }
    size_t lo = 0;
    size_t hi = n;
    while (lo + 1 < hi) {
        const size_t mid = (lo + hi) / 2;
        if (corridor.samples[mid].distance <= d) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    if (t != nullptr) {
        const float d0 = corridor.samples[lo].distance;
        const float d1 = (lo + 1 < n) ? corridor.samples[lo + 1].distance : corridor.length;
        const float span = d1 - d0;
        *t = span > 1e-6f ? Clampf((d - d0) / span, 0.f, 1.f) : 0.f;
    }
    return lo;
}

TrackFrame FrameAt(const Track& track, int corridorId, float distance) {
    TrackFrame out;
    if (corridorId < 0 || corridorId >= track.CorridorCount()) return out;
    const TrackCorridor& c = track.CorridorAt(corridorId);
    if (c.samples.size() < 2) return out;
    float t = 0.f;
    const size_t i = FindSampleIndex(c, distance, &t);
    const size_t j = (i + 1 < c.samples.size()) ? i + 1 : (c.closed ? 0 : i);
    const Vec3 a = c.samples[i].position;
    const Vec3 b = c.samples[j].position;
    out.center = Vec3{Lerp(a.x, b.x, t), Lerp(a.y, b.y, t), Lerp(a.z, b.z, t)};
    // geometry.cpp:266 的同一个插值（右向不归一化：两个单位向量的线性插值在
    // 转向前后仍是"横向同一把尺子"，标线网格用的就是这个）。
    const Vec3 ra = c.samples[i].right;
    const Vec3 rb = c.samples[j].right;
    out.right = Vec3{Lerp(ra.x, rb.x, t), Lerp(ra.y, rb.y, t), Lerp(ra.z, rb.z, t)};
    out.distance = distance;
    out.valid = true;
    return out;
}

float LateralAt(const Track& track, int corridorId, float distance, const Vec3& worldPos) {
    const TrackFrame frame = FrameAt(track, corridorId, distance);
    if (!frame.valid) return 0.f;
    // 除以 |right|²：这是 geometry.cpp:266 那个**放置**式子
    // （p = center + r * lateral，r 是两个单位右向的线性插值、未归一化）的精确逆。
    // 归一化再点乘会差 a·(1−|r|²)（a=7 m、夹角 2.7° 时 4 mm），而门禁要求的是
    // "同一个式子的两次求值"，不是"差在容差内"（AP-03）。
    const float lenSq = LengthSq(frame.right);
    if (lenSq < 1e-8f) return 0.f;
    return Dot(worldPos - frame.center, frame.right) / lenSq;
}

std::array<Vec3, 4> WheelHubs(const Transform& chassis, float wheelbase, float trackWidth) {
    const float halfWb = wheelbase * 0.5f;
    const float halfTrack = trackWidth * 0.5f;
    // 局部 +X = 几何左（physics.cppm 的 CarFrame 注释：+Z fwd / +X geom-left），
    // 所以硬点的 x 符号决定 FL 与 FR 的对应，与 vehicle_impl.cpp:928-932 一致。
    std::array<Vec3, 4> hubs{};
    hubs[kFl] = chassis.position + TransformDirection(chassis, Vec3{-halfTrack, 0.f, halfWb});
    hubs[kFr] = chassis.position + TransformDirection(chassis, Vec3{halfTrack, 0.f, halfWb});
    hubs[kRl] = chassis.position + TransformDirection(chassis, Vec3{-halfTrack, 0.f, -halfWb});
    hubs[kRr] = chassis.position + TransformDirection(chassis, Vec3{halfTrack, 0.f, -halfWb});
    return hubs;
}

WheelOutside WheelsOutside(const Track& track, int corridorId, const std::array<Vec3, 4>& hubs,
                           float carDistance) {
    WheelOutside out;
    if (corridorId < 0 || corridorId >= track.CorridorCount()) return out;
    for (int i = 0; i < 4; ++i) {
        // 每个轮子用自己的弧长；hint 用车的 d，一次投影两三个样品就收敛。
        const float dWheel = track.ProjectDistance(corridorId, hubs[i], carDistance);
        const CrossProfile cp = track.BandsAt(corridorId, dWheel);
        out.distance[i] = dWheel;
        if (!cp.valid) continue;
        const float lat = LateralAt(track, corridorId, dWheel, hubs[i]);
        out.lateral[i] = lat;
        out.outLeft[i] = lat < cp.lateral[3];
        out.outRight[i] = lat > cp.lateral[7];
        if (out.outLeft[i] || out.outRight[i]) out.any = true;
    }
    out.allLeft = out.outLeft[kFl] && out.outLeft[kFr] && out.outLeft[kRl] && out.outLeft[kRr];
    out.allRight = out.outRight[kFl] && out.outRight[kFr] && out.outRight[kRl] && out.outRight[kRr];
    return out;
}

float SignedCurvatureAt(const Track& track, int corridorId, float distance) {
    const float magnitude = track.CurvatureAt(corridorId, distance);
    if (corridorId < 0 || corridorId >= track.CorridorCount()) return magnitude;
    const TrackCorridor& c = track.CorridorAt(corridorId);
    const size_t n = c.samples.size();
    if (n < 3) return magnitude;
    float t = 0.f;
    const size_t i = FindSampleIndex(c, distance, &t);
    const size_t prev = c.closed ? (i + n - 1) % n : (i > 0 ? i - 1 : 0);
    const size_t next = c.closed ? (i + 1) % n : std::min(i + 1, n - 1);
    Vec3 f0 = c.samples[prev].forward;
    Vec3 f1 = c.samples[next].forward;
    f0.y = 0.f;
    f1.y = 0.f;
    if (LengthSq(f0) < 1e-8f || LengthSq(f1) < 1e-8f) return magnitude;
    // Cross(f0, f1).y > 0 ⇒ 转向 +X ⇒ 转向 right 一侧（right = Cross(up, forward)）。
    const float turn = Cross(Normalize(f0), Normalize(f1)).y;
    return turn >= 0.f ? magnitude : -magnitude;
}

int InsideSide(float signedCurvature) { return signedCurvature > 0.f ? 1 : -1; }

float WrapDelta(float a, float b, float length) {
    if (length <= 0.f) return a - b;
    float d = a - b;
    while (d > 0.5f * length) d -= length;
    while (d < -0.5f * length) d += length;
    return d;
}

int SectorIndexAt(const Track& track, int corridorId, float distance) {
    if (corridorId < 0 || corridorId >= track.CorridorCount()) return -1;
    const TrackCorridor& c = track.CorridorAt(corridorId);
    int index = 0;
    for (const ZoneRange& z : c.zones) {
        if (z.kind != ZoneKind::Sector) continue;
        if (z.Contains(distance)) return index;
        ++index;
    }
    return -1;
}

int SectorCount(const Track& track, int corridorId) {
    if (corridorId < 0 || corridorId >= track.CorridorCount()) return 0;
    int count = 0;
    for (const ZoneRange& z : track.CorridorAt(corridorId).zones) {
        if (z.kind == ZoneKind::Sector) ++count;
    }
    return count;
}

}  // namespace apex::rules
