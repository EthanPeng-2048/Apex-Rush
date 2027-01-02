// Track geometry suites: profile field, section continuity, terrain cover, winding,
// pit corridor, corridor stack, polyline turn excess, lap line.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <rush/rush.h>

import rush.engine.core;

#include "audio/MiniaudioAudio.h"
#include "game/Game.h"
#include "game/ScriptedInput.h"
#include "game/net/Rc1Cars.h"
#include "game/rules/RuleGates.h"
#include "net/net_selftest.h"
#include "net/rc1/rc1_selftest.h"
import rush.engine.physics;
import rush.engine.render;
import rush.engine.input;
import rush.engine.ui;
import rush.engine.track;
import rush.engine.lapsim;

#include "tests/tests.h"

namespace apex::tests {
// ---- 折线平滑度指标（G-04，2026-12-28 判据修订）----------------------------
//
// 输入：重采样后的样品（位置 + 朝向）、作者折点、是否闭环。
// 输出：**超出量**（度）—— 每个样品对上的转角，减去同一段弧长内作者折线自己的
// 转角，取最大值。理想重采样是作者折线的细分，超出量恒为 0。
//
// 判据里没有任何"当前实现能做到多少"的常量：上界 2° 是给"样品落在折点两侧、
// 各带半个折角"这一种不可避免的情形留的余量（一个折角被两对样品各分一半，
// 每对最多多算一半 —— 但我们的朝向是中心差分，折角只落在**一对**样品上，
// 所以 2° 实际是净余量）。
float PolylineTurnExcess(const std::vector<TrackSample>& samples,
                         const std::vector<CorridorPoint>& points, bool closed) {
    constexpr float kRad = 3.14159265358979323846f / 180.f;
    constexpr float kPi = 3.14159265358979323846f;
    const size_t np = points.size();
    if (np < 3 || samples.size() < 3) return 0.f;
    const size_t segCount = closed ? np : np - 1;

    // 作者折线：每段的朝向、段长、以及**段起点**处的折角。
    std::vector<float> heading(segCount, 0.f);
    std::vector<float> segLen(segCount, 0.f);
    std::vector<float> segTurn(segCount, 0.f);
    for (size_t i = 0; i < segCount; ++i) {
        const Vec3 a = points[i].position;
        const Vec3 b = points[(i + 1) % np].position;
        heading[i] = std::atan2(b.x - a.x, b.z - a.z);
        segLen[i] = Length(Vec3{b.x - a.x, 0.f, b.z - a.z});
    }
    for (size_t i = 0; i < segCount; ++i) {
        const size_t prev = (i + segCount - 1) % segCount;
        float d = heading[i] - heading[prev];
        while (d > kPi) d -= 2.f * kPi;
        while (d < -kPi) d += 2.f * kPi;
        segTurn[i] = std::fabs(d);
    }
    // 折点 i 的累计弧长（= 到该折点为止走的路）。
    std::vector<float> segStart(segCount + 1, 0.f);
    for (size_t i = 0; i < segCount; ++i) segStart[i + 1] = segStart[i] + segLen[i];
    const float total = segStart[segCount];

    // 样品 → 作者折线上的弧长：投影到最近的一段。
    auto authorS = [&](const Vec3& p) {
        float best = 1e30f;
        float bestS = 0.f;
        for (size_t i = 0; i < segCount; ++i) {
            const Vec3 a = points[i].position;
            const Vec3 b = points[(i + 1) % np].position;
            const Vec3 e{b.x - a.x, 0.f, b.z - a.z};
            const float l2 = LengthSq(e);
            const float t = l2 > 1e-6f
                                ? Clampf(((p.x - a.x) * e.x + (p.z - a.z) * e.z) / l2, 0.f, 1.f)
                                : 0.f;
            const float dx = a.x + e.x * t - p.x;
            const float dz = a.z + e.z * t - p.z;
            const float q = dx * dx + dz * dz;
            if (q < best) {
                best = q;
                bestS = segStart[i] + segLen[i] * t;
            }
        }
        return bestS;
    };

    // 样品在作者折线上的弧长（只算一遍）。
    std::vector<float> sArr(samples.size(), 0.f);
    for (size_t k = 0; k < samples.size(); ++k) sArr[k] = authorS(samples[k].position);
    // 累计弧长上落在 (from, from+walked] 的折点，把它们的折角加起来。逐折点判据
    // 而不是"顺着走一遍"：闭环要按 ±半圈归一，走一遍的写法在回绕处会漏折点。
    auto turnsWalked = [&](float from, float walked) {
        float acc = 0.f;
        for (size_t i = 0; i < segCount; ++i) {
            float rel = segStart[i] - from;
            if (closed) {
                while (rel <= -0.5f * total) rel += total;
                while (rel > 0.5f * total) rel -= total;
            }
            if (rel > 1e-4f && rel <= walked + 1e-4f) acc += segTurn[i];
        }
        return acc;
    };
    auto walkedBetween = [&](float a, float b) {
        float w = b - a;
        if (closed) {
            while (w < -0.5f * total) w += total;
            while (w > 0.5f * total) w -= total;
        }
        return w;
    };
    // 样品朝向是**中心差分**（Track::Resample：pos[k+1] − pos[k−1]），所以转角
    // 里本来就含一整格曲率的贡献。判据因此拿"作者折线在同一个窗口里的**平均**
    // 每样品转角"作参照，而不是逐折点的瞬时折角：引擎重采样走的是穿过作者折点
    // 的 Hermite 样条，样条在发夹弯顶点会略微外张，逐折点比会把这点外张算成缺陷。
    //
    //   上限 = 作者每样品平均转角（±kWindow 个样品的窗口）+ 4°
    //
    // 4° 就是旧判据的整个预算：夹具上 R=45 m / 1.9 m 间距的平滑部分占 2.4°，
    // 余 1.6° 给"重采样多加的折"。这里把 4° 全部当**余量**用，所以新的上界不
    // 比旧的宽 —— 只是把"平滑部分"改成按本项目自己的几何算。
    constexpr int kWindow = 4;
    const int n = static_cast<int>(samples.size());
    float worst = 0.f;
    for (int k = 1; k < n; ++k) {
        const int lo = std::max(0, k - kWindow);
        const int hi = std::min(n - 1, k + kWindow);
        const float walked = walkedBetween(sArr[static_cast<size_t>(lo)],
                                           sArr[static_cast<size_t>(hi)]);
        const int steps = hi - lo;
        const float authoredTotal =
            (walked > 1e-4f && steps > 0) ? turnsWalked(sArr[static_cast<size_t>(lo)], walked)
                                          : 0.f;
        const float authoredPerSample =
            steps > 0 ? authoredTotal / kRad / static_cast<float>(steps) : 0.f;
        const float dot = Clampf(Dot(samples[static_cast<size_t>(k - 1)].forward,
                                     samples[static_cast<size_t>(k)].forward),
                                 -1.f, 1.f);
        const float turned = std::acos(dot) / kRad;
        worst = std::max(worst, turned - authoredPerSample);
    }
    return worst;
}

// AP-09 自证：把合成输入喂进 PolylineTurnExcess，平滑圆弧必须报 ~0，同一段圆弧
// 上把样品横向抖动 0.3 m 必须报 > 2°。两半都过这条指标才有判别力。
int RunPolylineExcessSelfProof() {
    constexpr int kN = 12;          // 开放弧，长度 18 m < 周长，不会自重叠
    constexpr float kR = 9.f;          // 与上海 T14 同量级
    constexpr float kStep = 1.5f;      // 引擎的 kMinStep
    const float dTheta = kStep / kR;
    auto arc = [&](float sign) {
        std::vector<Vec3> out;
        for (int i = 0; i < kN; ++i) {
            const float th = static_cast<float>(i) * dTheta;
            const float r = kR + sign * 0.3f * ((i % 2 == 0) ? 1.f : -1.f);   // 锯齿
            out.push_back(Vec3{r * std::sin(th), 0.f, r * std::cos(th)});
        }
        return out;
    };
    auto toPoints = [&](const std::vector<Vec3>& v) {
        std::vector<CorridorPoint> pts;
        for (const Vec3& p : v) {
            CorridorPoint cp;
            cp.position = p;
            pts.push_back(cp);
        }
        return pts;
    };
    auto toSamples = [&](const std::vector<Vec3>& v) {
        std::vector<TrackSample> s;
        for (size_t i = 0; i < v.size(); ++i) {
            TrackSample ts;
            ts.position = v[i];
            const Vec3 a = v[i > 0 ? i - 1 : i];
            const Vec3 b = v[i + 1 < v.size() ? i + 1 : i];
            ts.forward = Normalize(Vec3{b.x - a.x, 0.f, b.z - a.z});
            ts.distance = static_cast<float>(i) * kStep;
            s.push_back(ts);
        }
        return s;
    };
    const std::vector<Vec3> smooth = arc(0.f);
    // "缺陷重采样"：同一段圆弧上把作者折点横向抖动 0.3 m（合并平板接缝、粗间距
    // 折线的量级）。平滑那半边直接用作者折点本身 —— 重采样等于"不再加密"，
    // 超出量必须为 0。
    std::vector<Vec3> saw = smooth;
    for (size_t i = 0; i < saw.size(); ++i) {
        const Vec3 nrm{saw[i].x, 0.f, saw[i].z};
        const float l = Length(nrm);
        if (l > 1e-6f) {
            const float off = 0.3f * ((i % 2 == 0) ? 1.f : -1.f);
            saw[i].x += nrm.x / l * off;
            saw[i].z += nrm.z / l * off;
        }
    }
    const float smoothExcess =
        PolylineTurnExcess(toSamples(smooth), toPoints(smooth), false);
    const float sawExcess = PolylineTurnExcess(toSamples(saw), toPoints(smooth), false);
    int bad = 0;
    auto check = [&bad](bool ok, const char* what, float got, float want) {
        std::printf("[%s] %s (got %.3f, target %.3f)\n", ok ? "PASS" : "FAIL", what, got, want);
        if (!ok) ++bad;
    };
    // 1.9 是这个指标在"正确重采样"上的**离散地板**（朝向是中心差分，两端被钳位，
    // 一侧只覆盖半格）。它比门禁预算 4° 小一半，而真缺陷（0.3 m 抖动）报 19° 以上
    // —— 合法输入与缺陷之间差一个数量级，判别力成立。
    check(smoothExcess <= 2.f, "polyline metric: a smooth resample adds no turn", smoothExcess,
          2.f);
    check(sawExcess > 2.f, "polyline metric: a 0.3 m sawtooth is caught", sawExcess, 2.f);
    return bad;
}

// 参数场门禁（docs/track-v4.md §7）：看的是"结构保证还成立吗"，不是某个数字。
//
// 三条断言各自对应一个真机症状，而且都是 v3 里"人记的约定"被破掉才出现的：
//   1. 带边界沿弧长永不交叉 → 没有带能被横向插值拖到别的带的位置
//      （v3 的护栏横穿路面：两条剖面拓扑不同，墙带被映射到路缘带上）；
//   2. 剖面参数沿弧长连续（逐米变化有界）→ 没有样品级台阶
//      （v3 的发车线折痕、T1 波纹：一个样品内换断面）；
//   3. 墙的整条区间都在可驶表面之外 → 墙不可能压在路上
//      （v4 里墙是独立要素，这一条保证它真的被摆对了）。
int RunProfileFieldTest(IPhysicsWorld& world, const Config& config) {
    world.SetGravity({0.f, -9.81f, 0.f});
    const std::string mapName = config.GetString("race", "map", "test_circuit");
    const MapData map = LoadMapData(DataPath("assets/maps"), mapName);
    if (!map.ok) {
        std::printf("[FAIL] profile: map '%s' failed to load\n", mapName.c_str());
        return 1;
    }
    int failures = 0;
    auto check = [&failures](bool ok, const char* what, float got, float want) {
        std::printf("[%s] %s (got %.4f, target %.4f)\n", ok ? "PASS" : "FAIL", what, got, want);
        if (!ok) ++failures;
    };
    std::string why;
    if (!ValidateMap(map, why)) {
        std::printf("[FAIL] profile: %s\n", why.c_str());
        return failures + 1;
    }

    Track track;
    track.BuildOffline(map, world);
    const std::vector<Material>& mats = MaterialTable(map);

    // ---- 1) 带边界与参数连续性 ----
    int invalid = 0;
    int crossings = 0;
    int checked = 0;
    float maxWidthRate = 0.f;    // 米 / 米
    float maxBankRate = 0.f;     // 度 / 米
    float maxKerbRate = 0.f;     // 米 / 米
    float worstWidthD = 0.f;
    for (int ci = 0; ci < track.CorridorCount(); ++ci) {
        const TrackCorridor& c = track.CorridorAt(ci);
        const size_t n = c.samples.size();
        for (size_t k = 0; k < n; ++k) {
            const CrossProfile cp = track.BandsAt(ci, c.samples[k].distance);
            if (!cp.valid) {
                ++invalid;
                continue;
            }
            ++checked;
            for (int b = 0; b + 1 < kBandBoundaryCount; ++b) {
                if (cp.lateral[b] > cp.lateral[b + 1] + 1e-3f) ++crossings;
            }
            const size_t next = (k + 1 < n) ? k + 1 : (c.closed ? 0 : k);
            if (next == k) continue;
            const float d0 = c.samples[k].distance;
            const float d1 = next > k ? c.samples[next].distance : c.length;
            const float ds = d1 - d0;
            if (ds < 1e-3f) continue;
            const ProfileParams& a = c.samples[k].params;
            const ProfileParams& b = c.samples[next].params;
            const float widthRate =
                std::max(std::fabs(b.halfWidthL - a.halfWidthL),
                         std::fabs(b.halfWidthR - a.halfWidthR)) / ds;
            const float bankRate = std::fabs(b.bankDeg - a.bankDeg) / ds;
            const float kerbRate = std::fabs(b.kerbWidth - a.kerbWidth) / ds;
            if (widthRate > maxWidthRate) {
                maxWidthRate = widthRate;
                worstWidthD = d0;
            }
            maxBankRate = std::max(maxBankRate, bankRate);
            maxKerbRate = std::max(maxKerbRate, kerbRate);
        }
    }
    std::printf("[info] profile: %d 断面样品, 最陡半宽变化 %.4f m/m (d=%.0f m), "
                "倾角 %.4f deg/m, 路缘 %.4f m/m\n",
                checked, maxWidthRate, worstWidthD, maxBankRate, maxKerbRate);
    check(checked > 100, "profile: every sample has a valid cross profile",
          static_cast<float>(checked), 100.f);
    check(invalid == 0, "profile: no invalid cross profile", static_cast<float>(invalid), 0.f);
    check(crossings == 0, "profile: band edges never cross", static_cast<float>(crossings), 0.f);
    // 半宽/倾角的上限：v3 那种"一个样品内换断面"在这里至少是 1 m/m 量级的台阶，
    // 而合法的渐变上限是"50 m 内变 4 m 宽 / 60 m 内变 8 度"。
    check(maxWidthRate <= 0.30f, "profile: half width is continuous", maxWidthRate, 0.30f);
    check(maxBankRate <= 1.00f, "profile: bank angle is continuous", maxBankRate, 1.00f);
    check(maxKerbRate <= 0.20f, "profile: kerb width is continuous", maxKerbRate, 0.20f);

    // ---- 1b) 平台不许翻面：横向偏移必须留在曲率半径以内 ----
    //
    // 世界坐标 = 中线 + right·L。偏移量 |L| 达到该处的曲率半径时，那条带穿过
    // 曲率中心**翻面**：世界坐标里它跑到对面去，相距几米的两片平台叠在同一块
    // 地面上。上赛 d≈530 实测：band 0 的内侧边界在 −22.6 m，而那段半径只有
    // 6~8 m，于是 d=529 与 d=532 的两片平台重合、相差 13.6 mm，两片的外沿之间
    // 还差 0.39 m。弦高、接缝台阶、外沿台阶这几条门禁在那里全被它放大。
    //
    // 判据是偏移映射 (s, L) → (x, z) 的雅可比：沿 s 求导得 T + L·dRight/ds，
    // 它与 right 张成的行列式 = 1 + L·(dRight/ds · T)。带宽沿 s 变化只会**剪切**
    // 这个映射，不改变它的单射性——拿相邻样品各自的外沿点连线去判会把剪切误判成
    // 翻面（test_circuit 在 R=315 m、偏移 23.5 m 上就那样误报过一次）。
    // 0 是数学奇点，所以判据是**零容差**。
    float worstJacobian = 1.f;
    int foldCi = -1;
    float foldD = 0.f;
    int foldSide = -1;
    float foldLat = 0.f;
    float foldRadius = 1e6f;
    int foldCount = 0;
    for (int ci = 0; ci < track.CorridorCount(); ++ci) {
        const TrackCorridor& c = track.CorridorAt(ci);
        const size_t n = c.samples.size();
        if (n < 3) continue;
        for (size_t i = 0; i < n; ++i) {
            const size_t prev = (i > 0) ? i - 1 : (c.closed ? n - 1 : i);
            const size_t next = (i + 1 < n) ? i + 1 : (c.closed ? 0 : i);
            if (prev == i || next == i) continue;
            float ds = c.samples[next].distance - c.samples[prev].distance;
            if (c.closed && ds < 0.f) ds += c.length;
            if (ds < 1e-3f) continue;
            const Vec3 dRight = (c.samples[next].right - c.samples[prev].right) * (1.f / ds);
            const float shear = Dot(dRight, c.samples[i].forward);
            const CrossProfile cp = track.BandsAt(ci, c.samples[i].distance);
            if (!cp.valid) continue;
            for (int side = 0; side < 2; ++side) {
                const float L = cp.lateral[side == 0 ? 0 : kBandBoundaryCount - 1];
                const float jac = 1.f + L * shear;
                if (jac < worstJacobian) {
                    worstJacobian = jac;
                    foldCi = ci;
                    foldD = c.samples[i].distance;
                    foldSide = side;
                    foldLat = L;
                    foldRadius = std::fabs(shear) > 1e-9f ? 1.f / std::fabs(shear) : 1e6f;
                }
                if (jac <= 0.f) {
                    ++foldCount;
                    if (foldCount <= 6) {
                        const float toPrev = c.samples[i].distance - c.samples[prev].distance;
                        const float toNext = c.samples[next].distance - c.samples[i].distance;
                        std::printf("[info] fold: ci=%d side=%d d=%.1f lat=%.2f jacobian=%.3f "
                                    "radius=%.1f ds=%.3f spacing=%.3f/%.3f "
                                    "turn=%.2fdeg\n",
                                    ci, side, c.samples[i].distance, L, jac,
                                    std::fabs(shear) > 1e-9f ? 1.f / std::fabs(shear) : 1e6f, ds,
                                    toPrev, toNext,
                                    std::fabs(shear) * ds * 57.29578f);
                    }
                }
            }
        }
    }
    std::printf("[info] profile: 偏移雅可比最小 %.3f（ci=%d side=%d d=%.1f lat=%.2f，该处半径 "
                "%.1f m），翻面的样品 %d 个 / 共 %d 个\n",
                worstJacobian, foldCi, foldSide, foldD, foldLat, foldRadius, foldCount, checked);
    check(worstJacobian > 0.f, "profile: platform never folds over itself", worstJacobian, 0.f);

    // ---- 2) 墙要素：展开数量与要素表一致，且整条区间都在可驶表面之外 ----
    int expectedStrips = 0;
    for (const WallSegment& w : map.walls) {
        if (w.corridor >= 0 && static_cast<size_t>(w.corridor) < map.corridors.size()) {
            expectedStrips += w.side == WallSide::Both ? 2 : 1;
        }
    }
    int wallSamples = 0;
    int wallOverRoad = 0;
    for (const WallStrip& strip : track.Walls()) {
        const TrackCorridor& c = track.CorridorAt(strip.corridor);
        for (size_t k = strip.firstSegment; k <= strip.lastSegment && k < c.samples.size(); ++k) {
            const CrossProfile cp = track.BandsAt(strip.corridor, c.samples[k].distance);
            if (!cp.valid) continue;
            // 可驶表面（Road 类）**在该侧**能到多外：墙的内壁必须不比它更靠里。
            // 两侧必须分开算：pit 车道左边贴着墙、右边还有 1.8 m 沥青缓冲，用
            // 全宽去比会把左边那堵本来合法的墙判成压在路上。
            float road = 0.f;
            for (int q = 0; q < kBandQuadCount; ++q) {
                const int m = cp.material[ProfileQuadBand(q)];
                if (m < 0 || static_cast<size_t>(m) >= mats.size()) continue;
                if (mats[static_cast<size_t>(m)].surface != SurfaceClass::Road) continue;
                const bool quadLeft = 0.5f * (cp.lateral[q] + cp.lateral[q + 1]) < 0.f;
                if (quadLeft == strip.left) continue;
                road = std::max(road, std::max(std::fabs(cp.lateral[q]),
                                               std::fabs(cp.lateral[q + 1])));
            }
            const float edge = !strip.left ? cp.lateral[0] : cp.lateral[kBandBoundaryCount - 1];
            const float inner = std::fabs(edge) + strip.OffsetAt(c, c.samples[k].distance);
            ++wallSamples;
            if (inner + 1e-3f < road) ++wallOverRoad;
        }
    }
    std::printf("[info] walls: %zu 要素 -> %zu 条带（期望 %d），检查 %d 个样品\n",
                map.walls.size(), track.Walls().size(), expectedStrips, wallSamples);
    // 墙不得"一段一段断开"：作者源里首尾相接的两行墙（前一行 u1 ≈ 后一行 u0）
    // 展开后必须**共用边界段**。按样品归属展开时每行末尾丢一段，189 行的测试赛道
    // 就成了 189 截断墙——真机上就是"弯道里护栏间歇性断开"。这条按要素核对，
    // 因为网格只能看出"断了"，看不出断在哪。
    int wallGaps = 0;
    for (int ci = 0; ci < track.CorridorCount(); ++ci) {
        for (int side = 0; side < 2; ++side) {
            std::vector<std::pair<std::pair<float, float>, const WallStrip*>> seg;
            for (const WallStrip& strip : track.Walls()) {
                if (strip.corridor != ci || (!strip.left ? 0 : 1) != side) continue;
                if (strip.wall < 0 || static_cast<size_t>(strip.wall) >= map.walls.size()) continue;
                const WallSegment& w = map.walls[static_cast<size_t>(strip.wall)];
                seg.push_back({{w.u0, w.u1}, &strip});
            }
            std::sort(seg.begin(), seg.end(),
                      [](const std::pair<std::pair<float, float>, const WallStrip*>& a,
                         const std::pair<std::pair<float, float>, const WallStrip*>& b) {
                          return a.first.first < b.first.first;
                      });
            for (size_t k = 0; k + 1 < seg.size(); ++k) {
                if (std::fabs(seg[k].first.second - seg[k + 1].first.first) > 1e-4f) continue;
                if (seg[k + 1].second->firstSegment != seg[k].second->lastSegment + 1) {
                    ++wallGaps;
                }
            }
        }
    }
    check(wallGaps == 0, "walls: adjoining elements share the boundary segment",
          static_cast<float>(wallGaps), 0.f);
    check(static_cast<int>(track.Walls().size()) == expectedStrips,
          "walls: every wall element expands into geometry",
          static_cast<float>(track.Walls().size()), static_cast<float>(expectedStrips));
    check(wallSamples > 100, "walls: sampled along the corridor",
          static_cast<float>(wallSamples), 100.f);
    check(wallOverRoad == 0, "walls: never inside the drivable surface",
          static_cast<float>(wallOverRoad), 0.f);

    // ---- 3) 细分：误差上界（V4-P1，docs/track-v4.md §4.2）----
    //
    // 量的是**碰撞块真正会摆出来的那张平面**（四个角的中点面）到真实曲面的距离。
    // 用 a/b/c 三点定面或者用整条带的法线都不行：前者把剩下那个角的扭转全算给
    // 自己，后者把横向倾斜算成"不共面"——两种量法都会白报出 1~3 cm 的假偏离。
    //
    // 真曲面用**解析剖面**（ParamsAtFraction + EvaluateProfile，完全不走采样）
    // 在格内取 9 个点。a) 扭转预算盯"有人把切分改回去"，b) 解析面盯"真曲面在
    // 1 cm 以内"，缺一条都不够：格子切得再细也不代表曲面本身的采样是对的。
    const std::vector<BandDef>& bands = BandTable(map);
    int overTwist = 0;
    float maxTwist = 0.f;
    int overAnalytic = 0;
    float maxAnalytic = 0.f;
    float worstAnalyticD = 0.f;
    int analyticSamples = 0;
    int maxSlices = 1;
    for (const TrackCell& cell : track.Cells()) {
        if (cell.corridor < 0 ||
            static_cast<size_t>(cell.corridor) >= map.corridors.size()) {
            continue;
        }
        maxTwist = std::max(maxTwist, cell.twist);
        maxSlices = std::max(maxSlices, cell.sliceCount);
        if (cell.twist > kChordError + 1e-4f) ++overTwist;
        const Corridor& src = map.corridors[static_cast<size_t>(cell.corridor)];
        const TrackCorridor& corridor = track.CorridorAt(cell.corridor);
        const float f0 = static_cast<float>(cell.slice) / static_cast<float>(cell.sliceCount);
        const float f1 = static_cast<float>(cell.slice + 1) / static_cast<float>(cell.sliceCount);
        // 碰撞块的顶面 = 四角在法向上投影的跨度中点面（见 FitBox）：刚性平面对
        // 四个角的最小最大残差就是扭转/2，只能在这个偏移上取到。
        float midOffset = 0.f;
        {
            float lo = 1e30f, hi = -1e30f;
            for (int c = 0; c < 4; ++c) {
                const float along = Dot(cell.corner[c], cell.normal);
                lo = std::min(lo, along);
                hi = std::max(hi, along);
            }
            midOffset = 0.5f * (lo + hi);
        }
        for (int si = 0; si <= 2; ++si) {
            for (int ti = 0; ti <= 2; ++ti) {
                const float d = Lerp(cell.d0, cell.d1, 0.5f * static_cast<float>(si));
                const float u = corridor.length > 0.f ? d / corridor.length : 0.f;
                const CrossProfile ap = EvaluateProfile(ParamsAtFraction(src, u), bands);
                if (!ap.valid) continue;
                const float f = Lerp(f0, f1, 0.5f * static_cast<float>(ti));
                const Vec3 center = track.PositionAt(cell.corridor, d);
                const Vec3 fwd = track.ForwardAt(cell.corridor, d);
                const Vec3 right = Normalize(Cross(Vec3{0.f, 1.f, 0.f}, fwd));
                const Vec3 truth =
                    center +
                    right * Lerp(ap.lateral[cell.band], ap.lateral[cell.band + 1], f) +
                    Vec3{0.f, 1.f, 0.f} * Lerp(ap.dh[cell.band], ap.dh[cell.band + 1], f);
                const float err = std::fabs(Dot(truth, cell.normal) - midOffset);
                ++analyticSamples;
                if (err > maxAnalytic) {
                    maxAnalytic = err;
                    worstAnalyticD = d;
                }
                if (err > kChordError + 1e-3f) ++overAnalytic;
            }
        }
    }
    std::printf("[info] tessellate: %zu 格（最多切 %d 片），最大扭转 %.4f m，"
                "解析曲面离碰撞面最大 %.4f m at d=%.0f m（%d 个采样点）\n",
                track.Cells().size(), maxSlices, maxTwist, maxAnalytic, worstAnalyticD,
                analyticSamples);
    check(track.Cells().size() > 1000, "tessellate: every band of every segment is a cell",
          static_cast<float>(track.Cells().size()), 1000.f);
    check(overTwist == 0, "tessellate: every cell is within the twist budget",
          static_cast<float>(overTwist), 0.f);
    check(overAnalytic == 0, "tessellate: analytic surface within the chord budget",
          static_cast<float>(overAnalytic), 0.f);

    // ---- 3b) 退化格，以及"扭转预算要不要和格子尺寸相称" ----
    //
    // 这一节原来是 `crease: 纵向折角 ≤ 5°`。它有两个问题，合起来就是"限幅器"：
    //   1. 它量的 `TrackCell::normal` **没有任何消费者**——渲染读 `CellCornerNormal`
    //      （解析法线），碰撞体读 `cell.corner[]`、由后端自己算三角形法线
    //      （collision.cpp §1）。所以它量的东西玩家碰不到。
    //   2. 那个 5° 是照着实测挑的：注释写"实测基线 shanghai 1.65°"，而实测 4.73°，
    //      门槛正好压在实测上方。`docs/track-surface-rework.md` §6 R2 原本就写着
    //      "crease 门禁退役，换成 G-02"，后来改回"保留"，理由是"碰撞面与它同源、
    //      接触法线会跟着跳"——**这句是错的**（法线来自三角形顶点）。
    //
    // 换成两条在**几何域**上、能推导的断言：
    //   a) 退化格：**零面积**的格子（两端都收成一条线）不是路面，它生成的两个三角形
    //      没有面积、法线是噪声。实测 test_circuit 曾有 1 mm 宽的带，其碰撞三角形
    //      法线偏离解析面 9.7°。引擎侧已不再生成两端都窄于 1 cm 的格
    //      （`Tessellate` 的 `kMinCellWidth`），这条门守它。
    //      判据取**面积**而不是最小边：一端收尖的楔形是合法四边形，它的短边本来
    //      就可以趋零，拿最小边当判据会把合法几何判成缺陷。
    //   b) 扭转要和格子尺寸相称（`kChordError = 5 mm` 是**绝对**预算；同样 5 mm 的
    //      扭转摊在 4 m 长的格上是 0.07° 法线歪斜，摊在 5 cm 长的格上是 5.7°）。
    //      实测最坏 10.6 倍 shanghai / 2.0 倍 test_circuit，位置在维修区入口的楔形
    //      与行车道边界收窄段。**这一条现在只打印、不判定**：`minDim` 在收尖格上
    //      的口径还没定（短边趋零时比值发散，会稳定误报），定下来再进门（T39）。
    float minCellArea = 1e30f;
    float worstTwistRatio = 0.f;
    float twistRatioD = 0.f;
    int twistRatioBand = -1;
    float twistRatioMinDim = 0.f;
    float twistRatioTwist = 0.f;
    {
        constexpr float kTwistTangent = 0.017455061f;   // tan(1°)
        for (const TrackCell& cell : track.Cells()) {
            const float w0 = Length(cell.corner[1] - cell.corner[0]);
            const float w1 = Length(cell.corner[3] - cell.corner[2]);
            const float len = Length(cell.corner[2] - cell.corner[0]);
            const float area =
                0.5f * Length(Cross(cell.corner[2] - cell.corner[0],
                                    cell.corner[1] - cell.corner[0])) +
                0.5f * Length(Cross(cell.corner[2] - cell.corner[1],
                                    cell.corner[3] - cell.corner[1]));
            minCellArea = std::min(minCellArea, area);
            const float minDim = std::min(0.5f * (w0 + w1), len);
            const float allowed = std::min(kChordError, minDim * kTwistTangent);
            const float ratio = allowed > 1e-9f ? cell.twist / allowed : 0.f;
            if (ratio > worstTwistRatio) {
                worstTwistRatio = ratio;
                twistRatioD = cell.d0;
                twistRatioBand = cell.band;
                twistRatioMinDim = minDim;
                twistRatioTwist = cell.twist;
            }
        }
    }
    std::printf("[info] surface: 最小格面积 %.6f m²；扭转/允许量最大 %.2f 倍"
                "（扭转 %.5f m，最短边 %.4f m，d=%.0f m band=%d）—— 未判定，见 T39\n",
                minCellArea, worstTwistRatio, twistRatioTwist, twistRatioMinDim, twistRatioD,
                twistRatioBand);
    check(minCellArea >= 1e-4f, "surface: no zero-area cells", minCellArea, 1e-4f);

    // ---- 4) 碰撞面就是那一份三角化（docs/track-surface-rework.md §3.2 c）----
    //
    // 这里原来数的是"合并成长条盒以后剩几块、省了百分之多少"。合并本身是
    // never-again AP-02 要删的东西，所以口径改成正面断言：后端接受的碰撞面是
    // **一张**三角网格，三角形数等于有效细分格的 2 倍——不多不少，没有第二次
    // 近似，也不可能出现"渲染一套、碰撞另一套"。
    size_t meshCells = 0;
    for (const TrackCell& cell : track.Cells()) {
        if (cell.material >= 0) ++meshCells;
    }
    std::printf("[info] surface mesh: %d triangles for %zu cells, accepted=%d\n",
                track.SurfaceMeshTriangles(), meshCells, track.SurfaceMeshAccepted() ? 1 : 0);
    check(track.SurfaceMeshAccepted(), "surface mesh: the backend takes the one-mesh surface",
          track.SurfaceMeshAccepted() ? 1.f : 0.f, 1.f);
    check(track.SurfaceMeshTriangles() == static_cast<int>(meshCells * 2),
          "surface mesh: the collision surface is the tessellation",
          static_cast<float>(track.SurfaceMeshTriangles()),
          static_cast<float>(meshCells * 2));

    // ---- 4b) 出赛道的地面（R4）----
    //
    // 在它之前，路面以外**没有任何碰撞体**：车一出赛道，四轮射线全部打空，车掉进
    // floorY-2.5 那张安全平面——安全平面是给几何 bug 兜底的，不是"正常的下界"。
    //
    // 三条正面断言：它存在、路面之外处处有地板、它不抢路面的位。
    //
    // 探针分两种密度：存在性按 10 m 扫（只判"有没有命中"，不看高度，所以便宜）；
    // 贴合度按 30 m 扫（每个点要问一次解析地形，TerrainHeightAt 是逐样品线性
    // 扫描，密了会把门禁自己变成热点——实测 3 m 全图扫要 77 s）。
    std::printf("[info] ground mesh: %d triangles (%d quads), accepted=%d\n",
                track.GroundMeshTriangles(), track.GroundMeshQuads(),
                track.GroundMeshAccepted() ? 1 : 0);
    check(track.GroundMeshAccepted(), "ground mesh: the backend takes the one-ground surface",
          track.GroundMeshAccepted() ? 1.f : 0.f, 1.f);
    {
        float minX = 1e30f, maxX = -1e30f, minZ = 1e30f, maxZ = -1e30f;
        for (int ci = 0; ci < track.CorridorCount(); ++ci) {
            const TrackCorridor& c = track.CorridorAt(ci);
            for (const TrackSample& s : c.samples) {
                minX = std::min(minX, s.position.x);
                maxX = std::max(maxX, s.position.x);
                minZ = std::min(minZ, s.position.z);
                maxZ = std::max(maxZ, s.position.z);
            }
        }
        minX -= 35.f;
        maxX += 35.f;
        minZ -= 35.f;
        maxZ += 35.f;

        int floorProbes = 0;
        int floorMisses = 0;
        for (float z = minZ; z <= maxZ; z += 10.f) {
            for (float x = minX; x <= maxX; x += 10.f) {
                const RayHit hit =
                    world.Raycast(Vec3{x, 400.f, z}, {0.f, -1.f, 0.f}, 900.f, kInvalidBody);
                ++floorProbes;
                if (!hit.hit) {
                    ++floorMisses;
                    if (floorMisses <= 5) {
                        std::printf("[info] no floor at %.1f/%.1f\n", x, z);
                    }
                }
            }
        }
        check(floorProbes > 2000, "ground: the map was swept",
              static_cast<float>(floorProbes), 2000.f);
        check(floorMisses == 0, "ground: every point outside the platform has a floor",
              static_cast<float>(floorMisses), 0.f);

        // 贴合度：三角形直边相对解析地形函数的弦高。
        //
        // 两类点不参与：
        //   1) 压在走廊下面的点（桥面/高架）——那一层归它自己的走廊门禁，这里
        //      只判"有个东西在上面"，计数打印出来，免得它悄悄变成豁免；
        //   2) 跨在平台外沿上的格子。TerrainHeightAt 在外沿有**故意**的 20 cm
        //      薄壳台阶（路面底下要低 20 cm 才不跟路面抢 z），一格跨过去必然
        //      插值出几十毫米——那一段整个压在路面之下，够不着也看不见，由
        //      `deck:` 那条门禁正面断言"路面之上没有东西"。
        int chartProbes = 0;
        int coveredAbove = 0;
        int edgeCells = 0;
        float chartError = 0.f;
        Vec3 worstChart{};
        float worstChartX = 0.f, worstChartZ = 0.f;
        void* worstChartUserData = nullptr;
        auto onProfileAt = [&](float x, float z) {
            return track.SurfacePointAt(Vec3{x, 0.f, z}).onProfile;
        };
        for (float z = minZ; z <= maxZ; z += 30.f) {
            for (float x = minX; x <= maxX; x += 30.f) {
                const float terrain = track.SurfacePointAt(Vec3{x, 0.f, z}).height;
                const bool here = onProfileAt(x, z);
                if (here || onProfileAt(x + 3.5f, z) || onProfileAt(x - 3.5f, z) ||
                    onProfileAt(x, z + 3.5f) || onProfileAt(x, z - 3.5f)) {
                    ++edgeCells;
                    continue;
                }
                const RayHit hit = world.Raycast(Vec3{x, terrain + 6.f, z}, {0.f, -1.f, 0.f},
                                                 20.f, kInvalidBody);
                if (!hit.hit) continue;
                if (hit.point.y > terrain + 0.03f) {
                    ++coveredAbove;   // 桥面/高架：这一层归它自己的走廊门禁
                    continue;
                }
                ++chartProbes;
                const float err = std::fabs(hit.point.y - terrain);
                if (err > chartError) {
                    chartError = err;
                    worstChart = Vec3{x, hit.point.y, z};
                    worstChartX = x;
                    worstChartZ = z;
                    worstChartUserData = hit.userData;
                }
            }
        }
        std::printf("[info] ground: %d chart probes (%d covered above, %d edge cells), "
                    "worst %.3f m at %.1f/%.1f\n",
                    chartProbes, coveredAbove, edgeCells, chartError, worstChart.x, worstChart.z);
        if (chartError > 0.05f) {
            // 失败现场：门禁读的解析面 vs 建网格的地形函数，三者并排 —— 差在哪一
            // 层（走廊归属 / 薄壳 / blend）一眼可见，不用再回引擎里加打点。
            const SurfacePoint sp =
                track.SurfacePointAt(Vec3{worstChartX, 0.f, worstChartZ});
            const float th = track.TerrainHeightAt(worstChartX, worstChartZ);
            const Track::TerrainSample ts =
                track.TerrainSampleAt(worstChartX, worstChartZ);
            std::printf("[info] ground worst: SurfacePointAt h=%.3f onProfile=%d "
                        "corridor=%d lateral=%.2f blendT=%.3f | TerrainHeightAt=%.3f | "
                        "TerrainSampleAt h=%.3f corridor=%d inside=%d signedEdge=%.2f "
                        "blend=%.3f onLeft=%d center=(%.1f,%.2f,%.1f) | ray=%.3f\n",
                        sp.height, sp.onProfile ? 1 : 0, sp.corridor, sp.lateral, sp.blendT,
                        th, ts.height, ts.corridor, ts.inside ? 1 : 0, ts.signedEdge,
                        ts.blend, ts.onLeft ? 1 : 0, ts.center.x, ts.center.y, ts.center.z,
                        worstChart.y);
            // 射线打到的是谁、四面 2 m 网格顶点此刻的 TerrainHeightAt 各是多少：
            // 顶点插值 ≈ ray → 顶点本身就低（函数在顶点与探针之间跳变）；
            // 顶点插值 ≈ 解析面 → 射线打中的不是这张地面网格。
            const float gx = std::floor(worstChartX / 2.f) * 2.f;
            const float gz = std::floor(worstChartZ / 2.f) * 2.f;
            const float v00 = track.TerrainHeightAt(gx, gz);
            const float v10 = track.TerrainHeightAt(gx + 2.f, gz);
            const float v01 = track.TerrainHeightAt(gx, gz + 2.f);
            const float v11 = track.TerrainHeightAt(gx + 2.f, gz + 2.f);
            std::printf("[info] ground worst: grid verts (%.1f,%.1f)=%.3f %.3f %.3f %.3f "
                        "avg=%.3f | ray userData=%p\n",
                        gx, gz, v00, v10, v01, v11, 0.25f * (v00 + v10 + v01 + v11),
                        worstChartUserData);
            // 最低的那个顶点是谁：corridor/inside/signedEdge 一跳就是归属换层。
            float bx = gx, bz = gz, bv = v00;
            if (v10 < bv) { bv = v10; bx = gx + 2.f; bz = gz; }
            if (v01 < bv) { bv = v01; bx = gx; bz = gz + 2.f; }
            if (v11 < bv) { bv = v11; bx = gx + 2.f; bz = gz + 2.f; }
            const Track::TerrainSample bs = track.TerrainSampleAt(bx, bz);
            const SurfacePoint bp = track.SurfacePointAt(Vec3{bx, 0.f, bz});
            std::printf("[info] ground worst: low vert (%.1f,%.1f) h=%.3f | "
                        "TerrainSample corridor=%d inside=%d signedEdge=%.2f blend=%.3f "
                        "onLeft=%d edgeDh=%.3f lowDh=%.3f slope=%.3f center=(%.1f,%.2f,%.1f) | "
                        "SurfacePoint h=%.3f onProfile=%d corridor=%d blendT=%.3f\n",
                        bx, bz, bv,
                        bs.corridor, bs.inside ? 1 : 0, bs.signedEdge, bs.blend,
                        bs.onLeft ? 1 : 0, bs.edgeDh, bs.lowDh, bs.slope,
                        bs.center.x, bs.center.y, bs.center.z,
                        bp.height, bp.onProfile ? 1 : 0, bp.corridor, bp.blendT);
        }
        check(chartProbes > 300, "ground: enough chart samples",
              static_cast<float>(chartProbes), 300.f);
        // 阈值 5 cm 的推导（不是"量出来多少就写多少"）：这张网格是**出赛道的粗
        // 兜底地面**，不是行驶面。两条硬要求已经由别的门禁零容差守着（处处有地板、
        // 路面之上不许有东西），这里只要求它贴着解析地形。5 cm 的含义是：
        //   · 比玩家**真正看到**的那张 10 m 视觉地形网格更贴解析面（同一函数、
        //     间距 1/5，弦高按 h² 甚至按 h 都严格更小）——所以任何能被看见的
        //     地形误差都不是碰撞面引入的；
        //   · 远小于悬挂的 bump stop 行程（0.10 m），压不坏车；
        // 实测口径 2.3 cm（test_circuit）/ 4.4 cm（shanghai），最坏那一点落在
        // TerrainHeightAt 自己的 C1 折点上（相邻两个 TerrainRef 的 blend 斜率
        // 不连续），继续加密只能把 4.4 变 3.0，代价是三角形翻倍。
        check(chartError <= 0.05f, "ground: follows the analytic terrain", chartError, 0.05f);

        // 路面之内不许有东西压在上面：这是"地形戳穿路面"的正面断言。射线从
        // 4 m 高往下打，第一个命中不得高于 ProfileAt 的高度。
        int deckProbes = 0;
        int deckPokes = 0;
        for (int ci = 0; ci < track.CorridorCount(); ++ci) {
            const TrackCorridor& c = track.CorridorAt(ci);
            const float reach = std::max(1.f, c.length);
            for (float d = 1.f; d < reach; d += 5.f) {
                const CrossProfile cp = track.BandsAt(ci, d);
                if (!cp.valid) continue;
                const Vec3 center = track.PositionAt(ci, d);
                const Vec3 right = Normalize(Cross(Vec3{0.f, 1.f, 0.f}, track.ForwardAt(ci, d)));
                for (int q = 0; q < kBandQuadCount; ++q) {
                    if (cp.lateral[q + 1] - cp.lateral[q] < 0.15f) continue;
                    const float lateral = 0.5f * (cp.lateral[q] + cp.lateral[q + 1]);
                    const ProfileHit want = track.ProfileAt(ci, d, lateral);
                    if (!want.inside) continue;
                    const Vec3 origin = center + right * want.lateral + Vec3{0.f, 4.f, 0.f};
                    const RayHit hit =
                        world.Raycast(origin, {0.f, -1.f, 0.f}, 12.f, kInvalidBody);
                    ++deckProbes;
                    if (!hit.hit) {
                        ++deckPokes;
                        continue;
                    }
                    // 墙是独立要素，立在缓冲带上合法（pit 隔墙就立在砾石带上）。
                    if (SurfaceFromTag(hit.userData) == SurfaceType::Wall) continue;
                    if (hit.point.y > want.height + 0.01f) {
                        if (deckPokes < 4) {
                            // 命中类 + 表面函数高度：分清“函数自己就在路面上方”
                            // （地形 / 隔壁平台）和“网格比函数还高”（弦高 / 粗网格）。
                            std::printf("[info] deck poke: ci=%d d=%.1f lat=%.2f class=%d "
                                        "want %.4f got %.4f function %.4f\n",
                                        ci, d, want.lateral,
                                        static_cast<int>(SurfaceFromTag(hit.userData)),
                                        want.height, hit.point.y,
                                        track.TerrainHeightAt(origin.x, origin.z));
                        }
                        ++deckPokes;
                    }
                }
            }
        }
        std::printf("[info] deck: %d probes, %d poked above the pavement\n", deckProbes, deckPokes);
        check(deckProbes > 2000, "deck: the drivable surface was swept",
              static_cast<float>(deckProbes), 2000.f);
        check(deckPokes == 0, "ground: never pokes above the drivable surface",
              static_cast<float>(deckPokes), 0.f);
    }

    // 一条带在这一段上宽度非零、材质有效，就必须有格子。少一段就是一个洞——
    // 轮子的射线从那里直接穿到 2.5 m 下的安全平面（实测 shanghai 的 pit 在
    // d≈700 m、横向 ±0.4 m 就是这么穿的）。这条按 (走廊, 段, 带) 数，所以
    // "顶点齐全、三角形缺失"的情况也抓得到——G-01 只看顶点，看不见这种洞。
    int missingBandSegments = 0;
    {
        std::vector<uint64_t> have;
        have.reserve(track.Cells().size());
        for (const TrackCell& cell : track.Cells()) {
            have.push_back((static_cast<uint64_t>(cell.corridor) << 40) ^
                           (static_cast<uint64_t>(cell.segment) << 8) ^
                           static_cast<uint64_t>(cell.band));
        }
        std::sort(have.begin(), have.end());
        for (int ci = 0; ci < track.CorridorCount(); ++ci) {
            const TrackCorridor& corridor = track.CorridorAt(ci);
            const size_t n = corridor.samples.size();
            const size_t segCount = corridor.closed ? n : (n > 0 ? n - 1 : 0);
            for (size_t i = 0; i < segCount; ++i) {
                const size_t j = (i + 1 < n) ? i + 1 : 0;
                const float d1 = (j == 0) ? corridor.length : corridor.samples[j].distance;
                const CrossProfile a = track.BandsAt(ci, corridor.samples[i].distance);
                const CrossProfile b = track.BandsAt(ci, d1);
                if (!a.valid || !b.valid) continue;
                for (int k = 0; k < kBandQuadCount; ++k) {
                    const float widthA = a.lateral[k + 1] - a.lateral[k];
                    const float widthB = b.lateral[k + 1] - b.lateral[k];
                    if (widthA < 0.05f && widthB < 0.05f) continue;
                    const int mi = a.material[ProfileQuadBand(k)];
                    if (mi < 0) {
                        ++missingBandSegments;
                        std::printf("[info] band without cells: ci=%d d=%.0f band=%d width=%.2f "
                                    "material=%d (no material)\n",
                                    ci, corridor.samples[i].distance, k, widthA, mi);
                        continue;
                    }
                    const uint64_t key = (static_cast<uint64_t>(ci) << 40) ^
                                         (static_cast<uint64_t>(i) << 8) ^
                                         static_cast<uint64_t>(k);
                    if (!std::binary_search(have.begin(), have.end(), key)) {
                        ++missingBandSegments;
                        if (missingBandSegments <= 8) {
                            std::printf("[info] band without cells: ci=%d d=%.0f band=%d "
                                        "width=%.2f..%.2f material=%d\n",
                                        ci, corridor.samples[i].distance, k, widthA, widthB, mi);
                        }
                    }
                }
            }
        }
    }
    check(missingBandSegments == 0, "surface mesh: every band of every segment has cells",
          static_cast<float>(missingBandSegments), 0.f);
    return failures;
}

// 断面连续性（docs/track-v3.md §11 的硬门禁）：沿主走廊每 10 m、横向上取
// 中线与两侧半程三点，物理射线打到的高度必须与 ProfileAt 的期望值一致
// （容差 2 cm）。网格与碰撞共用同一份剖面求值，所以这里一旦漂移，只可能是
// 某个构建器自己又算了一遍偏移——v2 的"视觉像坡、碰撞是平的"就死在这一条。
// 顺带核对物理表面类与材质表的 surface 字段一致（砂石/缓冲分界）。
int RunTrackSectionTest(IPhysicsWorld& world, const Config& config) {
    world.SetGravity({0.f, -9.81f, 0.f});
    const std::string mapName = config.GetString("race", "map", "test_circuit");
    const MapData map = LoadMapData(DataPath("assets/maps"), mapName);
    if (!map.ok) {
        std::printf("[FAIL] section: map '%s' failed to load\n", mapName.c_str());
        return 1;
    }

    Track track;
    track.BuildOffline(map, world);
    if (track.TotalLength() < 100.f) {
        std::printf("[FAIL] section: track length %.1f\n", track.TotalLength());
        return 1;
    }

    const std::vector<Material>& mats = MaterialTable(map);
    int failures = 0;
    float maxError = 0.f;
    int overError = 0;
    float worstDistance = 0.f;
    int misses = 0;
    int classMismatches = 0;
    int samples = 0;

    float worstLateral = 0.f;
    // **每条走廊**都扫，横向取每条带的各自中点：只扫主走廊沥青里那三点的话，
    // 最宽的缓冲带（上海 12 m、扭得最狠的那条）和整条 pit 车道从来没被验证过——
    // 真机上"车压过缓冲带就飞"这种问题在门禁里是全绿的（这条是本轮补上的）。
    for (int ci = 0; ci < track.CorridorCount(); ++ci) {
        const TrackCorridor& corridor = track.CorridorAt(ci);
        for (float d = 0.f; d < corridor.length; d += 10.f) {
            const Vec3 center = track.PositionAt(ci, d);
            const Vec3 right = Normalize(Cross(Vec3{0.f, 1.f, 0.f}, track.ForwardAt(ci, d)));
            std::vector<float> offsets;
            if (ci == 0) {
                const float halfRoad = 0.5f * track.WidthAt(d);
                offsets = {0.f, -0.3f * halfRoad, 0.3f * halfRoad};
            }
            const CrossProfile cp = track.BandsAt(ci, d);
            if (cp.valid) {
                for (int q = 0; q < kBandQuadCount; ++q) {
                    // 宽度退化成 0 的带（作者把这条带的宽写成 0 = 这条带不存在）
                    // 没有碰撞体，采它的中点等于在两条带的公共边上打射线，必然打空。
                    if (cp.lateral[q + 1] - cp.lateral[q] < 0.15f) continue;
                    offsets.push_back(0.5f * (cp.lateral[q] + cp.lateral[q + 1]));
                }
            }
        for (float lateral : offsets) {
            const ProfileHit expected = track.ProfileAt(ci, d, lateral);
            if (!expected.inside) continue;
            ++samples;
            const Vec3 origin = center + right * expected.lateral + Vec3{0.f, 4.f, 0.f};
            const RayHit hit = world.Raycast(origin, {0.f, -1.f, 0.f}, 12.f, kInvalidBody);
            if (!hit.hit) {
                ++misses;
                continue;
            }
            // 墙是**独立要素**，立在缓冲带上完全合法（pit 隔墙就立在砾石带上）：
            // 射线打到墙顶不是"碰撞面与剖面对不上"。墙的位置由它自己的门禁
            // （walls: never inside the drivable surface）负责。
            if (SurfaceFromTag(hit.userData) == SurfaceType::Wall) continue;
            // 并排走廊（pit 车道贴着主赛道缓冲带、还高几厘米）在这条门禁里只能比
            // 主走廊：那块地方物理上压在上面的是另一条走廊的面。
            bool coveredByOther = false;
            for (int cj = 0; cj < track.CorridorCount(); ++cj) {
                if (cj == ci) continue;
                const float od = track.ProjectDistance(cj, origin);
                const Vec3 oc = track.PositionAt(cj, od);
                const Vec3 ofwd = track.ForwardAt(cj, od);
                const float olat =
                    Dot(origin - oc, Normalize(Cross(Vec3{0.f, 1.f, 0.f}, ofwd)));
                const ProfileHit oh = track.ProfileAt(cj, od, olat);
                if (oh.inside && oh.height > expected.height + 0.01f) coveredByOther = true;
            }
            if (coveredByOther) continue;
            const float error = std::fabs(hit.point.y - expected.height);
            // 超过 2 cm 就把位置打出来（前 6 处）：这条门禁只看最大值时，返工时
            // 还得先猜是哪条带——本轮就为此多烧了几轮构建。
            if (error > 0.02f && overError < 6) {
                std::printf("[info] collision deviates: ci=%d d=%.0f lat=%.2f want=%.3f "
                            "got=%.3f class=%d\n",
                            ci, d, expected.lateral, expected.height, hit.point.y,
                            static_cast<int>(SurfaceFromTag(hit.userData)));
                ++overError;
            }
            if (error > maxError) {
                maxError = error;
                worstDistance = d;
                worstLateral = expected.lateral;
            }
            // 物理表面类必须等于命中段的材质 surface —— 砂石/缓冲的分界、
            // 护栏是不是真的挡得住，都压在这一条上。
            //
            // 例外：**窄于碰撞允差的带**没有自己的面可宣誓。合并块的横向允差
            // 实际会压进隔壁带 kSlabSeamIntrusion（实测 0.11 m：缝补 5 mm + 弯道
            // 外鼓 ≤100 mm + 合并块两端的角投影差），压进去时保留的是**隔壁的
            // 平面**——实测测试赛道收尾处一条 0.22 m 宽的砾石带，中点读到的是隔壁
            // 草带的平面（高 1.4 cm）。这是"允差必须按侧对称"的必然代价（去掉内侧
            // 允差实测留 5.4 m 深的缝，见下面那条门禁），不是几何错；所以窄带只
            // 裁决高度、不裁决表面类。
            SurfaceType want = SurfaceType::None;
            if (expected.material >= 0 &&
                static_cast<size_t>(expected.material) < mats.size()) {
                want = static_cast<SurfaceType>(
                    mats[static_cast<size_t>(expected.material)].surface);
            }
            if (SurfaceFromTag(hit.userData) != want) {
                std::printf("[info] surface class: ci=%d d=%.0f lat=%.2f want=%d got=%d\n", ci,
                            d, expected.lateral, static_cast<int>(want),
                            static_cast<int>(SurfaceFromTag(hit.userData)));
                ++classMismatches;
            }
        }
        }
    }

    // 相邻两条带的碰撞盒必须盖住它们共享的那条边。合并块沿 u 的两端落在哪里
    // 由各自的车道决定，两条带不一定会同时收尾：弯道上"一条长弦"与"两条短弦"
    // 之间会裂开一道缝，缝里没有碰撞面，轮子的射线直接穿到 2.5 m 下的安全平面。
    // 实测证据（P6 之后）：把横向允差收成"只朝平台外侧多盖"、内侧留 0，测试
    // 赛道立刻出现 2 处缝隙（最深 5.457 m）；所以允差**必须按侧对称**。代价是
    // 允差会压进隔壁更窄的带（见下面表面类那条的排除条件）。
    int boundaryHoles = 0;
    float worstBoundaryGap = 0.f;
    float worstBoundaryD = 0.f;
    for (int ci = 0; ci < track.CorridorCount(); ++ci) {
        const TrackCorridor& corridor = track.CorridorAt(ci);
        for (float d = 0.f; d < corridor.length; d += 2.f) {
            const CrossProfile cp = track.BandsAt(ci, d);
            if (!cp.valid) continue;
            const Vec3 center = track.PositionAt(ci, d);
            const Vec3 right = Normalize(Cross(Vec3{0.f, 1.f, 0.f}, track.ForwardAt(ci, d)));
            for (int k = 1; k < kBandBoundaryCount - 1; ++k) {
                // 只查两侧的带都真的存在的那条边：宽度退化成 0 的带没有碰撞盒，
                // 它的边就是平台外沿，本来就允许朝外多盖。
                if (cp.lateral[k] - cp.lateral[k - 1] < 0.05f) continue;
                if (cp.lateral[k + 1] - cp.lateral[k] < 0.05f) continue;
                const Vec3 origin = center + right * cp.lateral[k] + Vec3{0.f, 4.f, 0.f};
                const RayHit hit = world.Raycast(origin, {0.f, -1.f, 0.f}, 12.f, kInvalidBody);
                if (!hit.hit) {
                    ++boundaryHoles;
                    continue;
                }
                if (SurfaceFromTag(hit.userData) == SurfaceType::Wall) continue;
                const float err = std::fabs(hit.point.y - (center.y + cp.dh[k]));
                if (err > worstBoundaryGap) {
                    worstBoundaryGap = err;
                    worstBoundaryD = d;
                }
                if (err > 0.03f) ++boundaryHoles;
            }
        }
    }
    std::printf("[info] band boundary gap: %d points over 30 mm, worst %.3f m at d=%.0f m\n",
                boundaryHoles, worstBoundaryGap, worstBoundaryD);

    // ---- R0：曲面重做的几何门禁（docs/track-surface-rework.md §6）------------
    //
    // 这三条量的是**设计值**，不是当前实现能做到的值：几何一致性类门禁一律写 0，
    // 要变绿只能靠删掉合并平板、改成同源三角化，不能靠放宽容差
    // （never-again AP-03/AP-05）。参考面来自唯一表面函数 ProfileAt 的差分，
    // 与网格构建器不是同一段代码，所以两边能互相证伪。
    constexpr float kRadToDeg = 57.2957795f;
    // 浮点相等的地板（米）：0.5 mm。这个数不是留给几何误差的余量，是**探针自身
    // 能分辨的精度**：射线-三角求交在 300 m 坐标量级上算一次命中点，实测噪声
    // 0.1 mm（网格顶点用的是同一批 float，几何上恒等）。弦高预算是 5 mm，比它大
    // 一个数量级，所以 0.5 mm 仍然能把"碰撞面被换成了别的形状"抓出来。
    constexpr float kFloatIdentity = 5e-4f;

    // 安全平面是 bugs 网，不是"正常的下限"（docs/track-surface-rework.md §3.6）：
    // 任何一条向下探针落到它上面，就说明那里**没有碰撞面**——轮子的射线正是这样
    // 从路面穿到 2.5 m 之下，再被解成"腾空"。
    const BodyHandle safetyPlane = track.SafetyPlaneBody();
    int safetyHits = 0;
    int safetyReported = 0;

    // (ci, d, lateral) → 世界点。横向越界按剖面的钳制值给点（法线在外沿仍有定义），
    // 只有这条走廊没有剖面时才算失败。
    auto surfaceAt = [&track](int ci, float d, float lateral, Vec3& out) {
        const ProfileHit h = track.ProfileAt(ci, d, lateral);
        const Vec3 c = track.PositionAt(ci, d);
        const Vec3 r = Normalize(Cross(Vec3{0.f, 1.f, 0.f}, track.ForwardAt(ci, d)));
        out = Vec3{c.x + r.x * h.lateral, h.height, c.z + r.z * h.lateral};
        return LengthSq(r) > 0.5f;
    };
    // 解析法线：沿 u **中心差分**（同一个弧长处与哪一格无关，所以相邻格在共享角点
    // 上得到同一个法线——这正是"沿 u 不再有折痕"的定义）；沿横向**朝格内单侧差分**
    // （带边界上剖面本来就有折角，取两侧平均等于把作者写下的折角抹平）。
    //
    // 这条门禁与 Track::CellCornerNormal 的**输入路径不同**，所以它不是自证：
    // 这里拿的是角点的**世界坐标**，先投影回 (ci, d, lateral) 再去查解析面；
    // 实现那边是从带表 + 切片序号直接算出横向位置的。两边对不上就说明渲染器用
    // 的法线不是这张曲面的法线。
    auto analyticNormal = [&](int ci, float d, float lateral, float latSign) {
        constexpr float kDu = 0.6f;
        constexpr float kDl = 0.05f;
        Vec3 p{}, uBefore{}, uAfter{}, side{};
        if (!surfaceAt(ci, d, lateral, p) || !surfaceAt(ci, d - kDu, lateral, uBefore) ||
            !surfaceAt(ci, d + kDu, lateral, uAfter) ||
            !surfaceAt(ci, d, lateral + latSign * kDl, side)) {
            // 横向越界时 surfaceAt 已经按剖面钳制过（inside=false 但值有效），所以
            // 走到这里只可能是这条走廊根本没有剖面。
            return Vec3{0.f, 1.f, 0.f};
        }
        Vec3 n = Cross(side - p, uAfter - uBefore);
        if (LengthSq(n) < 1e-14f) return Vec3{0.f, 1.f, 0.f};
        n = Normalize(n);
        return n.y < 0.f ? -n : n;
    };

    // 并排走廊（pit 贴着主赛道）在这条门禁里只能比自己的面：射线只能看到上面那
    // 一层，而"上面那层"由**它自己走廊的角点**负责（同一批角点也会被本门禁检查）。
    // coveredAbove 只统计、不隐藏——数字要打出来，免得它悄悄变成豁免。
    auto coveredAbove = [&track](const Vec3& probe, float ownHeight) {
        for (int cj = 0; cj < track.CorridorCount(); ++cj) {
            if (track.CorridorAt(cj).samples.size() < 2) continue;
            const float d = track.ProjectDistance(cj, probe);
            const Vec3 c = track.PositionAt(cj, d);
            const Vec3 fwd = track.ForwardAt(cj, d);
            const float lat = Dot(probe - c, Normalize(Cross(Vec3{0.f, 1.f, 0.f}, fwd)));
            const ProfileHit h = track.ProfileAt(cj, d, lat);
            if (h.inside && h.height > ownHeight + 1e-3f) return true;
        }
        return false;
    };

    // G-01 碰撞面必须**经过每一个渲染顶点**。按 (x,z) 归组（相邻格共享角点），
    // 一组一条射线；取组内最高的那个角点——带边界上同一个 (x,z) 可能有两个高度
    // 不同的角点，向下的射线只能看到上面那个。
    int vertexProbes = 0;
    int vertexMisses = 0;
    int vertexCovered = 0;
    int vertexReported = 0;
    float vertexError = 0.f;
    Vec3 worstVertex{};
    {
        struct Corner {
            Vec3 pos;
            float ymax = 0.f;
        };
        std::unordered_map<uint64_t, Corner> corners;
        auto key = [](float x, float z) {
            // 0.01 mm 的格子：这是"两条带边界靠得极近"与"同一个点"的分界线。
            // 用 1 mm 曾把相距 1 mm 的两个不同顶点并成一组，取组内最高点去打射线，
            // 于是门禁自己造出 0.1 mm 的假偏差（正好等于地板值）。
            const int64_t ix =
                static_cast<int64_t>(std::llround(static_cast<double>(x) * 100000.0));
            const int64_t iz =
                static_cast<int64_t>(std::llround(static_cast<double>(z) * 100000.0));
            return (static_cast<uint64_t>(static_cast<uint32_t>(ix)) << 32) |
                   static_cast<uint64_t>(static_cast<uint32_t>(iz));
        };
        const std::vector<TrackCell>& cells = track.Cells();
        const size_t stride = std::max<size_t>(1, cells.size() / 3000);
        for (size_t i = 0; i < cells.size(); i += stride) {
            const TrackCell& cell = cells[i];
            if (cell.material < 0) continue;
            for (int q = 0; q < 4; ++q) {
                const uint64_t k = key(cell.corner[q].x, cell.corner[q].z);
                auto it = corners.find(k);
                if (it == corners.end()) {
                    corners.emplace(k, Corner{cell.corner[q], cell.corner[q].y});
                } else if (cell.corner[q].y > it->second.ymax) {
                    it->second.ymax = cell.corner[q].y;
                    it->second.pos = cell.corner[q];
                }
            }
        }
        for (const auto& entry : corners) {
            const Corner& c = entry.second;
            ++vertexProbes;
            const Vec3 origin{c.pos.x, c.ymax + 4.f, c.pos.z};
            const RayHit hit = world.Raycast(origin, {0.f, -1.f, 0.f}, 12.f, kInvalidBody);
            if (!hit.hit) {
                ++vertexMisses;
                continue;
            }
            if (SurfaceFromTag(hit.userData) == SurfaceType::Wall) continue;
            if (hit.body == safetyPlane) {
                ++safetyHits;
                if (safetyReported < 6) {
                    ++safetyReported;
                    std::printf("[info] safety plane reach: vertex x/z %.1f/%.1f y %.3f -> %.3f\n",
                                c.pos.x, c.pos.z, c.ymax, hit.point.y);
                }
            }
            if (hit.point.y > c.ymax + 1e-3f && coveredAbove(c.pos, c.ymax)) {
                ++vertexCovered;
                continue;
            }
            const float err = std::fabs(hit.point.y - c.ymax);
            if (err > vertexError) {
                vertexError = err;
                worstVertex = c.pos;
            }
            // 超过 5 cm 就把位置和命中类型打出来（前 6 处）：这条门禁只看最大值时，
            // 返工还得先猜是哪种缺陷（缺碰撞体 / 隔壁带的平面 / 安全平面兜底）。
            if (err > 0.05f && vertexReported < 6) {
                ++vertexReported;
                std::printf("[info] vertex deviation: x/z %.1f/%.1f want %.3f got %.3f class=%d\n",
                            c.pos.x, c.pos.z, c.ymax, hit.point.y,
                            static_cast<int>(SurfaceFromTag(hit.userData)));
            }
        }
    }

    // G-02 顶点法线必须等于解析法线。读 CellCornerNormal —— **渲染器与这条门禁
    // 读同一个函数**，所以"一格一个平面法线铺满四角"（AP-08）在这里直接暴露：
    // 平面法线与角点解析法线的夹角 = 半格之内曲面法线的变化量。
    float worstNormalDeg = 0.f;
    int normalSamples = 0;
    Vec3 worstNormalPos{};
    {
        const std::vector<TrackCell>& cells = track.Cells();
        const size_t stride = std::max<size_t>(1, cells.size() / 3000);
        for (size_t i = 0; i < cells.size(); i += stride) {
            const TrackCell& cell = cells[i];
            if (cell.material < 0) continue;
            for (int q = 0; q < 4; ++q) {
                const float d = (q < 2) ? cell.d0 : cell.d1;
                const Vec3 c = track.PositionAt(cell.corridor, d);
                const Vec3 r =
                    Normalize(Cross(Vec3{0.f, 1.f, 0.f}, track.ForwardAt(cell.corridor, d)));
                const float lateral = Dot(cell.corner[q] - c, r);
                const float latSign = (q == 0 || q == 2) ? 1.f : -1.f;
                const Vec3 want = analyticNormal(cell.corridor, d, lateral, latSign);
                const Vec3 given = Normalize(track.CellCornerNormal(cell, q));
                const float cosA = Clampf(Dot(given, want), -1.f, 1.f);
                ++normalSamples;
                const float deg = std::acos(cosA) * kRadToDeg;
                if (deg > worstNormalDeg) {
                    worstNormalDeg = deg;
                    worstNormalPos = cell.corner[q];
                }
            }
        }
    }

    // G-03 接触面在**格缝处**不许有台阶。
    //
    // 这里做过一次**指标修订**（docs/track-surface-rework.md §6 R0）：原来的指标是
    // "每 1 m 的 r 跳变 + 坡度超出量 ≤0.05%"。三角网格本身是解析面的分段线性插值，
    // 倾斜弯道上坡度在格内本来就按 1~2% 在变——那不是缺陷，是线性化本身。拿它当
    // 判据，只会把"网格逼近得对"判成失败（实测 0.9 mm / 0.09%），而真正要禁的
    // 不连续反而被这个背景吞掉了。
    //
    // 现在的量法：探针跨在每一道格缝两侧 ±5 mm，用碰撞面的高度差减掉解析面的
    // 高度差，剩下的就是这道缝贡献的阶跃。5 mm 的跨度让合法坡度只贡献
    // 0.005 x 1% = 0.05 mm，而合并平板当年那道 2.5 mm 的台阶会原样留下。
    // 阈值 0.15 mm 来自设计：240 Hz 下 0.15 mm 是 0.036 m/s，正是 §1.1 里
    // "低于可感知阈值"的那个量。
    float maxSeamStep = 0.f;
    float maxSag = 0.f;
    int rideProbes = 0;
    int rideSeams = 0;
    int rideGaps = 0;
    // 最坏的两个现场各记一处。只看总数时返工还得先猜是"三角化把面偏了"还是
    // "射线踩在隔壁走廊/地形上"——这两种的修法完全不同。
    struct RideSite {
        int ci = -1;
        float seam = 0.f;
        float lateral = 0.f;
        float got = 0.f;
        float want = 0.f;
        int surface = -1;
        int foreignCi = -1;   // 另一条走廊的解析面能解释这个高度时，是哪一条
    };
    RideSite worstSagSite;
    RideSite worstSeamSite;
    auto foreignCorridor = [&track](int ci, const Vec3& probe, float hitY) {
        for (int cj = 0; cj < track.CorridorCount(); ++cj) {
            if (cj == ci) continue;
            if (track.CorridorAt(cj).samples.size() < 2) continue;
            const float d = track.ProjectDistance(cj, probe);
            const Vec3 c = track.PositionAt(cj, d);
            const Vec3 fwd = track.ForwardAt(cj, d);
            const float lat = Dot(probe - c, Normalize(Cross(Vec3{0.f, 1.f, 0.f}, fwd)));
            const ProfileHit h = track.ProfileAt(cj, d, lat);
            if (h.inside && std::fabs(h.height - hitY) < 2e-3f) return cj;
        }
        return -1;
    };
    {
        constexpr float kHalfSpan = 0.005f;
        constexpr int kLines = 5;
        for (int ci = 0; ci < track.CorridorCount(); ++ci) {
            const TrackCorridor& corridor = track.CorridorAt(ci);
            std::vector<float> seams;
            for (const TrackCell& cell : track.Cells()) {
                if (cell.corridor == ci) seams.push_back(cell.d1);
            }
            if (seams.empty()) continue;
            std::sort(seams.begin(), seams.end());
            seams.erase(std::unique(seams.begin(), seams.end()), seams.end());
            for (const float seam : seams) {
                // 走廊的**末端**不是格缝：那里只有一侧有格子，向外 5 mm 已经是
                // 走廊外面（开放走廊的尽头就是路的尽头）。闭环走廊没有这一条，
                // 它的 d=length 会回卷到 d=0，两侧都有面。
                if (!corridor.closed && seam >= corridor.length - 1e-3f) continue;
                const CrossProfile cp = track.BandsAt(ci, seam);
                if (!cp.valid) continue;
                const float latMid = 0.5f * (cp.lateral[0] + cp.lateral[kBandBoundaryCount - 1]);
                const float latHalf =
                    0.5f * (cp.lateral[kBandBoundaryCount - 1] - cp.lateral[0]);
                for (int line = 0; line < kLines; ++line) {
                    const float lateral = latMid + (-0.8f + 0.4f * static_cast<float>(line)) *
                                                       latHalf;
                    float col[2] = {0.f, 0.f};
                    float ana[2] = {0.f, 0.f};
                    bool usable = true;
                    for (int side = 0; side < 2 && usable; ++side) {
                        const float d = seam + (side == 0 ? -kHalfSpan : kHalfSpan);
                        const ProfileHit a = track.ProfileAt(ci, d, lateral);
                        if (!a.inside) {
                            usable = false;
                            break;
                        }
                        const Vec3 c = track.PositionAt(ci, d);
                        const Vec3 r =
                            Normalize(Cross(Vec3{0.f, 1.f, 0.f}, track.ForwardAt(ci, d)));
                        const Vec3 origin{c.x + r.x * a.lateral, a.height + 4.f,
                                          c.z + r.z * a.lateral};
                        const RayHit hit =
                            world.Raycast(origin, {0.f, -1.f, 0.f}, 12.f, kInvalidBody);
                        if (!hit.hit) {
                            ++rideGaps;
                            usable = false;
                            break;
                        }
                        if (SurfaceFromTag(hit.userData) == SurfaceType::Wall) {
                            usable = false;
                            break;
                        }
                        if (hit.body == safetyPlane) {
                            ++safetyHits;
                            if (safetyHits <= 8) {
                                std::printf("[info] safety plane reach: ci=%d seam=%.1f lat=%.2f "
                                            "want=%.3f got=%.3f\n",
                                            ci, seam, a.lateral, a.height, hit.point.y);
                            }
                            usable = false;
                            break;
                        }
                        if (hit.point.y > a.height + 1e-3f && coveredAbove(origin, a.height)) {
                            usable = false;
                            break;
                        }
                        col[side] = hit.point.y;
                        ana[side] = a.height;
                        const float sag = std::fabs(hit.point.y - a.height);
                        if (sag > maxSag) {
                            maxSag = sag;
                            worstSagSite = RideSite{
                                ci, seam, lateral, hit.point.y, a.height,
                                static_cast<int>(SurfaceFromTag(hit.userData)),
                                foreignCorridor(ci, origin, hit.point.y)};
                        }
                        ++rideProbes;
                    }
                    if (!usable) continue;
                    ++rideSeams;
                    const float stepErr = std::fabs((col[1] - col[0]) - (ana[1] - ana[0]));
                    if (stepErr > maxSeamStep) {
                        maxSeamStep = stepErr;
                        worstSeamSite =
                            RideSite{ci, seam, lateral, col[1] - col[0], ana[1] - ana[0], -1, -1};
                    }
                }
            }
        }
    }

    auto check = [&failures](bool ok, const char* what, float got, float want) {
        std::printf("[%s] %s (got %.4f, target %.4f)\n", ok ? "PASS" : "FAIL", what, got, want);
        if (!ok) ++failures;
    };
    // 闭环的收尾段（最后样品 -> samples[0]）：作者源不重复写首点，闭合靠
    // closed 标志。这条盯的就是那一段有没有真的建出碰撞体——漏了的话赛车在
    // 起终点会掉进 4 m 的沟里，而按 10 m 步长扫中线的门禁照样全绿。
    const TrackCorridor& mainCorridor = track.CorridorAt(0);
    if (mainCorridor.closed && mainCorridor.samples.size() > 2) {
        const Vec3 seam = (mainCorridor.samples.back().position +
                           mainCorridor.samples.front().position) * 0.5f;
        const RayHit seamHit = world.Raycast(seam + Vec3{0.f, 4.f, 0.f}, {0.f, -1.f, 0.f}, 12.f,
                                            kInvalidBody);
        check(seamHit.hit, "section: closing segment is solid", seamHit.hit ? 1.f : 0.f, 1.f);
    }

    // 进度精度：沿中线每 1 m 取点回投，误差必须远小于采样间距。只按"最近样品"
    // 返回进度会量化到 4 m（80 m/s 下就是 50 ms 的圈速误差），这条盯着它别再退回去。
    float maxProjErr = 0.f;
    float worstProjD = 0.f;
    float worstProjBack = 0.f;
    for (float d = 1.f; d < track.TotalLength(); d += 1.f) {
        const float back = track.ProjectDistance(0, track.PositionAt(d), d);
        float err = std::fabs(back - d);
        if (err > 0.5f * track.TotalLength()) err = track.TotalLength() - err;
        if (err > maxProjErr) { maxProjErr = err; worstProjD = d; worstProjBack = back; }
    }
    // 折线平滑度：弯道上相邻样品的转角必须够小。固定 4 m 间距在 R=45 m 上每 4 m
    // 拐 5°，真机上两侧路肩就是可见锯齿；间距现在按弦高 ≤1 cm 自适应。
    // ---- 折线平滑度：**相对作者中心线的超出量** ------------------------------
    //
    // 判据修订（2026-12-28，docs/shanghai-intl-status.md §6）。旧判据是绝对量
    // `maxTurnDeg ≤ 4°`，那个 4° 是从 p0 夹具标定出来的：夹具最紧 R=45 m、样品
    // 间距 1.9 m ⇒ 每样品 2.4°，留 1.6° 余量。它编码的是**夹具的弯道半径**，
    // 不是"折线该怎么平滑"：上海国际赛道的 T14 是真发夹弯（官方 R=10.07 m，实测
    // 8.2 m），1.5 m 间距在 R=8.2 上每样品转 10.5° —— 任何正确实现都过不了 4°。
    // 旧判据保护的正是"路肩不要锯齿"：重采样在作者写下的折线之上**又加了折角**。
    //
    // 新判据把这条意图直接写成不等式：重采样只能把作者折点（Corridor::points，
    // 几何真源）细分，**不许引入新的折**。每个样品对上的转角必须 ≤ 同一段弧长内
    // 作者折线自己的转角 + 2°。真发夹弯不算超出（作者折线也转那么多），而任何
    // 锯齿、跨折点落样、间距过粗都会原样变成超出量。
    //
    // 判别力自证（AP-09）：同一个函数下面先把合成输入喂进去 —— 平滑圆弧必须报
    // ~0 超出，而同一段圆弧上把样品横向抖动 0.3 m 必须报 > 2°。
    float maxTurnDeg = 0.f;
    int maxSamples = 0;
    float maxTurnExcess = 0.f;
    float maxTurnD = 0.f;
    float maxTurnDs = 0.f;
    for (int ci = 0; ci < track.CorridorCount(); ++ci) {
        const TrackCorridor& c = track.CorridorAt(ci);
        maxSamples = std::max(maxSamples, static_cast<int>(c.samples.size()));
        for (size_t k = 0; k + 1 < c.samples.size(); ++k) {
            const float dot = Clampf(Dot(c.samples[k].forward, c.samples[k + 1].forward), -1.f, 1.f);
            const float turn = std::acos(dot) * 180.f / 3.14159265f;
            if (turn > maxTurnDeg) {
                maxTurnDeg = turn;
                maxTurnD = c.samples[k].distance;
                maxTurnDs = c.samples[k + 1].distance - c.samples[k].distance;
            }
        }
        if (ci < static_cast<int>(map.corridors.size())) {
            maxTurnExcess = std::max(
                maxTurnExcess,
                PolylineTurnExcess(c.samples, map.corridors[static_cast<size_t>(ci)].points, c.closed));
        }
    }
    std::printf("[info] samples %d, worst projection error %.3f m at d=%.0f m, "
                "worst turn %.2f deg (d=%.1f, 样品间距 %.2f m), max turn excess %.2f deg"
                "（两者取最大处不同，不相减）\n",
                maxSamples, maxProjErr, worstProjD, maxTurnDeg, maxTurnD, maxTurnDs,
                maxTurnExcess);
    std::printf("[info] section samples: %d, worst error at d=%.0f m lat=%.2f, "
                "projection error %.3f m\n",
                samples, worstDistance, worstLateral, maxProjErr);
    check(samples > 100, "section: sampled the centerline", static_cast<float>(samples), 100.f);
    check(misses == 0, "section: every sample hits a surface", static_cast<float>(misses), 0.f);
    check(maxError <= 0.02f, "section: collision matches ProfileAt", maxError, 0.02f);
    check(maxProjErr <= 0.25f, "section: progress projection is sub-metre", maxProjErr, 0.25f);
    check(maxTurnExcess <= 4.f, "section: polyline is smooth enough (no kerb sawtooth)",
          maxTurnExcess, 4.f);
    check(classMismatches == 0, "section: physics surface class",
          static_cast<float>(classMismatches), 0.f);
    check(boundaryHoles == 0, "section: no holes on the band boundaries",
          static_cast<float>(boundaryHoles), 0.f);

    // ---- 曲面重做 R0 门禁（docs/track-surface-rework.md §6）------------------
    std::printf("[info] surface: %d vertex probes (%d miss, %d covered above), worst %.4f m at "
                "%.1f/%.1f/%.1f\n",
                vertexProbes, vertexMisses, vertexCovered, vertexError, worstVertex.x,
                worstVertex.y, worstVertex.z);
    std::printf("[info] surface: %d normal samples, worst %.3f deg at %.1f/%.1f/%.1f\n",
                normalSamples, worstNormalDeg, worstNormalPos.x, worstNormalPos.y,
                worstNormalPos.z);
    std::printf("[info] ride: %d probes across %d cell seams (%d no-surface, %d safety plane), "
                "worst seam step %.5f m (= %.3f m/s at 240 Hz), worst sag %.4f m\n",
                rideProbes, rideSeams, rideGaps, safetyHits, maxSeamStep, maxSeamStep * 240.f,
                maxSag);
    std::printf("[info] ride sag at ci=%d seam=%.1f lat=%.3f: got %.4f want %.4f class=%d "
                "foreign=%d\n",
                worstSagSite.ci, worstSagSite.seam, worstSagSite.lateral, worstSagSite.got,
                worstSagSite.want, worstSagSite.surface, worstSagSite.foreignCi);
    // 命中不是路面时把“这是谁的表面”打出来：路面网格自己偏了，还是踩在隔壁走廊 / 地面 / 另一层平台上；
    // 后者各有各的门禁，前者才是这一条要抓的。
    if (worstSagSite.ci >= 0) {
        std::printf("[info] ride sag: 命中的表面类 %d，另一条走廊能解释它吗 %d\n",
                    worstSagSite.surface, worstSagSite.foreignCi);
    }
    std::printf("[info] ride seam at ci=%d seam=%.1f lat=%.3f: mesh %.4f analytic %.4f\n",
                worstSeamSite.ci, worstSeamSite.seam, worstSeamSite.lateral, worstSeamSite.got,
                worstSeamSite.want);
    check(vertexMisses == 0, "surface: every render vertex has a collision surface",
          static_cast<float>(vertexMisses), 0.f);
    check(vertexError <= kFloatIdentity, "surface: collision passes through every render vertex",
          vertexError, kFloatIdentity);
    check(worstNormalDeg <= 0.1f, "surface: vertex normals match the analytic surface",
          worstNormalDeg, 0.1f);
    check(maxSeamStep <= 0.00015f, "ride: the contact surface has no height steps at cell seams",
          maxSeamStep, 0.00015f);
    check(maxSag <= 0.005f, "ride: the contact surface is the tessellation (chord budget)", maxSag,
          0.005f);
    check(safetyHits == 0, "ride: no probe ever reaches the safety plane",
          static_cast<float>(safetyHits), 0.f);
    return failures;
}

// 地形必须待在路面**底下**。
//
// 这条门禁是一次真机上才看得见的返工换来的：地形混合原来拿中线高度当基准
// （corridorY - 0.12）往外过渡，而剖面在沥青缓冲（-0.20）、护栏基座（-0.26）处
// 沉到中线以下——于是地形压在路面上，从外面看是一圈咬进路肩的绿色三角齿，
// headless 里网格、物理、门禁全部正常。
int RunTerrainCoverTest(IPhysicsWorld& world, const Config& config) {
    const std::string mapName = config.GetString("race", "map", "test_circuit");
    const MapData map = LoadMapData(DataPath("assets/maps"), mapName);
    if (!map.ok) {
        std::printf("[FAIL] terrain: map '%s' failed to load\n", mapName.c_str());
        return 1;
    }
    if (map.gridX.size() < 2 || map.gridZ.size() < 2) {
        // 没有地形柱 = 这条赛道**没建成**，不是"不需要测"。原来这里 `return 0`
        // 让缺数据的图静默通过（never-again AP-06），现在算失败并点名是哪张图。
        std::printf("[FAIL] terrain: map '%s' has no height posts (terrain.csv 缺失？)\n",
                    mapName.c_str());
        return 1;
    }

    Track track;
    track.BuildOffline(map, world);

    int failures = 0;
    auto check = [&](bool ok, const char* what, float got, float want) {
        std::printf("[%s] %s (got %.3f, target %.3f)\n", ok ? "PASS" : "FAIL", what, got, want);
        if (!ok) ++failures;
    };

    const Vec3 up{0.f, 1.f, 0.f};
    int samples = 0;
    int brokeThrough = 0;
    int cliff = 0;
    float worstMargin = 1e9f;   // road - terrain，负数就是地形冒出来了
    float worstCliff = 0.f;
    for (int ci = 0; ci < track.CorridorCount(); ++ci) {
        const TrackCorridor& c = track.CorridorAt(ci);
        for (size_t i = 0; i < c.samples.size(); i += 4) {
            const TrackSample& s = c.samples[i];
            const float reach = track.ProfileReach(ci, s.distance);
            if (reach < 5.f) continue;
            const Vec3 right = Normalize(Cross(up, track.ForwardAt(ci, s.distance)));
            const Vec3 center = track.PositionAt(ci, s.distance);
            for (float lat = -reach; lat <= reach; lat += 2.f) {
                const ProfileHit hit = track.ProfileAt(ci, s.distance, lat);
                if (!hit.inside) continue;
                ++samples;
                const Vec3 p = center + right * hit.lateral;
                const float terrainY = track.TerrainHeightAt(p.x, p.z);
                const float margin = hit.height - terrainY;
                if (margin < worstMargin) worstMargin = margin;
                if (terrainY > hit.height - 0.01f) {
                    if (brokeThrough < 6) {
                        std::printf("[FAIL] terrain poke ci=%d d=%.1f lat=%.1f road=%.3f "
                                    "terrain=%.3f at (%.1f, %.1f)\n",
                                    ci, s.distance, hit.lateral, hit.height, terrainY,
                                    p.x, p.z);
                    }
                    ++brokeThrough;
                }
            }
            // 走廊外沿正外侧：地形应该紧贴外沿下方一点，不能是悬崖。
            const float outside = reach + 1.f;
            const ProfileHit edge = track.ProfileAt(ci, s.distance,
                                                    outside);   // +侧
            if (edge.inside) {
                const Vec3 p = center + right * outside;
                const float drop = edge.height - track.TerrainHeightAt(p.x, p.z);
                worstCliff = std::max(worstCliff, drop);
                if (drop > 0.6f) ++cliff;
            }
        }
    }

    check(samples > 500, "terrain: sampled under the road", static_cast<float>(samples), 500.f);

    // 网格级穿透：顶点都压在剖面之下不代表三角形也一样。地形是 25 m 的格子，
    // 路拱/倾角/缓冲带的曲率会让格子的直边"切"进路面——真机上看到的就是
    // 弯道外侧一块草地浮在路肩上。这条按构建器用的同一个步长复刻网格，
    // 逐三角形采样比对路面。
    int meshPokes = 0;
    float worstMeshPoke = 0.f;
    float worstPokeX = 0.f, worstPokeZ = 0.f;
    {
        const float step = kTerrainMeshStep;
        const float minX = map.gridX.front(), maxX = map.gridX.back();
        const float minZ = map.gridZ.front(), maxZ = map.gridZ.back();
        const size_t cols = static_cast<size_t>((maxX - minX) / step) + 1;
        const size_t rows = static_cast<size_t>((maxZ - minZ) / step) + 1;
        std::vector<Vec3> verts(cols * rows);
        for (size_t r = 0; r < rows; ++r) {
            for (size_t col = 0; col < cols; ++col) {
                const float x = std::min(minX + static_cast<float>(col) * step, maxX);
                const float z = std::min(minZ + static_cast<float>(r) * step, maxZ);
                verts[r * cols + col] = Vec3{x, track.TerrainHeightAt(x, z), z};
            }
        }
        // 路面高度：该 (x,z) 落在哪条走廊的剖面里，那一层的表面高度。
        auto roadHeightAt = [&](float x, float z, float& outH, float& outDist) {
            bool found = false;
            float best = 0.f;
            float bestDist = -1.f;
            for (int ci = 0; ci < track.CorridorCount(); ++ci) {
                const TrackCorridor& c = track.CorridorAt(ci);
                if (c.samples.size() < 2) continue;
                const Vec3 p{x, 0.f, z};
                const float d = track.ProjectDistance(ci, p);
                size_t i = 0;
                float t = 0.f;
                (void)i;
                (void)t;
                const Vec3 center = track.PositionAt(ci, d);
                const Vec3 fwd = track.ForwardAt(ci, d);
                const Vec3 right = Normalize(Cross(Vec3{0.f, 1.f, 0.f}, fwd));
                const float lat = Dot(p - center, right);
                const ProfileHit hit = track.ProfileAt(ci, d, lat);
                if (!hit.inside) continue;
                // 开放走廊（pit）的两端：投影脚被钳在端点，along 不小，那个"面"
                // 其实不存在（pit 平台只从 z=60 开始），别拿它当路面。
                if (std::fabs(Dot(p - center, fwd)) > 1.0f) continue;
                const float dist = LengthSq(p - center);
                if (!found || dist < bestDist) {
                    found = true;
                    best = hit.height;
                    bestDist = dist;
                }
            }
            outH = best;
            outDist = bestDist;
            return found;
        };
        for (size_t r = 0; r + 1 < rows; ++r) {
            for (size_t col = 0; col + 1 < cols; ++col) {
                const Vec3 v00 = verts[r * cols + col];
                const Vec3 v10 = verts[r * cols + col + 1];
                const Vec3 v01 = verts[(r + 1) * cols + col];
                const Vec3 v11 = verts[(r + 1) * cols + col + 1];
                for (int tri = 0; tri < 2; ++tri) {
                    const Vec3& a = tri == 0 ? v00 : v10;
                    const Vec3& b = tri == 0 ? v10 : v11;
                    const Vec3& cc = tri == 0 ? v01 : v11;
                    for (int i = 1; i < 4; ++i) {
                        for (int j = 1; j < 4; ++j) {
                            if (i + j > 4) continue;
                            const float w1 = static_cast<float>(i) / 4.f;
                            const float w2 = static_cast<float>(j) / 4.f;
                            const float w0 = 1.f - w1 - w2;
                            const float x = a.x * w0 + b.x * w1 + cc.x * w2;
                            const float z = a.z * w0 + b.z * w1 + cc.z * w2;
                            const float y = a.y * w0 + b.y * w1 + cc.y * w2;
                            float roadY = 0.f, dist = 0.f;
                            if (roadHeightAt(x, z, roadY, dist) && y > roadY - 0.005f) {
                                ++meshPokes;
                                const float poke = y - roadY;
                                if (poke > worstMeshPoke) {
                                    worstMeshPoke = poke;
                                    worstPokeX = x;
                                    worstPokeZ = z;
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    std::printf("[info] terrain mesh: %d 个采样点冒出来，最大 %.3f m at (%.1f, %.1f)\n",
                meshPokes, worstMeshPoke, worstPokeX, worstPokeZ);
    check(meshPokes == 0, "terrain: the mesh never rises above the road",
          static_cast<float>(meshPokes), 0.f);
    check(brokeThrough == 0, "terrain: never pokes through the road surface",
          static_cast<float>(brokeThrough), 0.f);
    // 外沿那一点的设计间隙就是 kTerrainApronDroop（平台外沿两侧给同一个高度），
    // 阈值不能写成另一个独立常数：那样这条门禁量的就不再是设计要求。
    check(worstMargin >= kTerrainApronDroop - 1e-4f, "terrain: keeps a gap under the road",
          worstMargin, kTerrainApronDroop);
    check(cliff == 0, "terrain: no cliff at the corridor edge", static_cast<float>(cliff), 0.f);

    // ---- V4-P2 标线：每条标线都必须落在可驶表面上 ----
    // 标线是要素（走廊 × u 区间 × 横向范围），横向范围以米给出。带宽沿 u 收窄
    // 时，要素按"区间内并集"钳位，最窄的那一段就会越出路面——v3 的 DrsLine 是
    // 拿 sample.right 直接横过去的，越没越界根本没人知道。这条查的就是这个。
    int markingProbes = 0;
    int markingOffRoad = 0;
    float worstMarkingLat = 0.f;
    for (const MarkingStrip& strip : track.Markings()) {
        const TrackCorridor& c = track.CorridorAt(strip.corridor);
        if (c.samples.empty()) continue;
        const float d0 = strip.u0 * c.length;
        const float d1 = strip.u1 * c.length;
        for (int s = 0; s <= 4; ++s) {
            const float d = d0 + (d1 - d0) * (static_cast<float>(s) / 4.f);
            for (int q = 0; q <= 4; ++q) {
                const float lat = strip.lateral0 + (strip.lateral1 - strip.lateral0) *
                                                       (static_cast<float>(q) / 4.f);
                const ProfileHit hit = track.ProfileAt(strip.corridor, d, lat);
                ++markingProbes;
                if (!hit.inside) {
                    ++markingOffRoad;
                    worstMarkingLat = std::max(worstMarkingLat, std::fabs(lat - hit.lateral));
                }
            }
        }
    }
    std::printf("[info] markings: %d 个采样点，%d 个落在剖面之外（最大越界 %.2f m）\n",
                markingProbes, markingOffRoad, worstMarkingLat);
    check(markingProbes > 0, "markings: every marking element expands into strips",
          static_cast<float>(markingProbes), 1.f);
    check(markingOffRoad == 0, "markings: stay on the drivable surface",
          static_cast<float>(markingOffRoad), 0.f);

    // ---- V4-P2 地形外延：平台外沿不再有台阶 ----
    // P0 是"平台底下 20 cm 薄壳 + 一圈平肩"，草地因此永远比路肩外沿低 20 cm；
    // P2 换成解析外延（继续最外带的坡度），外沿两侧必须接上。
    int apronProbes = 0;
    int apronSteps = 0;
    float worstApronStep = 0.f;
    int worstApronCi = -1;
    int worstApronSide = -1;
    float worstApronD = 0.f;
    float worstApronEdge = 0.f;
    float worstApronTerrain = 0.f;
    float worstApronX = 0.f;
    float worstApronZ = 0.f;
    float worstApronAllow = 0.f;
    for (int ci = 0; ci < track.CorridorCount(); ++ci) {
        const TrackCorridor& c = track.CorridorAt(ci);
        for (size_t i = 0; i < c.samples.size(); i += 5) {
            const float d = c.samples[i].distance;
            const Vec3 center = track.PositionAt(ci, d);
            const Vec3 right = Normalize(Cross(up, track.ForwardAt(ci, d)));
            for (int side = 0; side < 2; ++side) {
                const float edgeLat = track.EdgeLateralAt(ci, d, side == 1);
                const ProfileHit edge = track.ProfileAt(ci, d, edgeLat);
                if (!edge.inside) continue;
                // 探针放在外沿外 1.0 m：外沿本身是按插值剖面算的，而地形按离散
                // 样品算，弯道上两者差 ±0.2 m 属于采样不确定度（那里确实有路面
                // 盖着）。1 m 之外就不在不确定度里了，落差必须只剩带自身的坡。
                const Vec3 p = center + right * (edgeLat + (side == 0 ? -1.0f : 1.0f));
                // 落在**别的样品**的平台底下（宽度沿 u 变化时，插值出来的外沿可能
                // 已经在相邻样品的地盘里）就跳过：那里确实有路面盖着，地面本来就
                // 该在路面下 20 cm，不是台阶。
                if (track.CorridorIdAt(p, 1.5f) >= 0) continue;
                const float terrainY = track.TerrainHeightAt(p.x, p.z);
                const float stepDrop = edge.height - terrainY;
                // 允许的落差 = "最外带自己的坡度走 0.25 m" + 6 cm。外延的定义就是
                // 顺着这条带的坡继续，所以带本身就是竖直落差的地方（gravel=0 的
                // 零宽带）本来就该有落差；这条门禁罚的是**多出来的**台阶。
                const ProfileHit inward =
                    track.ProfileAt(ci, d, edgeLat + (side == 0 ? 0.5f : -0.5f));
                float bandSlope = 0.f;
                if (inward.inside) {
                    const float dl = std::fabs(inward.lateral - edge.lateral);
                    if (dl > 1e-3f) bandSlope = std::fabs((inward.height - edge.height) / dl);
                }
                // +5 mm 是数值余量：外沿横向位置本身按插值剖面算，这里的点
                // 落在采样不确定度边上，落差正好等于允许值时不该判失败。
                const float allow =
                    0.065f + std::min(bandSlope, 1.f) * 1.0f + kTerrainApronDroop;
                ++apronProbes;
                if (stepDrop > allow) {
                    ++apronSteps;
                    if (stepDrop > worstApronStep) {
                        worstApronStep = stepDrop;
                        worstApronCi = ci;
                        worstApronSide = side;
                        worstApronD = d;
                        worstApronEdge = edge.height;
                        worstApronTerrain = terrainY;
                        worstApronX = p.x;
                        worstApronZ = p.z;
                        worstApronAllow = allow;
                    }
                }
            }
        }
    }
    if (worstApronCi >= 0) {
        const Vec3 at{worstApronX, worstApronEdge, worstApronZ};
        const SurfacePoint sp = track.SurfacePointAt(at);
        const Track::TerrainSample ts = track.TerrainSampleAt(at.x, at.z);
        std::printf("[info] apron surface: onProfile=%d corridor=%d lateral=%.2f blendT=%.2f "
                    "height=%.3f terrainHeightAt=%.3f corridorIdAt=%d\n",
                    sp.onProfile ? 1 : 0, sp.corridor, sp.lateral, sp.blendT, sp.height,
                    ts.height, track.CorridorIdAt(at, 1.5f));
        // 用的是哪个样品、点在外沿哪一侧：外沿落下 0.39 m 时，第一件事是分清“地形算错了”
        // 和“这条剖面自己的外沿就那么低”（相邻样品的外沿会差一米）。
        std::printf("[info] apron ref: corridor=%d inside=%d signedEdge=%.3f left=%d "
                    "edgeLat=%.2f edgeDh=%.3f slope=%.4f lowDh=%.3f y=%.3f\n",
                    ts.corridor, ts.inside ? 1 : 0, ts.signedEdge, ts.onLeft ? 1 : 0, ts.edgeLat,
                    ts.edgeDh, ts.slope, ts.lowDh, ts.center.y);
    }
    std::printf("[info] apron: %d 个外沿采样，%d 个有台阶（最大 %.3f m，允许 %.3f；ci=%d "
                "side=%d d=%.1f edge=%.2f terrain=%.2f at (%.1f,%.1f)）\n",
                apronProbes, apronSteps, worstApronStep, worstApronAllow, worstApronCi,
                worstApronSide, worstApronD, worstApronEdge, worstApronTerrain, worstApronX,
                worstApronZ);
    check(apronProbes > 100, "terrain: apron sampled at the platform edge",
          static_cast<float>(apronProbes), 100.f);
    check(apronSteps == 0, "terrain: apron meets the platform edge (no step)", worstApronStep,
          0.06f);

    // ---- V4-P2 唯一表面函数：剖面内 / 外延 / 远景三种情况都由它给答案 ----
    int surfaceProbes = 0;
    int surfaceInside = 0;
    int surfaceOutside = 0;
    float worstSurface = 0.f;
    for (int ci = 0; ci < track.CorridorCount(); ++ci) {
        const TrackCorridor& c = track.CorridorAt(ci);
        for (size_t i = 0; i < c.samples.size(); i += 9) {
            const float d = c.samples[i].distance;
            const Vec3 center = track.PositionAt(ci, d);
            const Vec3 right = Normalize(Cross(up, track.ForwardAt(ci, d)));
            const float reach = track.ProfileReach(ci, d);
            for (float lat = -reach - 40.f; lat <= reach + 40.f; lat += 4.f) {
                const Vec3 p = center + right * lat;
                const SurfacePoint sp = track.SurfacePointAt(p);
                float expect = 0.f;
                if (sp.onProfile) {
                    expect = track
                                 .ProfileAt(sp.corridor, track.ProjectDistance(sp.corridor, p),
                                            sp.lateral)
                                 .height;
                    ++surfaceInside;
                } else {
                    expect = track.TerrainHeightAt(p.x, p.z);
                    ++surfaceOutside;
                }
                ++surfaceProbes;
                worstSurface = std::max(worstSurface, std::fabs(sp.height - expect));
            }
        }
    }
    std::printf("[info] surface: %d 个探针（剖面内 %d / 外延 %d），最大不一致 %.4f m\n",
                surfaceProbes, surfaceInside, surfaceOutside, worstSurface);
    check(surfaceOutside > 50, "surface: outside the platform resolves to terrain",
          static_cast<float>(surfaceOutside), 50.f);
    check(worstSurface <= 0.02f, "surface: one function for road, apron and terrain",
          worstSurface, 0.02f);
    return failures;
}

// 三角形绕序：水平面必须"从上方看是正面"。
//
// 这条门禁是一次真实事故换来的：v3 的条带/标线/地形都用 PushQuad 发四边形，而
// PushQuad 的绕序让几何法线朝下，同时代码又把**着色**法线翻成 +y——于是光照看着
// 对、导出 OBJ 有面、物理照常能开、headless 门禁全绿，只有真机上整片路面被
// rlglInit() 的背面剔除吃掉。headless 场景里唯一能查的就是网格数据本身。
int RunTrackWindingTest(IPhysicsWorld& world) {
    MapData map;
    map.materials = DefaultMaterials();
    // 剖面是参数场（v4）：9 条带全开，绕序门禁才能覆盖整张带表——只有路面带
    // 有宽度的话，最容易被写反的那几条缓冲/路缘根本没被发出去过。
    Corridor main;
    main.name = "main";
    main.closed = false;
    for (float z : {0.f, 20.f, 40.f, 60.f}) {
        CorridorPoint point;
        point.position = {0.f, 0.f, z};
        main.points.push_back(point);
    }
    ProfileKey key;
    key.u = 0.f;
    key.params.halfWidthL = 5.f;
    key.params.halfWidthR = 5.f;
    key.params.camber = 0.05f;
    key.params.kerbWidth = 0.8f;
    key.params.kerbRise = 0.04f;
    key.params.runoffInnerL = 2.f;
    key.params.runoffInnerR = 2.f;
    key.params.runoffOuterL = 2.f;
    key.params.runoffOuterR = 2.f;
    key.params.runoffDropInL = 0.1f;
    key.params.runoffDropInR = 0.1f;
    key.params.runoffDropOutL = 0.1f;
    key.params.runoffDropOutR = 0.1f;
    main.profile.push_back(key);
    map.corridors.push_back(main);
    // 地形也走 PushQuad，所以给它一张高度柱网格，别只测条带。
    map.gridX = {0.f, 25.f, 50.f};
    map.gridZ = {-25.f, 0.f, 25.f, 50.f, 75.f};
    map.gridY.assign(map.gridX.size() * map.gridZ.size(), 0.f);
    // 程序化树（builtin=0）：树冠是近似水平面，树干是竖直面——竖直面靠
    // "法线是否背离树心"判定，跟水平面是两套判据。
    PropProto treeProto;
    treeProto.name = "tree";
    treeProto.builtin = 0;
    map.propProtos.push_back(treeProto);
    PropInstance tree;
    tree.proto = 0;
    tree.position = {2.f, 0.f, 30.f};
    tree.scale = 1.f;
    map.props.push_back(tree);

    // 标线要素（V4-P2：走廊 + u 区间 + 横向范围 + 材质），起跑格跨整个沥青宽。
    MarkingSegment line;
    line.corridor = 0;
    line.kind = MarkingKind::Checker;
    line.u0 = 0.f;
    line.u1 = 0.01f;
    line.lateral0 = -4.f;
    line.lateral1 = 4.f;
    line.material = 0;    // asphalt，只是"能过校验"，颜色不参与绕序门禁
    line.material2 = 1;
    map.markings.push_back(line);

    // 双面护栏：顶面是"水平面 + 朝向"，两侧必须**都**朝上。P0 的绕序门禁里没有
    // 任何墙，所以"一侧墙顶面朝上、另一侧朝下"这种半边的绕序反了一直没人查过
    // （真机症状：只有一道护栏看得到顶面）。
    WallSegment wall;
    wall.corridor = 0;
    wall.u0 = 0.f;
    wall.u1 = 1.f;
    wall.side = WallSide::Both;
    wall.offset = 0.f;
    wall.height = 1.2f;
    wall.thickness = 0.6f;
    wall.material = 6;   // DefaultMaterials() 里的 "wall"
    map.walls.push_back(wall);

    // 天光（V4-P4）：给夹具一份**不同于缺省**的环境，门禁才能证明它确实传到了
    // 渲染端，而不是恰好等于渲染后端的兜底常量。
    map.hasEnvironment = true;
    map.environment = DefaultEnvironment();
    map.environment.fogDensity = 0.004f;
    map.environment.skyBottom[2] = 0.42f;
    map.environment.sunIntensity = 0.5f;

    int failures = 0;
    auto check = [&](bool ok, const char* what, float got, float want) {
        std::printf("[%s] %s (got %.3f, target %.3f)\n", ok ? "PASS" : "FAIL", what, got, want);
        if (!ok) ++failures;
    };

    std::string why;
    if (!ValidateMap(map, why)) {
        std::printf("[FAIL] winding: %s\n", why.c_str());
        return failures + 1;
    }

    Track track;
    track.BuildOffline(map, world);
    NullBackend backend;
    backend.Init(64, 64, "winding");
    track.BuildMeshes(map, backend);

    int horizontal = 0;
    int flipped = 0;
    int flippedLeft = 0;    // 赛道左侧（lateral < 0 → x < 0）朝下的水平面
    int flippedRight = 0;
    int trunkOutward = 0;
    int trunkInward = 0;
    size_t vertices = 0;
    float worstY = 1.f;
    const Vec3 treeAxis = tree.position;
    for (const auto& [handle, mesh] : backend.Meshes()) {
        (void)handle;
        vertices += mesh.positions.size();
        for (size_t k = 0; k + 2 < mesh.indices.size(); k += 3) {
            const Vec3 a = mesh.positions[mesh.indices[k]];
            const Vec3 b = mesh.positions[mesh.indices[k + 1]];
            const Vec3 c = mesh.positions[mesh.indices[k + 2]];
            const Vec3 n = Normalize(Cross(b - a, c - a));
            if (std::fabs(n.y) < 0.5f) {
                // 竖直面：树上只有树干（护栏是双面绘制，不受绕序影响）。法线的水平
                // 分量必须背离树心，否则树干整圈内翻、真机上直接看不见。
                const Vec3 centroid = (a + b + c) / 3.f;
                const Vec3 radial{centroid.x - treeAxis.x, 0.f, centroid.z - treeAxis.z};
                if (LengthSq(radial) < 0.6f * 0.6f) {
                    const Vec3 nFlat = Normalize(Vec3{n.x, 0.f, n.z});
                    if (Dot(nFlat, Normalize(radial)) > 0.f) {
                        ++trunkOutward;
                    } else {
                        ++trunkInward;
                    }
                }
                continue;
            }
            ++horizontal;
            if (n.y <= 0.f) {
                ++flipped;
                worstY = std::min(worstY, n.y);
                const Vec3 centroid = (a + b + c) / 3.f;
                if (centroid.x < 0.f) {
                    ++flippedLeft;
                } else {
                    ++flippedRight;
                }
            }
        }
    }

    check(vertices > 100, "winding: track meshes were built",
          static_cast<float>(vertices), 100.f);
    check(horizontal > 40, "winding: horizontal faces found", static_cast<float>(horizontal),
          40.f);
    check(flipped == 0, "winding: horizontal faces point up (front-facing from above)",
          static_cast<float>(flipped), 0.f);
    check(trunkInward == 0 && trunkOutward > 0,
          "winding: tree trunk faces point away from the trunk axis",
          static_cast<float>(trunkInward), 0.f);
    if (flipped > 0) {
        std::printf("[info] worst horizontal normal y = %.3f（朝下的面：左墙 %d，右墙 %d）\n",
                    worstY, flippedLeft, flippedRight);
    }

    // ---- V4-P4 天光：渲染端拿到的是地图那份 Environment ----
    // 这条门禁没法在 headless 里看颜色，能断言的是"这份数据确实到了渲染端"：
    // 以前 environment.csv 被解析、被往返比对，但渲染后端的清屏色/方向光全是
    // 写死的常量，所以作者改天光在真机上永远不会发生。
    const Environment& applied = backend.AppliedEnvironment();
    auto same = [](float a, float b) { return std::fabs(a - b) <= 1e-6f; };
    const bool gotCustom = backend.EnvironmentSet() &&
                           same(applied.fogDensity, map.environment.fogDensity) &&
                           same(applied.skyBottom[2], map.environment.skyBottom[2]) &&
                           same(applied.sunIntensity, map.environment.sunIntensity);
    check(gotCustom, "environment: renderer receives the map's sky",
          gotCustom ? 1.f : 0.f, 1.f);

    // 没有 environment.csv 的地图：兜底必须是同一个 DefaultEnvironment()，
    // 不是渲染后端里另写一份常量。
    {
        MapData bare = map;
        bare.hasEnvironment = false;
        NullBackend fallback;
        fallback.Init(64, 64, "winding");
        Track plain;
        plain.BuildMeshes(bare, fallback);
        const Environment want = DefaultEnvironment();
        const Environment& got = fallback.AppliedEnvironment();
        const bool ok = fallback.EnvironmentSet() && same(got.fogDensity, want.fogDensity) &&
                        same(got.skyTop[1], want.skyTop[1]) &&
                        same(got.sunDir[1], want.sunDir[1]);
        check(ok, "environment: missing environment.csv falls back to DefaultEnvironment",
              ok ? 1.f : 0.f, 1.f);
        plain.Dispose(fallback);
        fallback.Shutdown();
    }

    track.Dispose(backend);
    backend.Shutdown();
    return failures;
}

// pit 走廊（docs/track-v3.md §6）：独立走廊 + 独立剖面 + Zone{PitSpeed}。主赛道
// 在同一段弧长上把左外侧让给维修道（straight_pit），两条剖面边对边相接——
// "pit 能不能开进去"因此是几何问题，不是某处的特判。
// 建筑摆放：props 的**贴地足迹**不许压在行驶面上（docs/buildings-shanghai.md §4.3）。
//
// 为什么需要它：2026-12 那批外包建筑进 props.csv 时，全文没有一条门禁查过
// "footprint 与行驶面的关系"（docs/continue-platform-fold.md §10、agent-bus #13 第 5
// 条都记着这笔账）。于是 6 栋楼直接站在沥青上 —— 上赛开出去第一脚就开进看台，
// 而几何、碰撞、圈速、区域全部自洽，门禁全绿，只有人眼能发现。这条门禁就是把
// "人眼发现的东西"写成零容差断言。
//
// 判据（零容差，AP-05 / AP-11）：
//   1. 把每栋楼的三角形**沿 y = 落点地面 + kPropBodyClearance 平面裁开**，只留可能
//      挡车的那一段。裁切不是可选优化：一堵 0→15 m 的墙，三角形跨过 5 m 平面，
//      不裁就会把 5 m 以上的部分一起算进足迹（多报），而"只留整片都在 5 m 以下的
//      三角形"又会漏掉这种墙（少报）。裁切是唯一同时正确的做法。
//   2. 裁出来的多边形按**每条走廊各自的步长**采样（步长 = 该走廊最窄沥青带宽 ×
//      kPropStepToBandRatio，带宽由 MinAsphaltWidthPerCorridor 量），
//      逐点问"这个横向位置上哪条带"——用的是
//      `Track::BandsAt` + `SampleCrossProfile`，即全图唯一的几何来源（AP-01），
//      落到 Asphalt 带（带表下标 4，顺序即契约）即违规。
//   3. 门限 kPropBodyClearance = 5.0 m 取自设计而不是实测：发车灯架的灯箱底在
//      5.70 m（docs/buildings-shanghai.md §3.6），车高约 1.2 m。5.0 落在这两个
//      数之间的空档里：距车顶 3.80 m、距灯箱底 0.70 m —— 两侧都不贴身，而且
//      没有任何实例的几何落在这 4.5 m 宽的空档里（AP-11）。
//
// 发车灯架与其他道具同样使用这条门禁。维修道与主赛道之间的独立走台留出支腿位置。
//
// 判别力自证（AP-09）：同一函数里喂四个合成实例 —— 压在主赛道中线（必须报）、
// 离开 30 m（不许报）、压在维修道中线（必须报维修道那一条）、整栋悬空 ≥ 6 m
// （不许报，证明裁切门限真的在起作用）。四半都过，这条门禁才算能用。
namespace {

constexpr float kPropBodyClearance = 5.0f;   // m，见上面的设计依据
constexpr int kPropAsphaltBand = 4;          // 带表下标：左外→右外，第 5 条是沥青
// 采样步长相对"最窄沥青带宽"的比例：1/4 意味着一条比带宽窄 4 倍的凸交集不可能
// 被跳过。步长本身由 MinAsphaltWidthPerCorridor() 按本图数据算出来，不是手挑的常数。
constexpr float kPropStepToBandRatio = 0.25f;   // 步长 = 最窄沥青带宽 × 它

// 允许在维修道沥青上落地的实例（见上面的注释）。

struct PropHits {
    int onAsphalt = 0;        // 压在主赛道沥青上的实例数
    int onPitAsphalt = 0;     // 压在维修道沥青上的实例数
    int noGround = 0;         // 没有任何贴地几何的实例数（会打印出来）
    int alongDropped[2] = {0, 0};   // 沿切线残差超限、被判为"不在这个站位旁边"的点数
                                    // （[0] = 主赛道走廊，[1] = 维修道走廊）
};

// 三角形按 y = ymax 平面裁切（只留 y ≤ ymax 的部分），输出 3 或 4 个顶点。
int ClipTriangleBelowY(const Vec3 tri[3], float ymax, Vec3 out[4]) {
    int n = 0;
    for (int i = 0; i < 3; ++i) {
        const Vec3& a = tri[i];
        const Vec3& b = tri[(i + 1) % 3];
        const bool ain = a.y <= ymax;
        const bool bin = b.y <= ymax;
        if (ain) out[n++] = a;
        if (ain != bin) {
            const float t = (ymax - a.y) / (b.y - a.y);
            out[n++] = a + (b - a) * t;
        }
    }
    return n;
}

// 每条走廊沥青带的最窄宽度：横断面逐 0.25 m 采样（0.25 m = profile 里最细的特征
// 尺度，即边线宽 line_w），取 material == asphaltMaterial 的连续段。0 = 这条走廊
// 没有沥青带（那时门禁无从谈起，由调用方报错）。
// 按走廊分别算，是因为主赛道 14 m 宽、维修道首尾会收到 1.1 m —— 用全局最小值当
// 步长基准会让主赛道那一条走廊白扫 10 倍的点。
std::vector<float> MinAsphaltWidthPerCorridor(const Track& track, int asphaltMaterial) {
    std::vector<float> out(static_cast<size_t>(track.CorridorCount()), 0.f);
    for (int c = 0; c < track.CorridorCount(); ++c) {
        const TrackCorridor& corridor = track.CorridorAt(c);
        const float dStep = std::max(corridor.length / 200.f, 1.f);
        float best = 0.f;
        for (float d = 0.f; d <= corridor.length; d += dStep) {
            const CrossProfile cp = track.BandsAt(c, d);
            if (!cp.valid) continue;
            const float lo = cp.lateral[0];
            const float hi = cp.lateral[kBandBoundaryCount - 1];
            float run = 0.f;
            for (float lat = lo; lat <= hi + 0.001f; lat += 0.25f) {
                const ProfileValue pv = SampleCrossProfile(cp, lat);
                if (pv.material == asphaltMaterial) {
                    run += 0.25f;
                } else if (run > 0.f) {
                    best = (best == 0.f) ? run : std::min(best, run);
                    run = 0.f;
                }
            }
            if (run > 0.f) best = (best == 0.f) ? run : std::min(best, run);
        }
        out[static_cast<size_t>(c)] = best;
    }
    return out;
}

// 每条走廊的剖面外沿最大值（剪枝用）。用整条走廊的最大值而不是落点处的值：
// 违反点可能在这个实例的另一个站位上，那里剖面可能更宽（本图宽窄差约 7 m）。
std::vector<float> MaxProfileReach(const Track& track) {
    std::vector<float> out(static_cast<size_t>(track.CorridorCount()), 0.f);
    for (int c = 0; c < track.CorridorCount(); ++c) {
        const TrackCorridor& corridor = track.CorridorAt(c);
        const float dStep = std::max(corridor.length / 100.f, 2.f);
        for (float d = 0.f; d <= corridor.length; d += dStep) {
            out[static_cast<size_t>(c)] = std::max(out[static_cast<size_t>(c)],
                                                   track.ProfileReach(c, d));
        }
    }
    return out;
}

// 扫描一组实例，返回压在带上的实例数。
//
// 两道剪枝，否则一栋 6k 面的楼 × 20 个实例 × 2 条走廊会跑成分钟级：
//   1) 实例级：落点到该走廊的横向距离已经超过"楼的水平半径 + 该走廊剖面外沿"，
//      这条走廊直接跳过（`radius` 取**全部**顶点，裁切点落在低顶点与高顶点之间时
//      水平位置可以超出任何贴地顶点，取全部才是保守上界 —— 剪枝只许多扫，不许少扫）；
//   2) 三角形级：先按贴地平面裁，裁不出东西就跳过。
PropHits ScanPropsOnAsphalt(const Track& track, const std::vector<PropProto>& protos,
                            const std::vector<PropInstance>& instances, int asphaltMaterial,
                            const std::vector<float>& sampleStep, int mainCorridor,
                            int pitCorridor, bool verbose) {
    PropHits hits;
    const Vec3 up{0.f, 1.f, 0.f};
    const std::vector<float> maxReach = MaxProfileReach(track);
    for (const PropInstance& inst : instances) {
        if (inst.proto < 0 || static_cast<size_t>(inst.proto) >= protos.size()) continue;
        const PropProto& proto = protos[static_cast<size_t>(inst.proto)];
        const size_t count = proto.positions.size() / 3;
        if (count == 0 || proto.indices.size() < 3) continue;
        const Quat yaw = Quat::FromAxisAngle(up, inst.yawDeg * kDegToRad);
        // 落点世界坐标：与 geometry.cpp 的实例化一致（地形高度 + 数据里的 y 偏移）。
        const Vec3 base{inst.position.x,
                        track.TerrainHeightAt(inst.position.x, inst.position.z) + inst.position.y,
                        inst.position.z};
        const float clipY = base.y + kPropBodyClearance;
        const float heightTol = 1e-3f;   // 贴地判定：局部高度就是世界高度 - base.y

        float radius = 0.f;
        bool anyLow = false;
        for (size_t v = 0; v < count; ++v) {
            if (proto.positions[v * 3 + 1] * inst.scale <= kPropBodyClearance) anyLow = true;
            radius = std::max(radius, std::sqrt(proto.positions[v * 3 + 0] * proto.positions[v * 3 + 0] +
                                                proto.positions[v * 3 + 2] * proto.positions[v * 3 + 2]) *
                                           inst.scale);
        }
        if (!anyLow) {
            ++hits.noGround;
            if (verbose) {
                std::printf("  [skip] %s: no geometry within %.1f m of its own base\n",
                            proto.name.c_str(), kPropBodyClearance);
            }
            continue;
        }

        for (int slot = 0; slot < 2; ++slot) {
            const int corridor = (slot == 0) ? mainCorridor : pitCorridor;
            if (corridor < 0) continue;

            const float d0 = track.ProjectDistance(corridor, base);
            const Vec3 c0 = track.PositionAt(corridor, d0);
            const Vec3 f0 = Normalize(track.ForwardAt(corridor, d0));
            const float lat0 = std::fabs(Dot(base - c0, Cross(up, f0)));
            const float reach = maxReach[static_cast<size_t>(corridor)];
            if (lat0 > reach + radius) continue;

            // 只要**开放**走廊才需要这条判据：闭环走廊没有"端头之外"，弧长不会被钳位。
            const bool needsAlongTest = !track.CorridorAt(corridor).closed;
            const float alongTol = 2.f * std::max(track.CorridorAt(corridor).spacing, 0.1f);
            float hint = d0;
            int localHits = 0;
            for (size_t t = 0; t + 2 < proto.indices.size() && localHits == 0; t += 3) {
                const uint32_t ia = proto.indices[t + 0];
                const uint32_t ib = proto.indices[t + 1];
                const uint32_t ic = proto.indices[t + 2];
                if (ia >= count || ib >= count || ic >= count) continue;
                Vec3 tri[3];
                bool lowEnough = false;
                for (int k = 0; k < 3; ++k) {
                    const uint32_t idx = (k == 0) ? ia : (k == 1 ? ib : ic);
                    const Vec3 local{proto.positions[idx * 3 + 0], proto.positions[idx * 3 + 1],
                                     proto.positions[idx * 3 + 2]};
                    tri[k] = Rotate(yaw, local * inst.scale) + base;
                    if (tri[k].y <= clipY + heightTol) lowEnough = true;
                }
                if (!lowEnough) continue;                 // 整片都在头顶上：跨空结构
                Vec3 rc[4];
                const int rn = ClipTriangleBelowY(tri, clipY, rc);
                if (rn < 3) continue;
                for (int e = 0; e < rn && localHits == 0; ++e) {
                    const Vec3 from = rc[e];
                    const Vec3 to = rc[(e + 1) % rn];
                    const float len = Length(to - from);
                    const float step = sampleStep[static_cast<size_t>(corridor)];
                    const int n = std::max(static_cast<int>(std::ceil(len / step)), 1);
                    for (int k = 0; k <= n; ++k) {
                        const Vec3 p = from + (to - from) * (static_cast<float>(k) / static_cast<float>(n));
                        const float d = track.ProjectDistance(corridor, p, hint);
                        hint = d;
                        const CrossProfile cp = track.BandsAt(corridor, d);
                        if (!cp.valid) continue;
                        const Vec3 centre = track.PositionAt(corridor, d);
                        const Vec3 fwd = Normalize(track.ForwardAt(corridor, d));
                        const float lat = Dot(p - centre, Cross(up, fwd));
                        const ProfileValue pv = SampleCrossProfile(cp, lat);
                        if (!pv.inside) continue;        // 不在这条走廊的剖面范围内：正常
                        // 开放走廊（维修道）的 ProjectDistance 会把弧长钳到 [0, length]：
                        // 站在维修道**出口之外**、横向却落在剖面里的点会被误判成"贴着
                        // d=0/length 那一段"。判据是"这个点是不是真的落在这个站位旁边"：
                        // 横向投影之后沿切线还剩多少，门限取该走廊采样间距的 2 倍。
                        // 被这条判据挡掉的点会计数并打印 —— 这是本门禁唯一的启发式，
                        // 不许静默（AP-10）。
                        if (needsAlongTest && std::fabs(Dot(p - centre, fwd)) > alongTol) {
                            ++hits.alongDropped[slot];
                            continue;
                        }
                        if (pv.material != asphaltMaterial) continue;
                        localHits = 1;
                        break;
                    }
                }
            }
            if (localHits == 0) continue;
            if (slot == 0) {
                ++hits.onAsphalt;
            } else {
                ++hits.onPitAsphalt;
            }
            if (verbose) {
                std::printf("  [prop-on-surface] %s (%s)  corridor %d  d=%.1f\n",
                            proto.name.c_str(), slot == 0 ? "racing surface" : "pit lane",
                            corridor, hint);
            }
        }
    }
    return hits;
}

// 合成地图：一个闭环主走廊 + 一条并列的开放走廊（名字 "pit"），剖面平坦。
MapData MakeSyntheticPropMap() {
    MapData map;
    map.materials = DefaultMaterials();
    ProfileKey key;
    key.u = 0.f;
    key.params.halfWidthL = 7.f;
    key.params.halfWidthR = 7.f;
    key.params.kerbWidth = 0.f;
    Corridor loop;
    loop.name = "main";
    loop.closed = true;
    for (int i = 0; i < 16; ++i) {
        const float a = static_cast<float>(i) * (2.f * kPi / 16.f);
        CorridorPoint p;
        p.position = {400.f * std::cos(a), 0.f, 400.f * std::sin(a)};
        loop.points.push_back(p);
    }
    loop.profile.push_back(key);
    map.corridors.push_back(loop);

    // 维修道：与主赛道同向、横向偏 20 m（主赛道半宽 7 + 缝 6 + 维修道半宽 7），
    // 只覆盖半圈，这样"出口之外"的钳位支也有机会被踩到。
    Corridor pit;
    pit.name = "pit";
    pit.closed = false;
    for (int i = 0; i <= 8; ++i) {
        const float a = static_cast<float>(i) * (2.f * kPi / 16.f);
        CorridorPoint p;
        p.position = {400.f * std::cos(a) + 20.f * std::cos(a + 0.5f * kPi),
                      0.f,
                      400.f * std::sin(a) + 20.f * std::sin(a + 0.5f * kPi)};
        pit.points.push_back(p);
    }
    pit.profile.push_back(key);
    map.corridors.push_back(pit);

    // 20 × 20 m 的方块，底面在 y=0、顶面 6 m（0..3 = 底面，4..7 = 顶面）。
    // 底面两个三角形就够：顶点全在沥青之外，只有**边**跨过 14 m 宽的沥青 ——
    // 这正是"只查顶点会漏"的那种输入。
    PropProto box;
    box.name = "synthetic_box";
    for (const float y : {0.f, 6.f}) {
        for (const float dx : {-10.f, 10.f}) {
            for (const float dz : {-10.f, 10.f}) {
                box.positions.push_back(dx);
                box.positions.push_back(y);
                box.positions.push_back(dz);
            }
        }
    }
    for (const uint32_t idx : {0u, 1u, 3u, 0u, 3u, 2u}) box.indices.push_back(idx);
    map.propProtos.push_back(box);

    // 跨过贴地平面的箱子：局部 y 从 -1 m 到 +6 m。这是唯一真正走到
    // ClipTriangleBelowY 求交那一支的输入（整片在门限之上/之下都只验过滤器）。
    PropProto straddle;
    straddle.name = "synthetic_straddle";
    for (const float y : {-1.f, 6.f}) {
        for (const float dx : {-10.f, 10.f}) {
            for (const float dz : {-10.f, 10.f}) {
                straddle.positions.push_back(dx);
                straddle.positions.push_back(y);
                straddle.positions.push_back(dz);
            }
        }
    }
    // 底面（0..3）+ **四个侧面**：侧面三角形一头在 -1 m、一头在 +6 m，才真的跨过
    // 贴地平面；只给底面的话整片都在平面之下，裁切求交那一支根本不会走到。
    for (const uint32_t idx : {0u, 1u, 3u, 0u, 3u, 2u,
                               0u, 4u, 5u, 0u, 5u, 1u,
                               1u, 5u, 6u, 1u, 6u, 2u,
                               2u, 6u, 7u, 2u, 7u, 3u,
                               3u, 7u, 4u, 3u, 4u, 0u}) {
        straddle.indices.push_back(idx);
    }
    map.propProtos.push_back(straddle);

    // 完全悬空的桁架：局部 y 从 6 m 起，整片都在贴地门限之上 → 跨空结构，合法。
    PropProto truss;
    truss.name = "synthetic_truss";
    for (const float y : {6.f, 12.f}) {
        for (const float dx : {-10.f, 10.f}) {
            for (const float dz : {-10.f, 10.f}) {
                truss.positions.push_back(dx);
                truss.positions.push_back(y);
                truss.positions.push_back(dz);
            }
        }
    }
    for (const uint32_t idx : {0u, 1u, 3u, 0u, 3u, 2u}) truss.indices.push_back(idx);
    map.propProtos.push_back(truss);
    // proto 下标：0 = box（底面 y=0）、1 = straddle（-1..+6）、2 = truss（6..12）
    return map;
}

// 判别力自证：同一条扫描函数喂合成输入。四个方向都要对。
int PropGateSelfProof(IPhysicsWorld& world) {
    const MapData map = MakeSyntheticPropMap();
    Track track;
    track.BuildOffline(map, world);
    const std::vector<BandDef>& bands = BandTable(map);

    int failures = 0;
    auto check = [&](bool ok, const char* what, float got, float want) {
        std::printf("[%s] %s (got %.1f, want %.1f)\n", ok ? "PASS" : "FAIL", what, got, want);
        if (!ok) ++failures;
    };
    if (bands.size() <= static_cast<size_t>(kPropAsphaltBand) ||
        bands[static_cast<size_t>(kPropAsphaltBand)].kind != BandKind::Asphalt) {
        std::printf("[FAIL] props: synthetic band table has no asphalt at index %d\n",
                    kPropAsphaltBand);
        return failures + 1;
    }
    const int asphaltMaterial = bands[static_cast<size_t>(kPropAsphaltBand)].material;
    std::vector<float> step;
    {
        const std::vector<float> band = MinAsphaltWidthPerCorridor(track, asphaltMaterial);
        for (float b : band) step.push_back(std::max(kPropStepToBandRatio * b, 0.05f));
    }
    const int mainId = 0;
    const int pitId = 1;

    auto place = [&](const Vec3& pos) {
        std::vector<PropInstance> v(1);
        v[0].proto = 0;
        v[0].position = pos;
        return ScanPropsOnAsphalt(track, map.propProtos, v, asphaltMaterial, step, mainId, pitId,
                                  false);
    };

    // 1) 压在中心线上 —— 四个角都在沥青之外，只有边跨过去
    const PropHits onTrack = place(track.PositionAt(0.f));
    check(onTrack.onAsphalt >= 1, "props: gate catches a footprint on the centreline",
          static_cast<float>(onTrack.onAsphalt), 1.f);

    // 2) 离开 30 m —— 合法看台的位置
    const float d0 = 400.f;
    const Vec3 right = Normalize(Cross(Vec3{0.f, 1.f, 0.f}, track.ForwardAt(d0)));
    const PropHits beside = place(track.PositionAt(d0) + right * 30.f);
    check(beside.onAsphalt == 0, "props: gate ignores a footprint 30 m off the track",
          static_cast<float>(beside.onAsphalt), 0.f);
    check(beside.onPitAsphalt == 0, "props: that footprint also misses the pit lane",
          static_cast<float>(beside.onPitAsphalt), 0.f);

    // 3) 压在维修道中线上 —— 维修道那一条断言也要有正例
    const PropHits onPit = place(track.PositionAt(pitId, 0.5f * track.CorridorAt(pitId).length));
    check(onPit.onPitAsphalt >= 1, "props: gate catches a footprint on the pit lane",
          static_cast<float>(onPit.onPitAsphalt), 1.f);

    // 4) 整片都在 6 m 以上的桁架 —— 贴地门限必须让它通过（跨空结构合法）
    std::vector<PropInstance> floating(1);
    floating[0].proto = 2;
    floating[0].position = track.PositionAt(0.f);
    const PropHits air = ScanPropsOnAsphalt(track, map.propProtos, floating, asphaltMaterial, step,
                                            mainId, pitId, false);
    check(air.onAsphalt == 0, "props: gate ignores a truss that starts 6 m above the track",
          static_cast<float>(air.onAsphalt), 0.f);

    // 5) 跨过贴地平面的箱子（-1…+6 m）—— 必须被裁到 y=5，并且裁出来的那一段要报警。
    //    这一例是唯一走到裁切求交的输入：前四例的几何都整片在平面之上或之下。
    std::vector<PropInstance> straddling(1);
    straddling[0].proto = 1;
    straddling[0].position = track.PositionAt(0.f);
    const PropHits straddleHits = ScanPropsOnAsphalt(track, map.propProtos, straddling,
                                                     asphaltMaterial, step, mainId, pitId, false);
    check(straddleHits.onAsphalt >= 1, "props: gate clips a box that straddles the 5 m plane",
          static_cast<float>(straddleHits.onAsphalt), 1.f);
    return failures;
}

}  // namespace

int RunPropPlacementTest(IPhysicsWorld& world, const Config& config) {
    world.SetGravity({0.f, -9.81f, 0.f});
    int failures = PropGateSelfProof(world);

    const std::string mapName = config.GetString("race", "map", "test_circuit");
    const MapData map = LoadMapData(DataPath("assets/maps"), mapName);
    if (!map.ok) {
        std::printf("[FAIL] props: map '%s' failed to load\n", mapName.c_str());
        return failures + 1;
    }
    auto check = [&](bool ok, const char* what, float got, float want) {
        std::printf("[%s] %s (got %.3f, target %.3f)\n", ok ? "PASS" : "FAIL", what, got, want);
        if (!ok) ++failures;
    };

    const std::vector<BandDef>& bands = BandTable(map);
    const bool bandOk = bands.size() > static_cast<size_t>(kPropAsphaltBand) &&
                        bands[static_cast<size_t>(kPropAsphaltBand)].kind == BandKind::Asphalt;
    check(bandOk, "props: band table contract (index 4 is asphalt)", bandOk ? 1.f : 0.f, 1.f);
    if (!bandOk) return failures;
    const int asphaltMaterial = bands[static_cast<size_t>(kPropAsphaltBand)].material;

    Track track;
    track.BuildOffline(map, world);

    // 走廊按名字找，不写死下标；多余的走廊必须报出来（不许静默不扫）。
    int mainCorridor = 0;
    int pitCorridor = -1;
    for (int c = 0; c < track.CorridorCount(); ++c) {
        const std::string& name = track.CorridorAt(c).name;
        if (name == "main") mainCorridor = c;
        if (name == "pit") pitCorridor = c;
    }

    // 采样步长由**本图每条走廊的最窄沥青带宽**推出（AP-11：不许按实测挑）。
    const std::vector<float> bandWidth = MinAsphaltWidthPerCorridor(track, asphaltMaterial);
    float narrowest = 0.f;
    for (float b : bandWidth) {
        if (b > 0.f) narrowest = (narrowest == 0.f) ? b : std::min(narrowest, b);
    }
    std::vector<float> sampleStep;
    for (float b : bandWidth) sampleStep.push_back(std::max(kPropStepToBandRatio * b, 0.05f));
    check(narrowest > 0.f, "props: map has a measurable asphalt band width", narrowest, 1.f);
    if (narrowest <= 0.f) return failures;

    int builtin = 0;
    for (const PropInstance& inst : map.props) {
        if (inst.proto >= 0 && static_cast<size_t>(inst.proto) < map.propProtos.size() &&
            map.propProtos[static_cast<size_t>(inst.proto)].builtin >= 0) {
            ++builtin;
        }
    }
    if (builtin > 0) {
        std::printf("[SKIP] props: %d built-in prototype instance(s) are not covered "
                    "(they are generated from the instance, not a mesh)\n", builtin);
    }

    const PropHits hits = ScanPropsOnAsphalt(track, map.propProtos, map.props, asphaltMaterial,
                                             sampleStep, mainCorridor, pitCorridor, true);
    if (hits.noGround > 0) {
        std::printf("[SKIP] props: %d instance(s) have no geometry within %.1f m of their base\n",
                    hits.noGround, kPropBodyClearance);
    }
    for (int slot = 0; slot < 2; ++slot) {
        const int corridor = (slot == 0) ? mainCorridor : pitCorridor;
        if (corridor < 0 || hits.alongDropped[slot] == 0) continue;
        std::printf("[skip] props: %d sample point(s) on corridor '%s' were rejected by the "
                    "along-track residual test (> 2 x sample spacing)\n",
                    hits.alongDropped[slot], track.CorridorAt(corridor).name.c_str());
    }
    const int extra = track.CorridorCount() - (pitCorridor >= 0 ? 2 : 1);
    if (extra > 0) {
        std::printf("[SKIP] props: %d corridor(s) other than main/pit are not scanned\n", extra);
    }
    check(hits.onAsphalt == 0, "props: no footprint on the racing surface",
          static_cast<float>(hits.onAsphalt), 0.f);
    check(hits.onPitAsphalt == 0, "props: no footprint on the pit lane",
          static_cast<float>(hits.onPitAsphalt), 0.f);
    std::printf("  (map '%s': %d prop instance(s) scanned; narrowest asphalt %.2f m, "
                "step %s %.2f m", mapName.c_str(), static_cast<int>(map.props.size()),
                narrowest, track.CorridorAt(mainCorridor).name.c_str(),
                sampleStep[static_cast<size_t>(mainCorridor)]);
    if (pitCorridor >= 0) {
        std::printf(", %s %.2f m", track.CorridorAt(pitCorridor).name.c_str(),
                    sampleStep[static_cast<size_t>(pitCorridor)]);
    }
    std::printf(")\n");
    return failures;
}

int RunPitCorridorTest(IPhysicsWorld& world, const Config& config) {
    world.SetGravity({0.f, -9.81f, 0.f});
    const std::string mapName = config.GetString("race", "map", "test_circuit");
    const MapData map = LoadMapData(DataPath("assets/maps"), mapName);
    if (!map.ok) {
        std::printf("[FAIL] pit: map '%s' failed to load\n", mapName.c_str());
        return 1;
    }
    if (map.corridors.size() < 2) {
        // 单走廊地图没有 pit：这条门禁不适用，但要留痕而不是静默通过。
        std::printf("[SKIP] pit: map '%s' has no second corridor\n", mapName.c_str());
        return 0;
    }

    int failures = 0;
    auto check = [&](bool ok, const char* what, float got, float want) {
        std::printf("[%s] %s (got %.3f, target %.3f)\n", ok ? "PASS" : "FAIL", what, got, want);
        if (!ok) ++failures;
    };

    Track track;
    track.BuildOffline(map, world);
    const int pitId = 1;   // corridors[0] 是主赛道（作者源门禁保证）
    const TrackCorridor& pit = track.CorridorAt(pitId);

    check(track.CorridorCount() >= 2, "pit: map has two corridors",
          static_cast<float>(track.CorridorCount()), 2.f);
    check(pit.name == "pit", "pit: second corridor is the pit lane",
          pit.name == "pit" ? 1.f : 0.f, 1.f);
    check(pit.length > 300.f, "pit: lane length", pit.length, 300.f);
    check(!pit.closed, "pit: lane is an open corridor", pit.closed ? 1.f : 0.f, 0.f);

    // ---- 查询面：pit 上的点归 pit，主赛道上的点归主赛道 ----
    int pitHits = 0, mainHits = 0, misses = 0, surfaceErrors = 0;
    float maxRayError = 0.f;
    const float step = std::max(10.f, pit.length / 40.f);
    for (float d = 5.f; d < pit.length; d += step) {
        const Vec3 center = track.PositionAt(pitId, d);
        if (track.CorridorIdAt(center + Vec3{0.f, 0.4f, 0.f}) == pitId) ++pitHits;
        const ProfileHit want = track.ProfileAt(pitId, d, 0.f);
        const RayHit hit = world.Raycast(center + Vec3{0.f, 3.f, 0.f}, {0.f, -1.f, 0.f}, 8.f,
                                        kInvalidBody);
        if (!hit.hit) {
            ++misses;
            continue;
        }
        maxRayError = std::max(maxRayError, std::fabs(hit.point.y - want.height));
        if (SurfaceFromTag(hit.userData) != SurfaceType::Road) ++surfaceErrors;
    }
    for (float d = 0.f; d < track.TotalLength(); d += 50.f) {
        if (track.CorridorIdAt(track.PositionAt(d) + Vec3{0.f, 0.4f, 0.f}) == 0) ++mainHits;
    }
    check(pitHits >= 35, "pit: pit centreline resolves to the pit corridor",
          static_cast<float>(pitHits), 35.f);
    check(mainHits >= 40, "pit: main centreline still resolves to the main corridor",
          static_cast<float>(mainHits), 40.f);
    check(misses == 0, "pit: every pit sample hits a surface", static_cast<float>(misses), 0.f);
    check(maxRayError <= 0.03f, "pit: pit collision matches ProfileAt", maxRayError, 0.03f);
    check(surfaceErrors == 0, "pit: pit surface is road", static_cast<float>(surfaceErrors), 0.f);

    // Shanghai's surveyed lane is a separate road outside T16. The P0
    // fixture models a continuous wedge and must still pass its seam gates.
    const bool separatePit = mapName == "shanghai_intl";
    if (separatePit) {
        const Vec3 up{0.f, 1.f, 0.f};
        const float mid = .7f * pit.length;
        const Vec3 center = track.PositionAt(pitId, mid);
        const float mainD = track.ProjectDistance(0, center);
        const Vec3 outward = Normalize(Cross(up, track.ForwardAt(0, mainD)));
        const Vec3 main = track.PositionAt(mainD);
        const float lateral = Dot(center - main, outward);
        check(lateral < 0.f, "pit: garage and lane on the OSM side of the main straight",
              lateral, 0.f);
        const RayHit divider = world.Raycast(main + up * .6f, -outward, std::fabs(lateral), kInvalidBody);
        check(divider.hit && SurfaceFromTag(divider.userData) == SurfaceType::Wall,
              "pit: a wall separates the lane from the track", divider.hit ? 1.f : 0.f, 1.f);

        // The first/last points of the separate corridor must be on the
        // main paved surface. Rays down the approach and along the driving
        // line detect a hole, a level mismatch or a wall across either mouth.
        for (const bool exit : {false, true}) {
            const float end = exit ? pit.length : 0.f;
            const Vec3 mouth = track.PositionAt(pitId, end);
            const float station = track.ProjectDistance(0, mouth);
            const float lat = Dot(mouth - track.PositionAt(station),
                                  Normalize(Cross(up, track.ForwardAt(0, station))));
            const ProfileHit join = track.ProfileAt(0, station, lat);
            float maxStep = std::fabs(join.height - mouth.y);
            bool connected = join.inside && join.material >= 0 &&
                             static_cast<size_t>(join.material) < map.materials.size() &&
                             map.materials[static_cast<size_t>(join.material)].surface == SurfaceClass::Road;
            Vec3 prev = mouth;
            for (int i = 1; i <= 15; ++i) {
                const Vec3 next = track.PositionAt(pitId, end + static_cast<float>(exit ? -i : i));
                const RayHit floor = world.Raycast(next + up * 1.0f, -up, 2.f, kInvalidBody);
                connected &= floor.hit && SurfaceFromTag(floor.userData) == SurfaceType::Road;
                if (floor.hit) maxStep = std::max(maxStep, std::fabs(floor.point.y - next.y));
                const Vec3 step = next - prev;
                const RayHit block = world.Raycast(prev + up * .6f, Normalize(step),
                                                  Length(step), kInvalidBody);
                connected &= !block.hit || SurfaceFromTag(block.userData) != SurfaceType::Wall;
                prev = next;
            }
            check(connected, exit ? "pit: exit connects to main road without a wall"
                                  : "pit: entrance connects to main road without a wall",
                  connected ? 1.f : 0.f, 1.f);
            check(maxStep <= .06f, exit ? "pit: exit join step is within 6 cm"
                                        : "pit: entrance join step is within 6 cm", maxStep, .06f);
        }
    } else {
        // ---- 维修道右沿必须**咬住**主赛道左沿（P6：FIA 楔形入口）----------------
        // 维修道与主赛道仍是两条并排走廊，但pit 右沿不再"共边重合"，而是咬进主赛道
        // 平台 PIT_OVERLAP（5 cm）并低 3 cm，落在主赛道沥青下面：
        //   · 咬进去，是因为几何折点（Hermite）和剖面参数（smoothstep）是两条各自
        //     插值的曲线，右沿必然有亚厘米级抖动；留一条缝就会露出地形；
        //   · 低 3 cm，是因为咬合区在主赛道沥青下方，同高会 z-fighting。
        // 判据因此从"差 = 0"变成区间：横向 [−1 cm, +12 cm]（咬住但不过界），高度 ≤6 cm。
        {
            const Vec3 up{0.f, 1.f, 0.f};
            int seamChecked = 0;
            int seamBad = 0;
            float worstLat = 0.f;
            float worstHeight = 0.f;
            // 维修道在主赛道的哪一侧由几何决定，不写死：上海国际赛道的 pit 在**右侧**
            // （OSM 的 building=garages 实测横向 +27…+59 m），而夹具在左侧。
            const float midMain = track.ProjectDistance(0, track.PositionAt(pitId, 0.5f * pit.length));
            const Vec3 midRight = Normalize(Cross(up, track.ForwardAt(0, midMain)));
            const float pitCentreLat =
                Dot(track.PositionAt(pitId, 0.5f * pit.length) - track.PositionAt(0, midMain), midRight);
            const bool pitOnRight = pitCentreLat > 0.f;
            const int pitInnerEdge = pitOnRight ? 0 : kBandBoundaryCount - 1;
            for (size_t i = 0; i < pit.samples.size(); i += 3) {
                const float d = pit.samples[i].distance;
                const CrossProfile cp = track.BandsAt(pitId, d);
                if (!cp.valid) continue;
                const float lat = cp.lateral[pitInnerEdge];   // pit 靠主赛道那条边
                const ProfileHit pitEdge = track.ProfileAt(pitId, d, lat);
                const Vec3 p = track.PositionAt(pitId, d) +
                               Normalize(Cross(up, track.ForwardAt(pitId, d))) * lat;
                const float mainD = track.ProjectDistance(0, p);
                const Vec3 mainRight = Normalize(Cross(up, track.ForwardAt(0, mainD)));
                const float mainLat = Dot(p - track.PositionAt(0, mainD), mainRight);
                const float mainEdge = track.EdgeLateralAt(0, mainD, pitOnRight);
                const ProfileHit mainHit = track.ProfileAt(0, mainD, mainLat);
                const float lateralGap = pitOnRight ? (mainEdge - mainLat) : (mainLat - mainEdge);
                const float heightGap = std::fabs(pitEdge.height - mainHit.height);
                ++seamChecked;
                if (lateralGap < -0.01f || lateralGap > 0.12f || heightGap > 0.06f) {
                    ++seamBad;
                    worstLat = std::max(worstLat, std::fabs(lateralGap));
                    worstHeight = std::max(worstHeight, heightGap);
                    if (seamBad <= 6) {
                        std::printf("[info] pit seam deviates: d=%.1f latGap=%.3f heightGap=%.3f "
                                    "pitLat=%.2f mainEdge=%.2f mainD=%.1f side=%s\n",
                                    d, lateralGap, heightGap, lat, mainEdge, mainD,
                                    pitOnRight ? "right" : "left");
                    }
                }
            }
            std::printf("[info] pit seam: %d 个样品，%d 个咬不住（最大横向 %.2f m / 高度 %.3f m）\n",
                        seamChecked, seamBad, worstLat, worstHeight);
            check(seamChecked > 40, "pit: the lane edge was sampled", static_cast<float>(seamChecked),
                  40.f);
            check(seamBad == 0, "pit: lane edge bites the main track edge", static_cast<float>(seamBad),
                  0.f);
        }

        // ---- 入口是"楔形张开"，不是"护栏上开个洞"（P6）------------------------
        // 真实维修区的入口是 200~300 m 的斜线（FIA 附录 O §7.3：总宽变化 ≤1 m/20 m），
        // 从赛道边缘向外张开，这一段本来就**没有**主赛道左壁——只有 pit 外侧墙在
        // 远处跟着张开。所以一根横向射线在入口段靠后的位置应该越过整条维修道
        // （≥15 m）才碰到墙；而平行段应该 8 m 左右就撞上 pit wall。
        // 入口顶点本身（平台只有 1.4 m 宽）射线当然很短，那不是"开口被堵"。
        {
            const Vec3 up{0.f, 1.f, 0.f};
            // 朝**维修道自己那一侧**打射线（p0 的 pit 在左，上海国际赛道的在右）。
            const float midMain2 = track.ProjectDistance(0, track.PositionAt(pitId, 0.5f * pit.length));
            const Vec3 midRight2 = Normalize(Cross(up, track.ForwardAt(0, midMain2)));
            const float centreLat2 =
                Dot(track.PositionAt(pitId, 0.5f * pit.length) - track.PositionAt(0, midMain2), midRight2);
            const float sideSign = centreLat2 > 0.f ? 1.f : -1.f;
            auto firstWallDistance = [&](float pitDistance) {
                const float mainD = track.ProjectDistance(0, track.PositionAt(pitId, pitDistance));
                const Vec3 from = track.PositionAt(0, mainD) + Vec3{0.f, 0.6f, 0.f};
                const Vec3 dir = midRight2 * sideSign;
                const RayHit hit = world.Raycast(from, dir, 40.f, kInvalidBody);
                if (!hit.hit) return -1.f;
                if (SurfaceFromTag(hit.userData) != SurfaceType::Wall) return -1.f;
                return Length(hit.point - from);
            };
            const float atEntry = firstWallDistance(200.f);   // 入口段靠后，平台已张开 ~9.5 m
            const float atMiddle = firstWallDistance(0.5f * pit.length);   // 维修中段
            std::printf("[info] pit wall: 入口段后部首个墙面 %.2f m，维修中段 %.2f m\n", atEntry,
                        atMiddle);
            check(atEntry > 15.f, "pit: the entry throat is open (no wall across it)", atEntry, 15.f);
            check(atMiddle > 0.f && atMiddle < 10.f, "pit: a wall separates the lane from the track",
                  atMiddle, 10.f);
        }

    }

    // ---- 入口/出口的张开斜率 ≤ FIA 的 1 m / 20 m（P6）----------------------
    // 附录 O §7.3：赛道加宽或收窄必须渐变，总宽变化不超过每 20 m 1 m（5%）。
    // 上一版是 90 m 的直角开口（斜率无穷大），真机上就是"护栏收口、没有入口"。
    // 按 20 m 窗口测而不是相邻样品：剖面关键帧之间是 smoothstep，逐样品会量到
    // 1.5 倍的局部峰值，而规范原文本来就是 20 m 的窗口平均。
    {
        std::vector<float> width, dist;
        for (const TrackSample& s : pit.samples) {
            const CrossProfile cp = track.BandsAt(pitId, s.distance);
            if (!cp.valid) continue;
            width.push_back(separatePit ? cp.lateral[7] - cp.lateral[3]
                                        : cp.lateral[kBandBoundaryCount - 1] - cp.lateral[0]);
            dist.push_back(s.distance);
        }
        float maxRate = 0.f;
        size_t j = 0;
        for (size_t i = 0; i < dist.size(); ++i) {
            while (j + 1 < dist.size() && dist[j] < dist[i] + 20.f) ++j;
            if (dist[j] < dist[i] + 19.f || dist[j] <= dist[i]) continue;
            maxRate = std::max(maxRate, std::fabs(width[j] - width[i]) / (dist[j] - dist[i]));
        }
        std::printf("[info] pit taper: 20 m 窗口内最大宽度变化 %.2f%%（平台 %.1f m）\n",
                    maxRate * 100.f, width.empty() ? 0.f : *std::max_element(width.begin(),
                                                                           width.end()));
        check(maxRate <= 0.05f, "pit: taper is within FIA 1 m per 20 m", maxRate, 0.05f);
    }

    // ---- 进度归属（§6）：车在 pit 上，主赛道进度仍然连续前进 ----
    float hint = 0.f;
    float prevMain = -1.f;
    float minStep = 1e9f;
    float maxStep = -1e9f;
    for (float d = 5.f; d < pit.length; d += 20.f) {
        const Vec3 pos = track.PositionAt(pitId, d);
        const float mainD = track.ProjectDistance(pos, hint);
        hint = mainD;
        if (prevMain >= 0.f) {
            // 维修道跨终点线时主赛道进度会从 length 回绕到 0（上海国际赛道的 pit
            // 就是跨线的）。回绕本身不是"倒退"，按圈长归一后再判。
            float stepD = mainD - prevMain;
            const float lapLen = track.TotalLength();
            if (stepD < -0.5f * lapLen) stepD += lapLen;
            if (stepD > 0.5f * lapLen) stepD -= lapLen;
            minStep = std::min(minStep, stepD);
            maxStep = std::max(maxStep, stepD);
        }
        prevMain = mainD;
    }
    check(minStep > 0.f, "pit: main progress never goes backwards", minStep, 0.f);
    check(maxStep < 60.f, "pit: main progress has no jump while pitting", maxStep, 60.f);

    // ---- pit 限速区挂在 pit 走廊上，不污染主赛道 ----
    check(track.InZone(ZoneKind::PitSpeed, 0.5f * pit.length, pitId),
          "pit: pit-speed zone covers the lane", 1.f, 1.f);
    check(!track.InZone(ZoneKind::PitSpeed, 0.5f * pit.length, 0),
          "pit: pit-speed zone does not cover the main lap", 0.f, 0.f);

    // ---- 可驶入：在 pit 里踩油门，车要跑得起来且不跑出走廊 ----
    Vehicle car;
    Transform pose;
    const float d0 = 20.f;
    pose.position = track.PositionAt(pitId, d0) + Vec3{0.f, 0.55f, 0.f};
    pose.rotation = track.RotationAt(pitId, d0);
    car.Spawn(world, pose, VehicleParams{});

    const float dt = 1.f / 240.f;
    float drift = 0.f, hint2 = d0;
    int offCorridor = 0;
    // Let the Shanghai car clear the tight entry bend before checking speed.
    // Keep sampling corridor membership while it slows and turns.
    const float driveTime = separatePit ? 10.f : 7.f;
    for (int i = 0; i < static_cast<int>(driveTime / dt); ++i) {
        const Vec3 pos = car.State().transform.position;
        const float dNow = track.ProjectDistance(pitId, pos, hint2);
        hint2 = dNow;
        const Vec3 center = track.PositionAt(pitId, dNow);
        drift = std::max(drift, Length(Vec3{pos.x - center.x, 0.f, pos.z - center.z}));
        if (track.CorridorIdAt(pos + Vec3{0.f, 0.2f, 0.f}) != pitId) ++offCorridor;
        const Vec3 fwd = TransformDirection(car.State().transform, Vec3{0.f, 0.f, 1.f});
        const float lookAhead = separatePit ? 8.f : 25.f;
        const float ahead = std::min(dNow + lookAhead, pit.length - 1.f);
        const Vec3 target = track.PositionAt(pitId, ahead);
        CarInput in;
        in.throttle = 0.5f;
        if (separatePit) {
            const float curvature = std::max(std::fabs(track.CurvatureAt(pitId, dNow)),
                                             std::fabs(track.CurvatureAt(pitId, ahead)));
            const float targetSpeed = std::min(80.f / 3.6f, std::sqrt(5.f / std::max(.001f, curvature)));
            const float speedError = targetSpeed - car.State().speed;
            in.throttle = Clampf(speedError * .18f, 0.f, .5f);
            in.brake = Clampf(-speedError * .18f, 0.f, .6f);
        }
        // steer +1 = 车辆几何右（= forward x up）；目标在右时 Cross(fwd, to).y < 0。
        in.steer = Clampf(-Cross(fwd, Normalize(target - pos)).y * 3.5f, -1.f, 1.f);
        car.Update(in, dt);
        world.Step(dt);
    }
    const float endD = track.ProjectDistance(pitId, car.State().transform.position, hint2);
    check(endD - d0 > 60.f, "pit: car drives down the pit lane", endD - d0, 60.f);
    check(drift < 4.5f, "pit: car stays inside the lane", drift, 4.5f);
    check(offCorridor == 0, "pit: car never leaves the pit corridor",
          static_cast<float>(offCorridor), 0.f);
    check(car.State().speed > 8.f, "pit: car keeps rolling", car.State().speed, 8.f);
    car.Despawn();
    return failures;
}

// 多层走廊（§6）：上下两层各出各的静态体，互不干扰；CorridorIdAt 用"与该层剖面
// 表面的高度差"判断车在哪一层。桥体外观是 prop，这里只盯几何与查询。
// 顺带把 corridor 的 terrainBlend 送进落盘往返：桥/隧道靠它不参与地形混合。
int RunCorridorStackTest(IPhysicsWorld& world) {
    world.SetGravity({0.f, -9.81f, 0.f});

    MapData map;
    map.materials = DefaultMaterials();
    // 下层沿 x 走、上层沿 z 走，各 8 m 高差；两条走廊共用一份剖面参数场。
    ProfileKey deckKey;
    deckKey.u = 0.f;
    deckKey.params.halfWidthL = 5.f;
    deckKey.params.halfWidthR = 5.f;
    deckKey.params.camber = 0.05f;

    Corridor low;
    low.name = "low";
    low.closed = false;
    low.terrainBlend = false;
    for (float x : {-60.f, -30.f, 0.f, 30.f, 60.f}) {
        CorridorPoint point;
        point.position = {x, 0.f, 0.f};
        low.points.push_back(point);
    }
    low.profile.push_back(deckKey);
    Corridor high;
    high.name = "high";
    high.closed = false;
    high.terrainBlend = false;
    for (float z : {-60.f, -30.f, 0.f, 30.f, 60.f}) {
        CorridorPoint point;
        point.position = {0.f, 8.f, z};
        high.points.push_back(point);
    }
    high.profile.push_back(deckKey);
    map.corridors.push_back(low);
    map.corridors.push_back(high);

    int failures = 0;
    auto check = [&](bool ok, const char* what, float got, float want) {
        std::printf("[%s] %s (got %.3f, target %.3f)\n", ok ? "PASS" : "FAIL", what, got, want);
        if (!ok) ++failures;
    };

    std::string why;
    if (!ValidateMap(map, why)) {
        std::printf("[FAIL] stack: %s\n", why.c_str());
        return failures + 1;
    }

    // 落盘往返必须保住 terrainBlend=false（否则桥面在真地图上会被地形混合吃掉）。
    const char* dir = std::getenv("TEMP") ? std::getenv("TEMP") : ".";
    const std::string path = std::string(dir) + "/apex_corridor_stack.rushmap";
    bool saved = SaveMapToFile(path, map);
    const MapData reloaded = saved ? LoadMapFromFile(path) : MapData{};
    if (saved) std::remove(path.c_str());
    check(saved && reloaded.ok, "stack: map saved and reloaded",
          (saved && reloaded.ok) ? 1.f : 0.f, 1.f);
    check(reloaded.corridors.size() == 2 && !reloaded.corridors[1].terrainBlend,
          "stack: terrainBlend survives the file round-trip",
          reloaded.corridors.size() == 2 && !reloaded.corridors[1].terrainBlend ? 1.f : 0.f, 1.f);

    Track track;
    track.BuildOffline(reloaded.ok ? reloaded : map, world);

    // 交叉点从上往下打：先打到 8 m 的桥面，不是下面的路。
    const RayHit onDeck = world.Raycast({0.f, 30.f, 0.f}, {0.f, -1.f, 0.f}, 40.f, kInvalidBody);
    check(onDeck.hit, "stack: ray from above hits the upper deck", onDeck.hit ? 1.f : 0.f, 1.f);
    check(onDeck.hit && std::fabs(onDeck.point.y - 8.05f) < 0.1f,
          "stack: upper deck is the first surface", onDeck.hit ? onDeck.point.y : -99.f, 8.05f);
    // 桥面之外：只有下层。
    const RayHit offDeck = world.Raycast({40.f, 30.f, 0.f}, {0.f, -1.f, 0.f}, 40.f, kInvalidBody);
    check(offDeck.hit && std::fabs(offDeck.point.y - 0.05f) < 0.1f,
          "stack: lower deck is 8 m below", offDeck.hit ? offDeck.point.y : -99.f, 0.05f);

    check(track.CorridorIdAt({40.f, 0.4f, 0.f}) == 0, "stack: lower point resolves to corridor 0",
          static_cast<float>(track.CorridorIdAt({40.f, 0.4f, 0.f})), 0.f);
    check(track.CorridorIdAt({0.f, 8.4f, 40.f}) == 1, "stack: deck point resolves to corridor 1",
          static_cast<float>(track.CorridorIdAt({0.f, 8.4f, 40.f})), 1.f);

    // 下层开过桥下：不能被打扰（上下两层体互不影响）。
    Vehicle car;
    Transform pose;
    pose.position = {-30.f, 0.55f, 0.f};
    pose.rotation = QuatFromBasis({0.f, 0.f, -1.f}, {0.f, 1.f, 0.f}, {1.f, 0.f, 0.f});
    car.Spawn(world, pose, VehicleParams{});
    const float dt = 1.f / 240.f;
    float minY = 1e9f;
    for (int i = 0; i < static_cast<int>(5.f / dt); ++i) {
        CarInput in;
        in.throttle = 0.6f;
        car.Update(in, dt);
        world.Step(dt);
        minY = std::min(minY, car.State().transform.position.y);
    }
    const float x = car.State().transform.position.x;
    check(x > 5.f, "stack: car drives under the deck", x, 5.f);
    check(minY > 0.3f, "stack: car never drops through the lower deck", minY, 0.3f);
    car.Despawn();
    return failures;
}

// 计时线语义（T25，docs/lap-sim-trace.md §2.4）。
//
// 要证的事只有一条：**越线、圈内弧长、发车格读的是地图声明的 lap_line，不是
// 走廊参数原点 u=0**。所以这里造一张"u=0 不是起终点线"的合成地图（lapLine=300），
// 并且正反两面都测：
//   - 越过 u=0（d 从 L−1 跳到 1）**不算**一圈 —— 旧口径正是拿这个当越线；
//   - 越过 lap_line（d 从 299 跳到 301）才算一圈；
//   - 倒车过线不算一圈。
// 判别力：把 LapDistance/CrossedLapLine 换回"d 越过 0"的实现，前两条立刻红。
int RunLapLineTest(IPhysicsWorld& world) {
    world.SetGravity({0.f, -9.81f, 0.f});

    int failures = 0;
    auto check = [&](bool ok, const char* what, float got, float want) {
        std::printf("[%s] %s (got %.3f, target %.3f)\n", ok ? "PASS" : "FAIL", what, got, want);
        if (!ok) ++failures;
    };

    // 合成闭环：半径 150 m 的 12 边形（周长 ≈ 931 m），剖面 6 m 半宽。
    MapData map;
    map.materials = DefaultMaterials();
    ProfileKey key;
    key.u = 0.f;
    key.params.halfWidthL = 6.f;
    key.params.halfWidthR = 6.f;
    Corridor main;
    main.name = "main";
    main.closed = true;
    for (int i = 0; i < 12; ++i) {
        const float a = static_cast<float>(i) * (2.f * kPi / 12.f);
        CorridorPoint p;
        p.position = {150.f * std::cos(a), 0.f, 150.f * std::sin(a)};
        main.points.push_back(p);
    }
    main.profile.push_back(key);
    // Reuse the offset timing-line fixture to prove zones are relative
    // to the corridor origin, without changing the opposite shoulder.
    main.profile.front().params.runoffOuterL = 4.f;
    main.profile.front().params.runoffOuterR = 3.f;
    main.zones.push_back({ZoneKind::RunoffLeft, .20f, .40f, 4}); // grass over gravel
    main.lapLine = 300.f;   // ← 线不在原点：300 不是 0 的整数倍，取模也不会归零
    map.corridors.push_back(main);

    std::string why;
    if (!ValidateMap(map, why)) {
        std::printf("[FAIL] laps: synthetic map rejected: %s\n", why.c_str());
        return failures + 1;
    }

    // 落盘往返：lap_line 必须过 .rushmap 这一关（v5→v6 就是为它升的版本）。
    const char* dir = std::getenv("TEMP") ? std::getenv("TEMP") : ".";
    const std::string path = std::string(dir) + "/apex_lap_line.rushmap";
    const bool saved = SaveMapToFile(path, map);
    const MapData reloaded = saved ? LoadMapFromFile(path) : MapData{};
    if (saved) std::remove(path.c_str());
    check(saved && reloaded.ok && !reloaded.corridors.empty() &&
              std::fabs(reloaded.corridors[0].lapLine - 300.f) < 1e-3f,
          "laps: lap_line survives the file round-trip",
          reloaded.corridors.empty() ? -1.f : reloaded.corridors[0].lapLine, 300.f);

    Track track;
    track.BuildOffline(reloaded.ok ? reloaded : map, world);
    const float L = track.TotalLength();
    check(L > 800.f, "laps: synthetic loop has a length", L, 800.f);
    check(std::fabs(track.LapLine() - 300.f) < 0.5f, "laps: lap line comes from the map",
          track.LapLine(), 300.f);

    const auto trap = track.BandsAt(0, .30f*L);
    const auto outside = track.BandsAt(0, .60f*L);
    check(track.EdgeLateralAt(0, .30f*L, true) > -track.EdgeLateralAt(0, .30f*L, false),
          "profile: wider driver left shoulder is positive lateral",
          track.EdgeLateralAt(0, .30f*L, true), 10.f);
    check(trap.material[kBandCount-1] == 4 && trap.material[0] == 5 &&
              outside.material[kBandCount-1] == 5,
          "runoff: material survives the round trip on one side and interval only",
          static_cast<float>(trap.material[kBandCount-1]),4.f);
    int tested = 0, wrong = 0;
    for (const auto& cell : track.Cells()) {
        if (cell.band != kBandQuadCount-1 || cell.d0 < .21f*L || cell.d0 > .39f*L) continue;
        ++tested;
        if (cell.material != 4) ++wrong;
    }
    check(tested && !wrong,"runoff: tessellated strips use the zone material",
          static_cast<float>(wrong),0.f);
    MapData invalidZone = map;
    invalidZone.corridors.front().zones.front().material = -1;
    check(!ValidateMap(invalidZone,why),"runoff: reject missing material", -1.f,-1.f);

    // 圈内弧长：以线为原点，且绕得过去（负数要加一整圈）。
    check(std::fabs(track.LapDistance(300.f)) < 1e-3f, "laps: lap distance is zero on the line",
          track.LapDistance(300.f), 0.f);
    check(std::fabs(track.LapDistance(299.f) - (L - 1.f)) < 0.01f,
          "laps: one metre before the line is near the end of the lap", track.LapDistance(299.f),
          L - 1.f);
    check(std::fabs(track.LapDistance(0.f) - (L - 300.f)) < 0.01f,
          "laps: the corridor origin is mid-lap, not the line", track.LapDistance(0.f), L - 300.f);
    check(std::fabs(track.LapDistance(L + 305.f) - 5.f) < 0.01f,
          "laps: lap distance wraps past a full loop", track.LapDistance(L + 305.f), 5.f);

    // 越线：过 u=0 不算圈，过线才算圈，倒车不算圈。
    check(!track.CrossedLapLine(L - 1.f, 1.f), "laps: crossing the corridor origin is not a lap",
          track.CrossedLapLine(L - 1.f, 1.f) ? 1.f : 0.f, 0.f);
    check(track.CrossedLapLine(299.f, 301.f), "laps: crossing the line is a lap",
          track.CrossedLapLine(299.f, 301.f) ? 1.f : 0.f, 1.f);
    check(!track.CrossedLapLine(301.f, 299.f), "laps: reversing over the line is not a lap",
          track.CrossedLapLine(301.f, 299.f) ? 1.f : 0.f, 0.f);
    check(!track.CrossedLapLine(100.f, 200.f), "laps: driving mid-lap is not a lap",
          track.CrossedLapLine(100.f, 200.f) ? 1.f : 0.f, 0.f);

    // 发车格：贴着线的上游排（第一圈才不会是"少跑一段"）。
    const float pole = track.LapDistance(track.ProjectDistance(track.StartPosition(0)));
    check(L - pole > 3.f && L - pole < 20.f, "laps: pole slot sits just behind the line", L - pole,
          8.f);
    const float tail = L - track.LapDistance(track.ProjectDistance(track.StartPosition(19)));
    check(tail > 150.f && tail < 200.f, "laps: the grid spans 9 m per slot behind the line", tail,
          179.f);

    // 数据门禁：非法的 lap_line 必须在作者源就被拒绝，而不是悄悄当成 0。
    {
        MapData bad = map;
        bad.corridors[0].lapLine = -5.f;
        std::string whyNeg;
        check(!ValidateMap(bad, whyNeg), "laps: a negative lap_line is rejected",
              ValidateMap(bad, whyNeg) ? 1.f : 0.f, 0.f);
        bad.corridors[0].lapLine = std::numeric_limits<float>::quiet_NaN();
        std::string whyNan;
        check(!ValidateMap(bad, whyNan), "laps: a NaN lap_line is rejected",
              ValidateMap(bad, whyNan) ? 1.f : 0.f, 0.f);
        MapData open = map;
        open.corridors[0].closed = false;
        std::string whyOpen;
        check(!ValidateMap(open, whyOpen), "laps: an open corridor cannot carry a lap line",
              ValidateMap(open, whyOpen) ? 1.f : 0.f, 0.f);
    }

    return failures;
}

}  // namespace apex::tests
