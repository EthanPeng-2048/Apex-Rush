#pragma once

// R-01/R-02 需要的两个引擎查询（docs/rules-v3.md §1.2 第 1、2 条）。
//
// 为什么不改引擎：`Track::LateralAt` / `Vehicle::WheelHub` 在文档里写成"新增引擎
// 查询"，但本轮 `rush-engine/**` 归别人（AGENTS.md 硬约束）。它们本来也**不需要**
// 新几何——`Track` 已经把走廊样品（`TrackCorridor::samples`，含 position/right）
// 和横断面（`BandsAt`）全公开了，所以这里只做"用同一批样品算同一个式子"：
//
//   geometry.cpp:97   OnSample(s, lateral, dh) = s.position + s.right * lateral + up*dh
//   geometry.cpp:266  r = samples[k].right + (samples[j].right - samples[k].right) * t
//   track_model.cpp:337  samples[k].right = Normalize(Cross(up, forward))
//
// 横向偏移因此是**同一个式子的另一次求值**，不是第二份几何（AP-01）。这一点由
// 门禁 `rules: the lateral query agrees with BandsAt at every sample` 断言。

#include <array>
#include <cstdint>

import rush.engine.core;
import rush.engine.physics;
import rush.engine.track;

namespace apex::rules {

// 轮心顺序与引擎一致：FL, FR, RL, RR（vehicle_impl.cpp:928-934 的硬点表）。
enum WheelCorner : int { kFl = 0, kFr = 1, kRl = 2, kRr = 3 };

// 走廊弧长处的中线与横向基（与 TrackCorridor::samples 同一批样品、同一插值）。
struct TrackFrame {
    Vec3 center;
    Vec3 right;
    float distance = 0.f;
    bool valid = false;
};

// 与 track_model.cpp:703 的 FindSample 同一条二分（自适应间距，不能按 d/spacing 取）。
size_t FindSampleIndex(const TrackCorridor& corridor, float distance, float* t);

TrackFrame FrameAt(const Track& track, int corridorId, float distance);

// 不钳的横向偏移（米）：Dot(pos - center, right)。剖面外也有答案——R-01 判"车在
// 白线外"必须能在砂石里求值，这正是它不能复用 ProfileAt（core.cppm:63 钳住）。
float LateralAt(const Track& track, int corridorId, float distance, const Vec3& worldPos);

// 四个轮心的世界位置。公式与 vehicle_impl.cpp:928-934 的硬点同源：
// 前轴 +wheelbase/2、后轴 −wheelbase/2、左右 ±trackWidth/2，局部 +Z 向前。
std::array<Vec3, 4> WheelHubs(const Transform& chassis, float wheelbase, float trackWidth);

// 四轮出界判据（R-01）。白线外沿 = BandsAt 的 lateral[3]（左，负）/ lateral[7]
// （右，正）；`+lateral` 的几何定义是 Cross(up, forward)，所以**负 = 车手左侧**
// （profile.cpp:117-121：b4 = −halfWidthL、b3 = b4 − lineWidth）。
// 严格不等式，没有米级 epsilon（AP-03）。
struct WheelOutside {
    float lateral[4] = {};
    float distance[4] = {};
    bool outLeft[4] = {};
    bool outRight[4] = {};
    bool any = false;
    bool allLeft = false;
    bool allRight = false;
    // 四轮同时在外（同一侧）才成立。
    bool fourWheelsOut() const {
        return (outLeft[kFl] && outLeft[kFr] && outLeft[kRl] && outLeft[kRr]) ||
               (outRight[kFl] && outRight[kFr] && outRight[kRl] && outRight[kRr]);
    }
    // 出界侧：−1 左 / +1 右 / 0 没出界。
    int side() const {
        if (outLeft[kFl] && outLeft[kFr] && outLeft[kRl] && outLeft[kRr]) return -1;
        if (outRight[kFl] && outRight[kFr] && outRight[kRl] && outRight[kRr]) return 1;
        return 0;
    }
};

// 每个轮子用自己的弧长（hint 用车的 d）：轮心与车心差 ±wheelbase/2，8 m 半宽的
// 弯里横向位置差十几厘米，用车的 d 查四个轮子的白线位置等于把判定放在错的弧长上。
WheelOutside WheelsOutside(const Track& track, int corridorId, const std::array<Vec3, 4>& hubs,
                           float carDistance);

// 带符号的曲率。**注意**：`Track::CurvatureAt` 是**无符号**的
// （track_model.cpp:349-363：acos(f0·f1)/local，恒 ≥ 0），所以 rules-v3 §R-02 的
// `curvSign = sign(CurvatureAt(d))` 照抄会把每个弯都判成"内侧 = +1"。这里自己求
// 水平转向方向：Cross(forward_prev, forward_next).y > 0 = 向右转（= 向 +lateral
// 一侧转，因为 right = Cross(up, forward)），返回值符号与 CurvatureAt 的量级相乘，
// 所以 |SignedCurvatureAt| == CurvatureAt。
float SignedCurvatureAt(const Track& track, int corridorId, float distance);

// 弯心在横向的哪一侧：+1 = 正 lateral（右），−1 = 负（左）。
int InsideSide(float signedCurvature);

// 环形归约差值：把 (a − b) 折到 (−len/2, +len/2]。
float WrapDelta(float a, float b, float length);

// 语义区辅助：sector 的序号（按 zones 里的出现顺序），找不到返回 −1。
int SectorIndexAt(const Track& track, int corridorId, float distance);
int SectorCount(const Track& track, int corridorId);

}  // namespace apex::rules
