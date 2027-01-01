// 手感量化：响应品质（docs/feel-metrics.md §2）。
//
// 这里只放"确定性激励 -> 数值"的部分：同样的输入位、同样的步长、同样的初始
// 状态，必须给出逐位相同的结果，所以它是**可回归**的，而不是靠人肉感觉。
// 门槛不在这里：先记录、后设阈值（docs/feel-metrics.md §1，never-again AP-03）。
//
// 输出契约（tools/feel_diff.py 只认这个）：
//   FEEL <Group>.<metric> <value>
// 一行一个标量，组名/指标名只加不改名（改名等于换基线，要在文档里写清楚）。
// outJson 非空时另外落一份 {"metric": value} 的 JSON，给 diff 工具吃。
//
// 步长固定 1/240 s：MakeWorld() 给的 RushPhysicsCore 在构造时就把步长钉死了
// （Step(dt) 的 dt 被忽略，见 rush-engine/src/physics/rpc_impl.cpp:506），所以时间轴
// 必须按 1/240 记账，否则"我们的钟"和"物理的钟"不是同一个。
//
// 不可定义 / 未达到的量写 -999（kNotReached），不写 NaN：NaN 让 JSON 变成非法，
// 而"没达到"本身是一条要能 diff 的信息（例：TC 把尾巴压住了，就没到 8° 侧滑）。
// 布尔量写 0/1；单位写进指标名（Deg / G / M / S / Pct / DegPerDeg）。
//
// 符号约定（全部由车身自身轴算出来，不依赖世界朝向）：
//   yawRate   = ω · 车身 up                      正 = 绕 up 逆时针
//   beta      = atan2(v · 车身 +X, |v_forward|)   正 = 速度偏 +X
//   pitch     = asin(+Z 轴的世界 Y 分量)          正 = 抬头
//   roll      = asin(+X 轴的世界 Y 分量)          正 = +X 侧抬高
//   注意 +X 在引擎里是几何"左侧"（CarFrame::right 的注释已写明这个反号），
//   所以 roll 正 = 车身向 -X 侧倾。这里只保证符号**自洽且可 diff**，不引入新约定。

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include <rush/rush.h>

import rush.engine.core;
import rush.engine.physics;

#include "tests/tests.h"

namespace apex::tests {
namespace {

// ---------------------------------------------------------------------------
// 契约常量

constexpr float kDt = 1.f / 240.f;
// 未达到 / 不可定义。本文件所有真实量都在 ±1e3 之内，所以这个值不会撞上。
constexpr float kNotReached = -999.f;
// 稳态绕圆的基准半径 [m]：定半径，车速由目标侧向加速度反推。
constexpr float kCircleRadius = 150.f;

int Steps(float seconds) { return static_cast<int>(std::lround(seconds / kDt)); }

// ---------------------------------------------------------------------------
// 标量收集 + 两种落盘形式（stdout 一行一个 / JSON 一个对象）

class MetricSink {
public:
    void Add(std::string key, float value) {
        items_.push_back({std::move(key), std::isfinite(value) ? value : kNotReached});
    }

    void Print() const {
        for (const auto& item : items_) {
            std::printf("FEEL %s %.6g\n", item.first.c_str(), item.second);
        }
    }

    bool WriteJson(const std::string& path) const {
        std::FILE* file = std::fopen(path.c_str(), "wb");
        if (!file) {
            std::fprintf(stderr, "[feel] cannot write '%s'\n", path.c_str());
            return false;
        }
        std::fprintf(file, "{\n");
        for (size_t i = 0; i < items_.size(); ++i) {
            std::fprintf(file, "  \"%s\": %.6g%s\n", items_[i].first.c_str(), items_[i].second,
                         i + 1 < items_.size() ? "," : "");
        }
        std::fprintf(file, "}\n");
        std::fclose(file);
        std::printf("[feel] wrote %zu metrics to %s\n", items_.size(), path.c_str());
        return true;
    }

    size_t size() const { return items_.size(); }

private:
    std::vector<std::pair<std::string, float>> items_;
};

// ---------------------------------------------------------------------------
// 场景脚手架：地面 + 障碍盒。每个场景自己收尾（静态体全删、车 Despawn），所以
// 同一个 world 可以按固定顺序跑完七组，不必换后端。
//
// 世界不重建，只有"创建顺序"被固定。指标名与组顺序因此是基线契约的一部分：
// 中间插一组会换掉后面各组的句柄偏移，必须重射基线。StepSteer 的 repeatDriftPct
// 就是盯着这条：同一场景先跑一次、跑完全部七组后再跑一次，两次必须完全相同。

struct Rig {
    IPhysicsWorld& world;
    // 这台场景里唯一的车参数。Driver 一律用它 Spawn——Rig 拿不到车就没法开，
    // 于是"忘了传参数就退回 VehicleParams{}"这条路被结构堵死了。
    VehicleParams car;
    std::vector<BodyHandle> statics;
    bool ok = true;   // 有任何一次静态体创建失败 = 场景没跑起来，不能当成"数很小"

    BodyHandle AddBox(const Vec3& center, const Vec3& half, float friction,
                      SurfaceType surface) {
        BodyDesc desc;
        desc.transform.position = center;
        desc.halfExtents = half;
        desc.friction = friction;
        desc.userData = SurfaceTag(surface);
        const BodyHandle handle = world.CreateBody(desc).value_or(kInvalidBody);
        if (handle == kInvalidBody) ok = false;
        else statics.push_back(handle);
        return handle;
    }

    // 一块地面板：顶面落在 topY，下面是 1 m 厚的实心体。
    void AddGroundSlab(float xMin, float xMax, float zMin, float zMax, float topY) {
        AddBox({0.5f * (xMin + xMax), topY - 0.5f, 0.5f * (zMin + zMax)},
               {0.5f * (xMax - xMin), 0.5f, 0.5f * (zMax - zMin)}, 0.8f, SurfaceType::Road);
    }

    // 无限感受面：顶面落在 y = 0。
    void AddGround() { AddGroundSlab(-2000.f, 2000.f, -2000.f, 2000.f, 0.f); }

    void Clear() {
        for (BodyHandle handle : statics) (void)world.DestroyBody(handle);
        statics.clear();
    }
};

// 定速巡航：只有油门（没有刹车），所以预跑一律"油门到底冲到目标车速再交棒"，
// 之后靠 0 油门 + 阻力收敛。积分项钳在 [0,1]，长直道上不会把积分器顶死。
struct Cruise {
    float kp = 0.60f;   // 油门 / (m/s)
    float ki = 0.15f;   // 油门 / (m/s·s)
    float integ = 0.f;

    float Command(float target, float speed) {
        const float err = target - speed;
        integ = Clampf(integ + ki * err * kDt, 0.f, 1.f);
        return Clampf(kp * err + integ, 0.f, 1.f);
    }
};

// 定半径转向：把"所需方向盘角"变成一个可观测量——控制器把实际半径压到目标半径，
// 稳态后的前轮转角就是"定半径定速所需的转角"。绝不能拿运动学 L/R 当答案，
// 那样量到的是假设，不是车。
struct RadiusPilot {
    float integ = 0.f;   // 由调用方按运动学初值播种，控制器只负责把它收干净

    // yawSpeedRad：上一步的偏航角速度（rad/s，取模即可，转向符号不外露）。
    float Command(float speed, float yawSpeedRad, float targetRadius) {
        const float radiusMeas = std::fabs(yawSpeedRad) > 1e-4f ? speed / std::fabs(yawSpeedRad)
                                                               : 1e4f;
        const float err = Clampf((radiusMeas - targetRadius) / targetRadius, -2.f, 2.f);
        integ = Clampf(integ + 0.15f * err * kDt, 0.f, 1.f);
        return Clampf(0.04f * err + integ, 0.f, 1.f);
    }
};

// 一步的完整可观测量。加速度用速度差分：半隐式积分下 d(v)/dt 就是受力本身，
// 没有位置二阶差分的噪声。
struct Frame {
    float t = 0.f;
    Vec3 pos;
    Vec3 vel;
    float speed = 0.f;        // m/s
    float steerDeg = 0.f;     // 实际前轮转角（带符号）
    float yawRateDeg = 0.f;   // 绕车身 up
    float betaDeg = 0.f;      // 车身侧偏角
    float pitchDeg = 0.f;
    float rollDeg = 0.f;
    float accelLong = 0.f;    // m/s^2，沿航向
    float accelVert = 0.f;    // m/s^2，世界 Y
    std::array<float, 4> load{};
    std::array<float, 4> slipDeg{};
    std::array<float, 4> compression{};
    // 轮心自身的垂向加速度 = 车身垂向 + 压缩量二阶导（悬挂长度 = 行程 - 压缩量）。
    // 这是"悬挂输入"端，冲击传递系数就是拿它当分母，否则分母只能编一个几何量。
    std::array<float, 4> wheelAccelY{};
    std::array<bool, 4> grounded{};
    std::array<float, 4> contactY{};
};

// 驱动器：车 + 世界 + 时间轴 + 一路采样。
class Driver {
public:
    explicit Driver(Rig& rig) : rig_(rig) {}

    Vehicle& car() { return car_; }
    const VehicleParams& params() const { return car_.Params(); }
    const std::vector<Frame>& frames() const { return frames_; }

    void Spawn() {
        Transform pose;
        pose.position = {0.f, 0.55f, 0.f};
        car_.Spawn(rig_.world, pose, rig_.car);
    }

    void DespawnCar() { car_.Despawn(); }

    // 直通通道：跳过 DriverControls（不限速、不反打、不平滑），量到的就是车本身。
    // 只有需要"裸车响应"的组才打开它（docs/feel-metrics.md §7 T-02/T-03）。
    void SetRawSteer(bool on) { rawSteer_ = on; }

    // 一步：先让车算力，再让世界积分（与 physics_tests 的顺序一致）。
    void StepWith(const CarInput& input) {
        if (rawSteer_) car_.UpdateUnshaped(input, kDt);
        else car_.Update(input, kDt);
        rig_.world.Step(kDt);
        Sample();
    }

    void StepCruise(float targetSpeed, float steerRaw = 0.f) {
        CarInput input;
        input.throttle = cruise_.Command(targetSpeed, car_.State().speed);
        input.steer = steerRaw;
        StepWith(input);
    }

    // 静置到悬挂平衡（0.6 s 足够压缩量收敛，见 RunFlatStabilityTest）。
    void Settle(float seconds = 0.6f) {
        for (int i = 0; i < Steps(seconds); ++i) StepWith(CarInput{});
    }

    // 油门到底冲到目标车速，再交给 Cruise 贴住 holdSeconds，最后把**起步历程抹掉**，
    // 让"测量起点"是一个定义出来的稳态，而不是"起步积分出来的一串历史"。
    void ReachSpeed(float targetSpeed, float holdSeconds = 1.5f) {
        CarInput wot;
        wot.throttle = 1.f;
        for (int i = 0; i < Steps(25.f) && car_.State().speed < targetSpeed * 0.995f; ++i) {
            StepWith(wot);
        }
        for (int i = 0; i < Steps(holdSeconds); ++i) StepCruise(targetSpeed);
        NormalizeRolling(targetSpeed);
    }

    // 测量起点状态归一化（docs/feel-metrics.md §7 T-11）。
    //
    // 问题：0 -> 目标速的 WOT 加速会在状态里留下**与路径有关**的东西 —— 累积的位置与
    // 姿态、轮子起步打滑后的转速、松弛过的侧偏角。任何低速模型改动都会改变这些，
    // 于是高速工况的读数也跟着动（实测 2-8%，tyre-model-v2.md §6.4），基线就再也
    // 归不了因。这不是"物理变了"，是"起点变了"。
    //
    // 做法：以真实车状态为底，只覆写"由路径决定"的那几项，保留齿轮/转速/悬挂压缩/
    // 磨损这些"由车速决定"的项（它们是稳态的一部分，不该被抹掉）。覆写完再短促稳态
    // 巡航半步，让覆写本身引入的微小瞬态衰减掉。
    void NormalizeRolling(float targetSpeed) {
        VehicleSnapshotState s = car_.SaveState();
        // 只平移，**不动姿态**：rotation 归零会让悬架压缩量跳一下，第一步的压缩率
        // 就是一个假尖峰，被阻尼放大成一次冲击（第一版把 StepSteer@200 的
        // overshootPct 打到 324%、riseTimeS 归零，就是这一下）。俯仰/侧倾是稳态姿态
        // 的一部分，由车速与下压力决定，属于"该保留"的项。
        s.transform.position.x = 0.f;
        s.transform.position.z = 0.f;
        // 速度必须沿**车头轴**，不能强行写世界 +Z：起步会在姿态里留下一点残余偏航，
        // 强行按 +Z 给速度就凭空造出一个侧向速度，200 km/h 下那点偏差足以把
        // StepSteer 的 overshoot 打到 300%、riseTime 归零（第一版就是这样）。
        const Vec3 fwd = Rotate(s.transform.rotation, Vec3{0.f, 0.f, 1.f});
        s.linearVelocity = fwd * targetSpeed;
        s.angularVelocity = Vec3{};
        for (int i = 0; i < 4; ++i) {
            // 纯滚动 ω = v/r：起步时后轮打过滑，那个 ω 不属于稳态起点。
            s.wheelOmega[i] = targetSpeed / car_.Params().wheelRadius;
            s.wheelAlpha[i] = 0.f;
            // 纵向松弛状态同样是路径依赖的，不归零就不是定义的稳态起点。
            s.wheelKappaRelax[i] = 0.f;
        }
        car_.RestoreState(s);
        for (int i = 0; i < Steps(0.5f); ++i) StepCruise(targetSpeed);
    }

    // 时间轴归零：之后 frames()[0] 就是激励起点。
    void MarkTraceStart() { frames_.clear(); }

private:
    void Sample() {
        const VehicleState& state = car_.State();
        const Transform& pose = state.transform;
        const Vec3 up = TransformDirection(pose, {0.f, 1.f, 0.f});
        const Vec3 fwd = TransformDirection(pose, {0.f, 0.f, 1.f});
        const Vec3 side = TransformDirection(pose, {1.f, 0.f, 0.f});

        Frame f;
        f.t = static_cast<float>(frames_.size()) * kDt;
        f.pos = pose.position;
        f.vel = state.velocity;
        f.speed = state.speed;
        f.steerDeg = state.steerAngleDeg;
        f.yawRateDeg = Dot(state.angularVelocity, up) * kRadToDeg;
        f.betaDeg = std::atan2(Dot(state.velocity, side),
                               std::max(1.f, std::fabs(state.forwardSpeed))) *
                    kRadToDeg;
        f.pitchDeg = std::asin(Clampf(fwd.y, -1.f, 1.f)) * kRadToDeg;
        f.rollDeg = std::asin(Clampf(side.y, -1.f, 1.f)) * kRadToDeg;
        f.accelVert = (state.velocity.y - prevVel_.y) / kDt;
        f.accelLong = (Dot(state.velocity, fwd) - Dot(prevVel_, prevFwd_)) / kDt;
        for (int i = 0; i < 4; ++i) {
            f.load[i] = state.wheels[i].load;
            f.slipDeg[i] = state.wheels[i].slipAngleDeg;
            f.compression[i] = state.wheels[i].compression;
            f.grounded[i] = state.wheels[i].grounded;
            f.contactY[i] = state.wheels[i].grounded ? state.wheels[i].contactPoint.y : 0.f;
            const float secondDifference =
                (f.compression[i] - 2.f * prevCompression_[i] + prevPrevCompression_[i]) /
                (kDt * kDt);
            f.wheelAccelY[i] = f.accelVert + secondDifference;
            prevPrevCompression_[i] = prevCompression_[i];
            prevCompression_[i] = f.compression[i];
        }
        prevVel_ = state.velocity;
        prevFwd_ = fwd;
        frames_.push_back(f);
    }

    Rig& rig_;
    Vehicle car_;
    Cruise cruise_;
    bool rawSteer_ = false;   // 见 SetRawSteer()
    std::vector<Frame> frames_;
    Vec3 prevVel_{};
    Vec3 prevFwd_{0.f, 0.f, 1.f};
    std::array<float, 4> prevCompression_{};
    std::array<float, 4> prevPrevCompression_{};
};

// ---------------------------------------------------------------------------
// 序列指标：只看 trace，绝不看"期望值"

template <typename Fn>
float MeanAbs(const std::vector<Frame>& f, size_t i0, size_t i1, Fn fn) {
    if (i1 <= i0 || i1 > f.size()) return kNotReached;
    double sum = 0.0;
    for (size_t i = i0; i < i1; ++i) sum += std::fabs(fn(f[i]));
    return static_cast<float>(sum / static_cast<double>(i1 - i0));
}

// 代数平均：横摆角速度、侧偏角的符号里有信息，不能取绝对值。
template <typename Fn>
float MeanSigned(const std::vector<Frame>& f, size_t i0, size_t i1, Fn fn) {
    if (i1 <= i0 || i1 > f.size()) return kNotReached;
    double sum = 0.0;
    for (size_t i = i0; i < i1; ++i) sum += fn(f[i]);
    return static_cast<float>(sum / static_cast<double>(i1 - i0));
}

template <typename Fn>
float PeakAbs(const std::vector<Frame>& f, size_t i0, size_t i1, Fn fn, int* where = nullptr) {
    float peak = 0.f;
    int at = -1;
    for (int i = static_cast<int>(i0); i < static_cast<int>(i1) &&
                                         i < static_cast<int>(f.size()); ++i) {
        const float v = std::fabs(fn(f[i]));
        if (v > peak) {
            peak = v;
            at = i;
        }
    }
    if (where) *where = at;
    return peak;
}

// 带符号的极值：返回 |值| 最大的那一项的**原值**（俯仰方向反了会立刻显形）。
template <typename Fn>
float SignedExtreme(const std::vector<Frame>& f, size_t i0, size_t i1, Fn fn) {
    float best = 0.f;
    bool found = false;
    for (size_t i = i0; i < i1 && i < f.size(); ++i) {
        const float v = fn(f[i]);
        if (!found || std::fabs(v) > std::fabs(best)) {
            best = v;
            found = true;
        }
    }
    return found ? best : kNotReached;
}

template <typename Fn>
int FirstIndexWhere(const std::vector<Frame>& f, size_t i0, size_t i1, Fn pred) {
    for (int i = static_cast<int>(i0); i < static_cast<int>(i1) &&
                                         i < static_cast<int>(f.size()); ++i) {
        if (pred(f[i])) return i;
    }
    return -1;
}

template <typename Fn>
int LastIndexWhere(const std::vector<Frame>& f, size_t i0, size_t i1, Fn pred) {
    int last = -1;
    for (int i = static_cast<int>(i0); i < static_cast<int>(i1) &&
                                         i < static_cast<int>(f.size()); ++i) {
        if (pred(f[i])) last = i;
    }
    return last;
}

// 一串采样的线性最小二乘斜率：fit y = a + b*x，返回 b。
float Slope(const std::vector<float>& x, const std::vector<float>& y) {
    if (x.size() != y.size() || x.size() < 2) return kNotReached;
    const double n = static_cast<double>(x.size());
    double sx = 0.0, sy = 0.0, sxx = 0.0, sxy = 0.0;
    for (size_t i = 0; i < x.size(); ++i) {
        sx += x[i];
        sy += y[i];
        sxx += static_cast<double>(x[i]) * x[i];
        sxy += static_cast<double>(x[i]) * y[i];
    }
    const double det = n * sxx - sx * sx;
    if (std::fabs(det) < 1e-12) return kNotReached;
    return static_cast<float>((n * sxy - sx * sy) / det);
}

// 3x3 对称方程组的高斯消元（部分选主元）。谐波拟合用它解正规方程。
bool Solve3(double m[3][3], double b[3], double out[3]) {
    for (int col = 0; col < 3; ++col) {
        int pivot = col;
        for (int row = col + 1; row < 3; ++row) {
            if (std::fabs(m[row][col]) > std::fabs(m[pivot][col])) pivot = row;
        }
        if (std::fabs(m[pivot][col]) < 1e-12) return false;
        if (pivot != col) {
            for (int k = 0; k < 3; ++k) std::swap(m[col][k], m[pivot][k]);
            std::swap(b[col], b[pivot]);
        }
        for (int row = col + 1; row < 3; ++row) {
            const double factor = m[row][col] / m[col][col];
            for (int k = col; k < 3; ++k) m[row][k] -= factor * m[col][k];
            b[row] -= factor * b[col];
        }
    }
    for (int row = 2; row >= 0; --row) {
        double sum = b[row];
        for (int k = row + 1; k < 3; ++k) sum -= m[row][k] * out[k];
        out[row] = sum / m[row][row];
    }
    return true;
}

// 一次谐波的锁相拟合：y(t) ≈ a*sin(wt) + b*cos(wt) + c。
// 用带常数项的最小二乘而不是纯投影：扫频的窗口不是整数个周期，纯投影会把直流
// 漏进正弦项。返回复数幅值 X = b - i*a，即 y = Re{X e^{iwt}}。
struct HarmonicFit {
    bool ok = false;
    double real = 0.0;   // cos 系数 b
    double imag = 0.0;   // -sin 系数 a
};

HarmonicFit FitHarmonic(const std::vector<Frame>& f, size_t i0, size_t i1, double omega,
                        float Frame::*member) {
    HarmonicFit out;
    if (i1 <= i0 + 8 || i1 > f.size()) return out;
    double norm[3][3] = {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}};
    double rhs[3] = {0, 0, 0};
    double basis[3];
    for (size_t i = i0; i < i1; ++i) {
        const double w = omega * f[i].t;
        basis[0] = std::sin(w);
        basis[1] = std::cos(w);
        basis[2] = 1.0;
        const double y = f[i].*member;
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) norm[r][c] += basis[r] * basis[c];
            rhs[r] += basis[r] * y;
        }
    }
    double sol[3] = {0, 0, 0};
    if (!Solve3(norm, rhs, sol)) return out;
    out.ok = true;
    out.real = sol[1];
    out.imag = -sol[0];
    return out;
}

// H(jw) = 偏航角速度 / 前轮转角 在该频率上的复数比 -> 增益 + 相位滞后（度）。
bool ResponseAt(const std::vector<Frame>& f, size_t i0, size_t i1, double freqHz, float* gain,
                float* lagDeg) {
    const double omega = 2.0 * kPi * freqHz;
    const HarmonicFit in = FitHarmonic(f, i0, i1, omega, &Frame::steerDeg);
    const HarmonicFit out = FitHarmonic(f, i0, i1, omega, &Frame::yawRateDeg);
    if (!in.ok || !out.ok) return false;
    const double den = in.real * in.real + in.imag * in.imag;
    if (den < 1e-10) return false;
    const double re = (out.real * in.real + out.imag * in.imag) / den;
    const double im = (out.imag * in.real - out.real * in.imag) / den;
    *gain = static_cast<float>(std::sqrt(re * re + im * im));
    *lagDeg = static_cast<float>(-std::atan2(im, re) * kRadToDeg);
    return true;
}

// ===========================================================================
// 1. 阶跃转向：方向盘 0 -> 30%，看横摆角速度怎么回应。
//
// 输入是 0.1 s 斜坡而不是理想阶跃：键盘输入本来就过 DriverControls 的限速斜坡
// （steerRate = steerRange/tau，vehicle_impl.cpp:792），理想阶跃在这套车里不存在。
// 0.1 s 是 docs/feel-metrics.md §2 的口径。

struct StepResult {
    float yawRateSsDegPerS = kNotReached;
    float steerSsDeg = kNotReached;
    float yawGainDegPerDeg = kNotReached;
    float riseTimeS = kNotReached;
    float overshootPct = kNotReached;
    float settleTimeS = kNotReached;
    float betaSsDeg = kNotReached;
};

StepResult MeasureStepSteer(Rig& rig, float targetKmh) {
    Driver d(rig);
    d.Spawn();
    d.Settle();
    d.ReachSpeed(targetKmh / 3.6f);
    d.MarkTraceStart();

    constexpr float kSteerRaw = 0.30f;
    constexpr float kRampS = 0.10f;
    const int total = Steps(3.5f);
    for (int i = 0; i < total; ++i) {
        const float t = static_cast<float>(i) * kDt;
        d.StepCruise(targetKmh / 3.6f, kSteerRaw * Clampf(t / kRampS, 0.f, 1.f));
    }
    d.DespawnCar();

    StepResult out;
    const std::vector<Frame>& f = d.frames();
    const size_t i1 = f.size();
    const size_t i0 = i1 > static_cast<size_t>(Steps(0.5f)) ? i1 - Steps(0.5f) : 0;
    out.yawRateSsDegPerS = MeanSigned(f, i0, i1, [](const Frame& x) { return x.yawRateDeg; });
    out.steerSsDeg = MeanSigned(f, i0, i1, [](const Frame& x) { return x.steerDeg; });
    out.betaSsDeg = MeanSigned(f, i0, i1, [](const Frame& x) { return x.betaDeg; });
    if (std::fabs(out.steerSsDeg) > 1e-3f) {
        out.yawGainDegPerDeg = out.yawRateSsDegPerS / out.steerSsDeg;
    }

    const float yawSs = std::fabs(out.yawRateSsDegPerS);
    if (yawSs > 1e-3f) {
        const int crossed = FirstIndexWhere(f, 0, i1, [yawSs](const Frame& x) {
            return std::fabs(x.yawRateDeg) >= 0.9f * yawSs;
        });
        if (crossed >= 0) out.riseTimeS = f[crossed].t;
        const float peak = PeakAbs(f, 0, i1, [](const Frame& x) { return x.yawRateDeg; });
        out.overshootPct = std::max(0.f, (peak / yawSs - 1.f) * 100.f);
        const float reference = out.yawRateSsDegPerS;
        const float band = 0.05f * yawSs;
        const int lastOut = LastIndexWhere(f, 0, i1, [reference, band](const Frame& x) {
            return std::fabs(x.yawRateDeg - reference) > band;
        });
        out.settleTimeS = lastOut >= 0 ? f[lastOut].t : 0.f;
    }
    return out;
}

void RunStepSteer(Rig& rig, MetricSink& sink, StepResult* keep100) {
    std::printf("[feel] StepSteer (0.30 lock ramp in 0.1 s)\n");
    static const float kSpeeds[] = {60.f, 100.f, 200.f};
    for (float kmh : kSpeeds) {
        rig.AddGround();
        const StepResult r = MeasureStepSteer(rig, kmh);
        rig.Clear();
        const std::string tag = "StepSteer." + std::to_string(static_cast<int>(kmh)) + "kmh.";
        sink.Add(tag + "yawRateSsDegPerS", r.yawRateSsDegPerS);
        sink.Add(tag + "steerSsDeg", r.steerSsDeg);
        sink.Add(tag + "yawGainDegPerDeg", r.yawGainDegPerDeg);
        sink.Add(tag + "riseTimeS", r.riseTimeS);
        sink.Add(tag + "overshootPct", r.overshootPct);
        sink.Add(tag + "settleTimeS", r.settleTimeS);
        sink.Add(tag + "betaSsDeg", r.betaSsDeg);
        if (keep100 && static_cast<int>(kmh) == 100) *keep100 = r;
    }
}

// ===========================================================================
// 2. 正弦扫频转向：0.1-3 Hz 逐点定频，锁相拟合出增益/相位曲线。
//
// 为什么定频步进而不是连续 chirp：0.1 Hz 一个周期 10 s，要定相位至少得看两个周期；
// 连续扫频里"0.1 Hz 那一段"同时混着别的瞬时频率，锁相窗口分不开。定频步进得到的是
// 同一张幅频/相频曲线，频点就是下面这张表，指标名直接写频点。
//
// 增益 = |偏航角速度 / 前轮转角| [deg/s per deg]；相位滞后 = -arg(H) [deg]，正值 = 落后。

void RunSweepSteer(Rig& rig, float targetKmh, MetricSink& sink) {
    std::printf("[feel] SweepSteer (0.1-3 Hz, +/-20%% steer)\n");
    static const struct {
        float hz;
        const char* label;
    } kPoints[] = {
        {0.1f, "0p1Hz"}, {0.2f, "0p2Hz"}, {0.4f, "0p4Hz"}, {0.7f, "0p7Hz"},
        {1.0f, "1Hz"},   {1.5f, "1p5Hz"}, {2.0f, "2Hz"},   {3.0f, "3Hz"},
    };
    constexpr size_t kCount = sizeof(kPoints) / sizeof(kPoints[0]);

    rig.AddGround();
    Driver d(rig);
    d.Spawn();
    d.Settle();
    d.ReachSpeed(targetKmh / 3.6f);

    float gain[kCount];
    float lag[kCount];
    for (size_t k = 0; k < kCount; ++k) {
        gain[k] = kNotReached;
        lag[k] = kNotReached;
        // 每个频点先回正静置：上一段的偏航/侧偏衰减掉，否则会被锁相当成直流。
        for (int i = 0; i < Steps(0.8f); ++i) d.StepCruise(targetKmh / 3.6f, 0.f);

        const float period = 1.f / kPoints[k].hz;
        const int total = Steps(std::min(3.f * period, 33.f));
        d.MarkTraceStart();
        for (int i = 0; i < total; ++i) {
            const float t = static_cast<float>(i) * kDt;
            d.StepCruise(targetKmh / 3.6f, 0.20f * std::sin(2.f * kPi * kPoints[k].hz * t));
        }
        const size_t i1 = d.frames().size();
        const size_t i0 = std::min<size_t>(static_cast<size_t>(Steps(period)), i1 / 3);
        (void)ResponseAt(d.frames(), i0, i1, kPoints[k].hz, &gain[k], &lag[k]);
    }
    d.DespawnCar();
    rig.Clear();

    for (size_t k = 0; k < kCount; ++k) {
        sink.Add(std::string("SweepSteer.gain") + kPoints[k].label, gain[k]);
        sink.Add(std::string("SweepSteer.phaseLag") + kPoints[k].label + "Deg", lag[k]);
    }

    // 共振峰：只认**内部**的局部极大（比低频增益明显更高）。曲线单调衰减时写
    // kNotReached——把"低频最高"报成一个共振峰会让人以为车在 0.1 Hz 上振。
    int best = -1;
    for (size_t k = 0; k < kCount; ++k) {
        if (gain[k] == kNotReached) continue;
        if (best < 0 || gain[k] > gain[best]) best = static_cast<int>(k);
    }
    const bool isPeak = best > 0 && static_cast<size_t>(best) + 1 < kCount &&
                        gain[0] > 1e-6f && gain[best] > gain[0] * 1.001f;
    sink.Add("SweepSteer.resonanceFreqHz", isPeak ? kPoints[best].hz : kNotReached);
    sink.Add("SweepSteer.resonancePeakRatio",
             best >= 0 && gain[0] > 1e-6f ? gain[best] / gain[0] : kNotReached);

    // 1 Hz 的相位滞后就是上面表里的 SweepSteer.phaseLag1HzDeg —— docs §2 的
    // "< 30 deg" 判据引用的正是它，不要再单独 Add 一遍（键会重复，JSON 里只剩一个）。

    // -3 dB 带宽：相对最低频增益首次跌破 1/sqrt(2) 的频率（log-log 两点插值）。
    float bandwidth = kNotReached;
    const float reference = gain[0];
    if (reference > 1e-6f) {
        const float floorGain = reference * 0.7071f;
        for (size_t k = 1; k < kCount; ++k) {
            if (gain[k] == kNotReached || gain[k - 1] == kNotReached) continue;
            if (gain[k] > floorGain) continue;
            const double lx0 = std::log(kPoints[k - 1].hz);
            const double lx1 = std::log(kPoints[k].hz);
            const double ly0 = std::log(gain[k - 1]);
            const double ly1 = std::log(gain[k]);
            const double want = std::log(floorGain);
            const double frac = std::fabs(ly1 - ly0) > 1e-9 ? (want - ly0) / (ly1 - ly0) : 0.0;
            bandwidth = static_cast<float>(std::exp(lx0 + frac * (lx1 - lx0)));
            break;
        }
    }
    sink.Add("SweepSteer.bandwidth3DbHz", bandwidth);
}


// ===========================================================================
// 2b. 直通通道的扫频：找偏航刚体模态在哪。
//
// 为什么必须换一条通道：整形后的扫频在 100 km/h 只有 30.3 °/s 可用转向速率
// （steerTauWind 0.189 s、包络 5.73°），20% 幅度的正弦在 4 Hz 就要 28.9 °/s、
// 5 Hz 要 36.1 °/s、8 Hz 要 57.8 °/s —— 超过就削顶，而削顶后的实际轮角正是分母，
// 比值不能把畸变约掉。所以 3 Hz 以上量到的是输入限速器，不是车。
//
// 走直通通道后整形器不在环里，**没有速率上限可撞**，所以幅度保持包络的 20% 不动
// （不按 1/f 反比）——这样 0.1–3 Hz 那一段可与整形通道逐点对照，两列数之间只有
// "整形器"这一个差别。
//
// 纸算的偏航模态：Iz≈700 kg·m²（复合盒算出）、下压力把 Cα 抬高 ≈29%、100 km/h 下
// ω_n ≈ 5–6 Hz。那正好在旧扫频的 3 Hz 之上，所以"3 Hz 内无共振"是取样不够。
// 这个数必须在下面测出来替换掉，不许当结论。
constexpr float kRawSweepAmplitude = 0.20f;

void RunSweepSteerRaw(Rig& rig, MetricSink& sink) {
    std::printf("[feel] SweepSteerRaw (0.1-10 Hz, +/-20%% steer, unshaped)\n");
    static const struct {
        float hz;
        const char* label;
    } kPoints[] = {
        {0.1f, "0p1Hz"},   {0.25f, "0p25Hz"}, {0.5f, "0p5Hz"}, {0.75f, "0p75Hz"},
        {1.0f, "1Hz"},     {1.5f, "1p5Hz"},   {2.0f, "2Hz"},   {3.0f, "3Hz"},
        {4.0f, "4Hz"},     {6.0f, "6Hz"},     {8.0f, "8Hz"},   {10.0f, "10Hz"},
    };
    constexpr size_t kCount = sizeof(kPoints) / sizeof(kPoints[0]);

    rig.AddGround();
    Driver d(rig);
    d.Spawn();
    d.Settle();
    d.ReachSpeed(100.f / 3.6f);
    d.SetRawSteer(true);

    float gain[kCount];
    float lag[kCount];
    for (size_t k = 0; k < kCount; ++k) {
        gain[k] = kNotReached;
        lag[k] = kNotReached;
        for (int i = 0; i < Steps(0.8f); ++i) d.StepCruise(100.f / 3.6f, 0.f);

        const float period = 1.f / kPoints[k].hz;
        // 低频给 3 个周期就够（锁相窗口已经覆盖），高频必须多给几个周期才能把
        // 稳态拟合窗口填满：10 Hz 的 3 个周期只有 0.3 s、72 个样品。
        const float periods = kPoints[k].hz <= 3.f ? 3.f : 6.f;
        const int total = Steps(std::min(periods * period, 33.f));
        d.MarkTraceStart();
        for (int i = 0; i < total; ++i) {
            const float t = static_cast<float>(i) * kDt;
            d.StepCruise(100.f / 3.6f, kRawSweepAmplitude * std::sin(2.f * kPi * kPoints[k].hz * t));
        }
        const size_t i1 = d.frames().size();
        const size_t i0 = std::min<size_t>(static_cast<size_t>(Steps(period)), i1 / 3);
        (void)ResponseAt(d.frames(), i0, i1, kPoints[k].hz, &gain[k], &lag[k]);
    }
    d.DespawnCar();
    rig.Clear();

    for (size_t k = 0; k < kCount; ++k) {
        sink.Add(std::string("SweepSteerRaw.gain") + kPoints[k].label, gain[k]);
        sink.Add(std::string("SweepSteerRaw.phaseLag") + kPoints[k].label + "Deg", lag[k]);
    }

    int best = -1;
    for (size_t k = 0; k < kCount; ++k) {
        if (gain[k] == kNotReached) continue;
        if (best < 0 || gain[k] > gain[best]) best = static_cast<int>(k);
    }
    const bool isPeak = best > 0 && static_cast<size_t>(best) + 1 < kCount &&
                        gain[0] > 1e-6f && gain[best] > gain[0] * 1.001f;
    sink.Add("SweepSteerRaw.resonanceFreqHz", isPeak ? kPoints[best].hz : kNotReached);
    sink.Add("SweepSteerRaw.resonancePeakRatio",
             best >= 0 && gain[0] > 1e-6f ? gain[best] / gain[0] : kNotReached);

    float bandwidth = kNotReached;
    const float reference = gain[0];
    if (reference > 1e-6f) {
        const float floorGain = reference * 0.7071f;
        for (size_t k = 1; k < kCount; ++k) {
            if (gain[k] == kNotReached || gain[k - 1] == kNotReached) continue;
            if (gain[k] > floorGain) continue;
            const double lx0 = std::log(kPoints[k - 1].hz);
            const double lx1 = std::log(kPoints[k].hz);
            const double ly0 = std::log(gain[k - 1]);
            const double ly1 = std::log(gain[k]);
            const double want = std::log(floorGain);
            const double frac = std::fabs(ly1 - ly0) > 1e-9 ? (want - ly0) / (ly1 - ly0) : 0.0;
            bandwidth = static_cast<float>(std::exp(lx0 + frac * (lx1 - lx0)));
            break;
        }
    }
    sink.Add("SweepSteerRaw.bandwidth3DbHz", bandwidth);
}

// ===========================================================================
// 2c. 悬挂模态：自由衰减（冲量响应）测固有频率与阻尼比。
//
// 为什么用冲量而不是"正弦路面"：路面激励要有高频可信的夹具，而我们已经知道
// 路肩/台阶那套夹具在 220 km/h 会把主行程吃到 80%（O-5），它的"高频段"本身不
// 可信。冲量只经 IPhysicsWorld 施加，不经输入、不经整形、不依赖任何几何，所以
// 每一次都逐位可复现。
//
// 读法：δ = ln(x1/x2) 取自相邻**同号**极值（相差一个整周期），
//       ζ = δ/sqrt(4π²+δ²)，f_n = f_d/sqrt(1-ζ²)。
// 报 f_d（能直接量到的那个）而不是 f_n，免得把换算藏起来。
//
// 注意：这两个数里含 rpc 车身体的 `angularDamping = 0.25`（Spawn 里写的），
// 那是求解器的全局角阻尼，不在减振器里。所以量出来的是"玩家实际感到的阻尼"，
// 拆开需要另开关——记在 docs/feel-metrics.md §7 T-05。
struct DecayFit {
    float freqHz = kNotReached;
    float zeta = kNotReached;
    int pairs = 0;        // 参与拟合的整周期对数（0 = 没测出来，必须打印出来）
    float peakAmp = 0.f;  // 首峰幅值，用来判"这次激励够不够大"
};

// 极值检测不能设"最小差分"：真实正弦在近峰处相邻样品的差可以小于任何固定常量
// （2.2 Hz / 240 Hz / 25 mm 时只有 4e-5 m），一设 eps 就一个峰都找不到 —— 第一版
// 就是这么把 heave 报成 kNotReached 的。改用三件套：
//   ① 差分变号即候选（不设 eps）；
//   ② 幅度门 5%（相对首峰）挡噪声尾巴；
//   ③ **严格交替**过滤：真极值必然正负交替，插在中间的抖动会破坏交替，按幅值留大的。
// 极值时间用抛物线顶点细化，幅值取样品值（误差 <1%，而且只进对数比，影响更小）。
template <typename Get>
DecayFit FitFreeDecay(const std::vector<Frame>& f, size_t i0, size_t i1, Get get, float steady) {
    DecayFit out;
    std::vector<float> s;
    s.reserve(i1 > i0 ? i1 - i0 : 0);
    float peak = 0.f;
    for (size_t i = i0; i < i1; ++i) {
        s.push_back(get(f[i]) - steady);
        peak = std::max(peak, std::fabs(s.back()));
    }
    out.peakAmp = peak;
    if (s.size() < 8 || peak <= 0.f) return out;

    struct Ext {
        float t;
        float v;
    };
    std::vector<Ext> ext;
    const float minAmp = 0.03f * peak;
    for (size_t k = 1; k + 1 < s.size(); ++k) {
        const float a = s[k - 1];
        const float b = s[k];
        const float c = s[k + 1];
        const bool isMax = b >= a && b > c;
        const bool isMin = b <= a && b < c;
        if (!isMax && !isMin) continue;
        if (std::fabs(b) < minAmp) continue;
        const float denom = a - 2.f * b + c;
        float off = 0.f;
        if (std::fabs(denom) > 1e-12f) off = Clampf(0.5f * (a - c) / denom, -0.5f, 0.5f);
        ext.push_back({(static_cast<float>(k) + off) * kDt, b});
    }

    std::vector<Ext> clean;
    for (const Ext& e : ext) {
        if (!clean.empty() && Signf(e.v) == Signf(clean.back().v)) {
            if (std::fabs(e.v) > std::fabs(clean.back().v)) clean.back() = e;
            continue;
        }
        clean.push_back(e);
    }

    // 周期：k 与 k+2 同号 => 相隔一个整周期。
    // At zeta=.52 one full cycle leaves only 2.2% of the first peak,
    // below the noise cutoff. Two opposite extrema still give a half
    // period and a logarithmic decrement. Report the shorter fit explicitly.
    if (clean.size() < 2) return out;
    if (clean.size() == 2) {
        const double halfPeriod = clean[1].t - clean[0].t;
        if (halfPeriod <= 0.) return out;
        const double delta = std::log(std::fabs(double(clean[0].v) / clean[1].v));
        out.freqHz = static_cast<float>(.5 / halfPeriod);
        out.zeta = static_cast<float>(delta / std::sqrt(kPi*kPi + delta*delta));
        std::printf("[feel]   half-period estimate from two opposite extrema\n");
        return out;
    }
    double sumT = 0.0;
    int periods = 0;
    for (size_t k = 0; k + 2 < clean.size(); k += 2) {
        sumT += static_cast<double>(clean[k + 2].t - clean[k].t);
        ++periods;
    }
    if (periods == 0) return out;
    const double period = sumT / static_cast<double>(periods);

    // 衰减率：对**全部**极值做 ln|v| = a + b·t 的最小二乘，σ = -b。
    // 逐对求对数衰减率只用 3 个极值，8 Hz 上 0.14 s 就掉到 5%，一对的抖动太大。
    double sx = 0.0, sy = 0.0, sxx = 0.0, sxy = 0.0;
    const double n = static_cast<double>(clean.size());
    for (const Ext& e : clean) {
        const double t = static_cast<double>(e.t);
        const double y = std::log(std::fabs(static_cast<double>(e.v)));
        sx += t;
        sy += y;
        sxx += t * t;
        sxy += t * y;
    }
    const double den = n * sxx - sx * sx;
    if (std::fabs(den) < 1e-12) return out;
    const double sigma = -(n * sxy - sx * sy) / den;
    const double wd = 2.0 * kPi / period;
    const double wn = std::sqrt(wd * wd + sigma * sigma);
    out.pairs = periods;
    out.freqHz = static_cast<float>(1.0 / period);
    // 幅值在增长时 σ < 0 => ζ < 0，照实报出来（那是"不稳定"的信号，不是坏数据）。
    out.zeta = static_cast<float>(sigma / wn);
    return out;
}

void RunRideDecay(Rig& rig, MetricSink& sink) {
    std::printf("[feel] RideDecay (impulse, heave + roll)\n");
    // 两个通道分开做：同一次冲量里 heave 与 roll 的模态会混在一起，分开施加才
    // 谈得上"固有频率"。
    const struct {
        const char* label;
        bool roll;
        float* freq;
        float* zeta;
    } kModes[] = {
        {"heave", false, nullptr, nullptr},
        {"roll", true, nullptr, nullptr},
    };
    float heaveF = kNotReached, heaveZ = kNotReached;
    float rollF = kNotReached, rollZ = kNotReached;
    (void)kModes;

    for (int mode = 0; mode < 2; ++mode) {
        const bool roll = (mode == 1);
        rig.AddGround();
        Driver d(rig);
        d.Spawn();
        d.Settle(1.2f);
        const float m = d.params().mass;
        const Transform pose = d.car().State().transform;
        const Vec3 right = TransformDirection(pose, Vec3{1.f, 0.f, 0.f});
        // heave：0.35 m/s 冲量，峰值与当前赛季静压缩量对照。
        // roll：一对反向冲量（纯力偶），所以不夹带垂向平移。
        const float jHeave = 0.35f * m;
        const float jRoll = 0.15f * m;
        if (roll) {
            const float half = 0.5f * d.params().trackWidth;
            (void)rig.world.ApplyImpulse(d.car().Chassis(), Vec3{0.f, jRoll, 0.f},
                                         pose.position + right * half);
            (void)rig.world.ApplyImpulse(d.car().Chassis(), Vec3{0.f, -jRoll, 0.f},
                                         pose.position - right * half);
        } else {
            (void)rig.world.ApplyImpulse(d.car().Chassis(), Vec3{0.f, jHeave, 0.f}, pose.position);
        }
        d.MarkTraceStart();
        for (int i = 0; i < Steps(2.5f); ++i) d.StepWith(CarInput{});
        d.DespawnCar();
        rig.Clear();

        const std::vector<Frame>& f = d.frames();
        if (f.size() < static_cast<size_t>(Steps(1.0f))) continue;
        const size_t tail0 = f.size() > static_cast<size_t>(Steps(0.4f))
                                 ? f.size() - Steps(0.4f)
                                 : 0;
        if (roll) {
            const float steady =
                MeanSigned(f, tail0, f.size(), [](const Frame& x) { return x.rollDeg; });
            const DecayFit fit =
                FitFreeDecay(f, 0, f.size(), [](const Frame& x) { return x.rollDeg; }, steady);
            rollF = fit.freqHz;
            rollZ = fit.zeta;
            std::printf("[feel]   roll: peak %.4f deg, %d pairs -> f_d %.3f Hz, zeta %.3f\n",
                        static_cast<double>(fit.peakAmp), fit.pairs,
                        static_cast<double>(fit.freqHz), static_cast<double>(fit.zeta));
        } else {
            const float steady =
                MeanSigned(f, tail0, f.size(), [](const Frame& x) { return x.pos.y; });
            const DecayFit fit =
                FitFreeDecay(f, 0, f.size(), [](const Frame& x) { return x.pos.y; }, steady);
            heaveF = fit.freqHz;
            heaveZ = fit.zeta;
            // 测不出来必须说出来（AP-10），别让 -999 静静地躺在基线里。
            std::printf("[feel]   heave: peak %.4f m, %d pairs -> f_d %.3f Hz, zeta %.3f\n",
                        static_cast<double>(fit.peakAmp), fit.pairs,
                        static_cast<double>(fit.freqHz), static_cast<double>(fit.zeta));
        }
    }

    sink.Add("Ride.heaveFreqDampedHz", heaveF);
    sink.Add("Ride.heaveDampingRatio", heaveZ);
    sink.Add("Ride.rollFreqDampedHz", rollF);
    sink.Add("Ride.rollDampingRatio", rollZ);
}

// ===========================================================================
// 3. 稳态绕圆：定半径 150 m，把实际半径压到目标后量"所需前轮转角"。
//    逐级抬侧向加速度 -> 转角对 ay 的斜率就是不足转向梯度 K [deg/g]。
//
// "所需转角"必须由控制器**问出来**：车在给定半径下真正需要的转向角包含侧偏角，
// 拿运动学 L/R 当答案量到的是假设，不是车。

void RunCircle(Rig& rig, MetricSink& sink) {
    std::printf("[feel] Circle (R = %.0f m, speed from ay)\n",
                static_cast<double>(kCircleRadius));
    rig.AddGround();
    static const struct {
        float ayG;
        const char* label;
    } kLevels[] = {
        {0.5f, "a0p5g"}, {1.0f, "a1p0g"}, {1.5f, "a1p5g"}, {2.0f, "a2p0g"},
    };
    std::vector<float> ayMeasured;
    std::vector<float> steerMagnitude;

    for (const auto& level : kLevels) {
        const float speed = std::sqrt(level.ayG * 9.81f * kCircleRadius);
        Driver d(rig);
        d.Spawn();
        d.Settle();
        d.ReachSpeed(speed, 1.0f);

        RadiusPilot pilot;
        const float rangeDeg = std::max(1.f, d.car().SteerEnvelopeDeg(d.car().State().speed));
        pilot.integ =
            Clampf((d.params().wheelbase / kCircleRadius) * kRadToDeg / rangeDeg, 0.f, 1.f);
        d.MarkTraceStart();
        for (int i = 0; i < Steps(14.f); ++i) {
            d.StepCruise(speed, pilot.Command(d.car().State().speed,
                                              d.car().State().angularVelocity.y, kCircleRadius));
        }
        d.DespawnCar();

        const std::vector<Frame>& f = d.frames();
        const size_t i1 = f.size();
        const size_t i0 = i1 > static_cast<size_t>(Steps(2.f)) ? i1 - Steps(2.f) : 0;
        const float speedAvg = MeanSigned(f, i0, i1, [](const Frame& x) { return x.speed; });
        const float yawRadPerS =
            MeanAbs(f, i0, i1, [](const Frame& x) { return x.yawRateDeg; }) * kDegToRad;
        const float steerDeg = MeanAbs(f, i0, i1, [](const Frame& x) { return x.steerDeg; });
        const float ayG = speedAvg * yawRadPerS / 9.81f;
        const float radiusMeas = yawRadPerS > 1e-5f ? speedAvg / yawRadPerS : 1e4f;

        const std::string tag = std::string("Circle.") + level.label + ".";
        const float betaDeg = MeanSigned(f, i0, i1, [](const Frame& x) { return x.betaDeg; });
        sink.Add(tag + "ayG", ayG);
        sink.Add(tag + "steerDeg", steerDeg);
        sink.Add(tag + "betaDeg", betaDeg);
        sink.Add(tag + "radiusErrPct", (radiusMeas - kCircleRadius) / kCircleRadius * 100.f);
        // 平衡的两条直接观测量（docs/feel-metrics.md §7 T-04 判据 ①②③；门禁在
        // tools/check_balance.py）。原来的"K 落在 0.5–2"在仓库里没有出处，这两个量有：
        //
        // dSlipDeg = 前轴两侧滑移角模的均值 − 后轴的（轮序 0/1 = 前，2/3 = 后，
        //   与 loadFrac 一致）。正 = 前轴先滑 = 推头。取模的理由同 RearSlipDeg：
        //   稳态圆周里左右轮的滑移角同号但量级不同，带符号求均值会把两侧差抵消。
        //   它比 K 好在**不经拟合**：K 是"所需转角对 ay 的斜率"，气动车的下压力随
        //   ay 变，极限那档（a2p0g 半径误差 5.9%）会把斜率拉低，斜率于是既受配平
        //   影响又受极限影响；dSlip 直接读"哪一轴先用完摩擦圆"。
        //
        // envelopeFrac = 实际前轮转角 / SteerEnvelopeDeg(该档实测车速)。包络本身是
        //   1.2·L·aMax/v²（rush-engine/src/physics/vehicle_impl.cpp:276），所以这个
        //   比值同时回答"车还有多少转向余量"与"这一档是不是已经在极限上"。
        const float slipFront = MeanAbs(f, i0, i1, [](const Frame& x) {
            return 0.5f * (std::fabs(x.slipDeg[0]) + std::fabs(x.slipDeg[1]));
        });
        const float slipRear = MeanAbs(f, i0, i1, [](const Frame& x) {
            return 0.5f * (std::fabs(x.slipDeg[2]) + std::fabs(x.slipDeg[3]));
        });
        // 包络按**本档实测车速**取，与 steerDeg 的窗口同一个（分子分母同一时刻）。
        const float envelopeDeg = d.car().SteerEnvelopeDeg(speedAvg);
        sink.Add(tag + "dSlipDeg", slipFront - slipRear);
        sink.Add(tag + "envelopeFrac", steerDeg / std::max(1e-3f, envelopeDeg));
        std::printf("[feel]   %s: beta %+.4f deg, slip F/R %.4f/%.4f -> dSlip %+.4f deg, "
                    "steer %.4f / envelope %.4f deg\n",
                    level.label, static_cast<double>(betaDeg),
                    static_cast<double>(slipFront), static_cast<double>(slipRear),
                    static_cast<double>(slipFront - slipRear), static_cast<double>(steerDeg),
                    static_cast<double>(envelopeDeg));
        if (level.ayG >= 1.f) {
            float meanLoad[4] = {0.f, 0.f, 0.f, 0.f};
            float totalLoad = 0.f;
            for (int w = 0; w < 4; ++w) {
                meanLoad[w] = MeanAbs(f, i0, i1, [w](const Frame& x) { return x.load[w]; });
                totalLoad += meanLoad[w];
            }
            for (int w = 0; w < 4; ++w) {
                sink.Add(tag + "loadFrac" + std::to_string(w),
                         totalLoad > 1.f ? meanLoad[w] / totalLoad : kNotReached);
            }
        }
        ayMeasured.push_back(ayG);
        steerMagnitude.push_back(steerDeg);
    }
    rig.Clear();
    sink.Add("Circle.understeerGradientDegPerG", Slope(ayMeasured, steerMagnitude));
}

// ===========================================================================
// 4. 全力制动：100 km/h -> 0（这是任务口径；docs §2 的 300 km/h 起是同一个传感器的
//    另一端，等基线稳了再加一行，指标名不用改）。
//
// 减速度建立时间按"到峰值 90% 的时刻"算：ABS 一上来就介入，峰值是尖的，
// 用"到稳态 90%"会把一个 30 ms 的尖峰当成 0.3 s 的建立过程。

void RunBraking(Rig& rig, MetricSink& sink) {
    std::printf("[feel] Braking (100 km/h -> 0)\n");
    rig.AddGround();
    Driver d(rig);
    d.Spawn();
    d.Settle();
    d.ReachSpeed(100.f / 3.6f, 1.5f);
    const Vec3 startPos = d.car().State().transform.position;
    d.MarkTraceStart();

    CarInput brake;
    brake.brake = 1.f;
    int stopIndex = -1;
    const int total = Steps(10.f);
    for (int i = 0; i < total; ++i) {
        d.StepWith(brake);
        if (d.car().State().speed < 0.3f) {
            stopIndex = i;
            break;
        }
    }
    d.DespawnCar();
    rig.Clear();

    const std::vector<Frame>& f = d.frames();
    const size_t n = stopIndex >= 0 ? static_cast<size_t>(stopIndex) + 1 : f.size();
    if (n < 4) {
        sink.Add("Braking.stopDistanceM", kNotReached);
        sink.Add("Braking.peakDecelG", kNotReached);
        sink.Add("Braking.decelBuildTimeS", kNotReached);
        sink.Add("Braking.pitchPeakDeg", kNotReached);
        sink.Add("Braking.stopTimeS", kNotReached);
        return;
    }
    const float peakDecel = PeakAbs(f, 0, n, [](const Frame& x) { return x.accelLong; });
    const Vec3 delta = f[n - 1].pos - startPos;
    sink.Add("Braking.stopDistanceM", std::sqrt(delta.x * delta.x + delta.z * delta.z));
    sink.Add("Braking.peakDecelG", peakDecel / 9.81f);
    const int buildAt = FirstIndexWhere(f, 0, n, [peakDecel](const Frame& x) {
        return std::fabs(x.accelLong) >= 0.9f * peakDecel;
    });
    sink.Add("Braking.decelBuildTimeS", buildAt >= 0 ? f[buildAt].t : kNotReached);
    sink.Add("Braking.pitchPeakDeg",
             SignedExtreme(f, 0, n, [](const Frame& x) { return x.pitchDeg; }));
    sink.Add("Braking.stopTimeS", f[n - 1].t);
    // 车头转了多少度 + 实际走了多远。两个数一起看才分得清"停住了"和"甩着停的"：
    // `stopDistanceM` 是起终点的直线距离，锁死前轮打滑/转头时它会比实际路径短得多
    // （实测 ABS=Off 时 28.7 m 的直线距离要用 6.1 s，路径长度一眼看出是滑不是停）。
    // 无 ABS 的 100% 阶跃制动本来就该甩尾 —— 这两条是"轮胎到边缘了没有"的观测，
    // 不是判据（docs/feel-metrics.md §6 O-2）。
    float heading = 0.f;
    float path = 0.f;
    for (size_t i = 0; i < n; ++i) {
        heading += f[i].yawRateDeg * kDt;
        path += f[i].speed * kDt;
    }
    sink.Add("Braking.headingChangeDeg", std::fabs(heading));
    sink.Add("Braking.pathLengthM", path);
}

// ===========================================================================
// 5. 弯中给油：定半径稳态圆里冻结转向，油门 0 -> 1 渐开，看尾巴什么时候走。
//
// "临界油门" = |车身侧偏角| 首次到 8 deg 时**指令油门**（docs §2：滑移角到 8-10 deg
// 才失稳）。到不了就写 kNotReached——TC（默认 Sport）会先一步砍油门，那本身就是结论，
// 不该被一个编出来的数盖掉。

constexpr float kCornerRadius = 60.f;
constexpr float kCornerSpeedKmh = 80.f;
constexpr float kOversteerBetaDeg = 8.f;
constexpr float kSpinBetaDeg = 30.f;

float RearSlipDeg(const Frame& f) {
    return 0.5f * (std::fabs(f.slipDeg[2]) + std::fabs(f.slipDeg[3]));
}

void RunCornerThrottle(Rig& rig, MetricSink& sink) {
    std::printf("[feel] CornerThrottle (%.0f m circle, %.0f km/h, steer frozen)\n",
                static_cast<double>(kCornerRadius), static_cast<double>(kCornerSpeedKmh));
    rig.AddGround();
    Driver d(rig);
    d.Spawn();
    d.Settle();
    const float speed = kCornerSpeedKmh / 3.6f;
    d.ReachSpeed(speed, 1.0f);

    // 先把半径压到目标，拿到"这个弯需要的转角"，之后转向就冻在这里。
    RadiusPilot pilot;
    const float rangeDeg = std::max(1.f, d.car().SteerEnvelopeDeg(d.car().State().speed));
    pilot.integ =
        Clampf((d.params().wheelbase / kCornerRadius) * kRadToDeg / rangeDeg, 0.f, 1.f);
    float frozenSteer = 0.f;
    for (int i = 0; i < Steps(10.f); ++i) {
        frozenSteer = pilot.Command(d.car().State().speed, d.car().State().angularVelocity.y,
                                   kCornerRadius);
        d.StepCruise(speed, frozenSteer);
    }

    const std::vector<Frame>& pre = d.frames();
    const size_t preN = pre.size();
    const size_t preI0 = preN > static_cast<size_t>(Steps(0.5f)) ? preN - Steps(0.5f) : 0;
    const float betaBefore =
        MeanSigned(pre, preI0, preN, [](const Frame& x) { return x.betaDeg; });
    const float rearBefore = MeanAbs(pre, preI0, preN, RearSlipDeg);
    const float speedBefore = MeanSigned(pre, preI0, preN, [](const Frame& x) { return x.speed; });

    // 油门在同一段里从 0 线性压到底（3 s），再保持全油 2 s。
    const int rampSteps = Steps(3.f);
    const auto throttleAt = [rampSteps](int i) {
        return i < rampSteps ? static_cast<float>(i) / static_cast<float>(rampSteps) : 1.f;
    };
    d.MarkTraceStart();
    const int total = Steps(5.f);
    for (int i = 0; i < total; ++i) {
        CarInput input;
        input.steer = frozenSteer;
        input.throttle = throttleAt(i);
        d.StepWith(input);
    }
    d.DespawnCar();
    rig.Clear();

    const std::vector<Frame>& f = d.frames();
    const size_t n = f.size();
    const float peakBeta = PeakAbs(f, 0, n, [](const Frame& x) { return x.betaDeg; });
    const int betaAt8 = FirstIndexWhere(f, 0, n, [](const Frame& x) {
        return std::fabs(x.betaDeg) >= kOversteerBetaDeg;
    });
    const int rearAt8 = FirstIndexWhere(f, 0, n, [](const Frame& x) {
        return RearSlipDeg(x) >= kOversteerBetaDeg;
    });

    sink.Add("CornerThrottle.speed0Kmh", speedBefore * 3.6f);
    sink.Add("CornerThrottle.speedEndKmh",
             n > 0 ? f[n - 1].speed * 3.6f : kNotReached);
    sink.Add("CornerThrottle.beta0Deg", betaBefore);
    sink.Add("CornerThrottle.rearSlip0Deg", rearBefore);
    sink.Add("CornerThrottle.peakBetaDeg", peakBeta);
    sink.Add("CornerThrottle.peakRearSlipDeg",
             PeakAbs(f, 0, n, RearSlipDeg));
    sink.Add("CornerThrottle.throttleAtBeta8", betaAt8 >= 0 ? throttleAt(betaAt8) : kNotReached);
    sink.Add("CornerThrottle.throttleAtRearSlip8",
             rearAt8 >= 0 ? throttleAt(rearAt8) : kNotReached);
    sink.Add("CornerThrottle.entersOversteer", peakBeta >= kOversteerBetaDeg ? 1.f : 0.f);
    sink.Add("CornerThrottle.spins", peakBeta >= kSpinBetaDeg ? 1.f : 0.f);
}

// ===========================================================================
// 6. 单侧过坎：60 km/h 直线，单侧（+X 那两只轮子，索引 1/3）压 5 cm 台阶。
//
// 台阶在预跑**之后**按车的实际位置摆放：预跑是确定性的，但把"车开到第几米"写死
// 会让任何一点点巡航逻辑改动把整套数字拖走。冲击时刻也不按时间猜，按轮子接触点的
// 高度判——那就是"已经上台阶"的定义本身。
//
// 地面必须**铺成分块**、不能把台阶盒摞在大地板上：探针报的是"最深接触"，而车在
// 平地上的静态压缩就有 48 mm（750 kg / 4 / 38 kN/m）。40 mm 的路肩摞在 0 mm 的地板
// 上时，地板永远比路肩深 8 mm，障碍在物理里等于不存在。真实赛道的路面是同一张三角
// 网，不会有两份，所以这是测量台必须自己避免的重复曲面（never-again AP-01）。

constexpr float kBumpSpeedKmh = 60.f;
constexpr float kBumpHeight = 0.05f;
// 车身垂向加速度的 settle 带：0.10 g。带内即视为不再有感。
constexpr float kRideSettleBandG = 0.10f;

void RunSingleBump(Rig& rig, MetricSink& sink) {
    std::printf("[feel] SingleBump (%.0f km/h, %.0f mm step on the +X side)\n",
                static_cast<double>(kBumpSpeedKmh), static_cast<double>(kBumpHeight * 1000.f));
    rig.AddGround();
    Driver d(rig);
    d.Spawn();
    d.Settle();
    d.ReachSpeed(kBumpSpeedKmh / 3.6f, 2.0f);

    const Vec3 base = d.car().State().transform.position;
    const float xEdge = base.x + 0.40f;   // 胎内探针在 0.64，留 0.24 m 余量
    const float z0 = base.z + 8.f;
    const float z1 = z0 + 40.f;
    // 预跑用的大地板拆掉，换成"每个 (x, z) 只有一份表面"的分块地面。台阶那侧只有
    // 上台阶/下台阶两条真实的棱，没有共面接缝，免得接缝本身被记成一次离地。
    rig.Clear();
    rig.AddGroundSlab(-2000.f, xEdge, -2000.f, 2000.f, 0.f);
    rig.AddGroundSlab(xEdge, 2000.f, -2000.f, z0, 0.f);
    rig.AddGroundSlab(xEdge, 2000.f, z0, z1, kBumpHeight);
    rig.AddGroundSlab(xEdge, 2000.f, z1, 2000.f, 0.f);

    d.MarkTraceStart();
    int impact = -1;
    const int total = Steps(6.f);
    for (int i = 0; i < total; ++i) {
        d.StepCruise(kBumpSpeedKmh / 3.6f, 0.f);
        const std::vector<Frame>& f = d.frames();
        const int at = static_cast<int>(f.size()) - 1;
        if (impact < 0) {
            bool onStep = false;
            for (float y : f[at].contactY) onStep = onStep || y > 0.5f * kBumpHeight;
            if (onStep) impact = at;
        } else if (at - impact > Steps(1.5f)) {
            break;
        }
    }
    d.DespawnCar();
    rig.Clear();

    const std::vector<Frame>& f = d.frames();
    if (impact < 0) {
        sink.Add("SingleBump.peakBodyG", kNotReached);
        sink.Add("SingleBump.peakRollDeg", kNotReached);
        sink.Add("SingleBump.settleTimeS", kNotReached);
        sink.Add("SingleBump.residualRmsG", kNotReached);
        sink.Add("SingleBump.steadyRollDeg", kNotReached);
        sink.Add("SingleBump.bodyRiseM", kNotReached);
        sink.Add("SingleBump.wheelLiftoff", kNotReached);
        std::printf("[feel] WARN SingleBump never reached the step\n");
        return;
    }
    const size_t i0 = static_cast<size_t>(impact);
    const size_t i1 = std::min(f.size(), i0 + static_cast<size_t>(Steps(1.5f)));
    const size_t tail0 = i1 > static_cast<size_t>(Steps(0.4f)) ? i1 - Steps(0.4f) : i0;
    const float reference =
        MeanSigned(f, tail0, i1, [](const Frame& x) { return x.accelVert; });
    const float band = kRideSettleBandG * 9.81f;
    const int lastOut = LastIndexWhere(f, i0, i1, [reference, band](const Frame& x) {
        return std::fabs(x.accelVert - reference) > band;
    });
    double rms = 0.0;
    for (size_t i = tail0; i < i1; ++i) {
        const double a = f[i].accelVert - reference;
        rms += a * a;
    }
    rms = i1 > tail0 ? std::sqrt(rms / static_cast<double>(i1 - tail0)) : 0.0;

    sink.Add("SingleBump.peakBodyG",
             PeakAbs(f, i0, i1, [](const Frame& x) { return x.accelVert; }) / 9.81f);
    sink.Add("SingleBump.peakRollDeg",
             SignedExtreme(f, i0, i1, [](const Frame& x) { return x.rollDeg; }));
    sink.Add("SingleBump.settleTimeS",
             lastOut >= 0 ? static_cast<float>(lastOut - impact) * kDt : 0.f);
    sink.Add("SingleBump.residualRmsG", static_cast<float>(rms) / 9.81f);
    sink.Add("SingleBump.steadyRollDeg",
             MeanSigned(f, tail0, i1, [](const Frame& x) { return x.rollDeg; }));
    sink.Add("SingleBump.bodyRiseM", f[i1 - 1].pos.y - f[i0].pos.y);
    const int lift = FirstIndexWhere(f, i0, i1, [](const Frame& x) {
        for (bool g : x.grounded) {
            if (!g) return true;
        }
        return false;
    });
    sink.Add("SingleBump.wheelLiftoff", lift >= 0 ? 1.f : 0.f);
}

// ===========================================================================
// 7. 路肩冲击：40 mm 高、200/300/400 mm 宽的路肩，多个车速通过。
//
// 冲击传递系数（无量纲）= 车身垂向加速度峰值 / **轮心**垂向加速度峰值。
// 分母必须量轮心（车身 + 压缩量二阶导），不能编一个几何量：第一版用 2h/(w/v)^2
// 当分母，结果分母只跟路肩宽度有关、分子只跟台阶高度有关，比值就退化成了 1/w^2，
// 量不到车。比值 << 1 才是悬挂在隔离冲击；接近 1 等于没有悬挂。
//
// 车速与宽度是这张表的两个轴，指标名里写全（Kerb.80kmh_200mm.*）。

constexpr float kKerbHeight = 0.04f;
constexpr float kKerbStartAhead = 20.f;

float WheelAccelMagnitude(const Frame& f) {
    float peak = 0.f;
    for (float a : f.wheelAccelY) peak = std::max(peak, std::fabs(a));
    return peak;
}

float MaxCompression(const Frame& f) {
    float peak = 0.f;
    for (float c : f.compression) peak = std::max(peak, c);
    return peak;
}

struct KerbResult {
    float peakBodyG = kNotReached;
    float transmissibility = kNotReached;
    float settleTimeS = kNotReached;
    float maxRiseM = kNotReached;
    float peakCompressionM = kNotReached;
    float liftoff = kNotReached;
};

KerbResult MeasureKerb(Rig& rig, float speedKmh, float widthM, bool* reached) {
    rig.AddGround();
    Driver d(rig);
    d.Spawn();
    d.Settle();
    const float speed = speedKmh / 3.6f;
    d.ReachSpeed(speed, 2.0f);

    const Vec3 base = d.car().State().transform.position;
    const float z0 = base.z + kKerbStartAhead;
    const float z1 = z0 + widthM;
    // 分块铺地面，路肩顶替那段地面，不摞在地面上（见 RunSingleBump 的说明）。
    rig.Clear();
    rig.AddGroundSlab(-2000.f, 2000.f, -2000.f, z0, 0.f);
    rig.AddGroundSlab(-2000.f, 2000.f, z0, z1, kKerbHeight);
    rig.AddGroundSlab(-2000.f, 2000.f, z1, 2000.f, 0.f);

    d.MarkTraceStart();
    int impact = -1;
    const int total = Steps(8.f);
    for (int i = 0; i < total; ++i) {
        d.StepCruise(speed, 0.f);
        const std::vector<Frame>& f = d.frames();
        const int at = static_cast<int>(f.size()) - 1;
        if (impact < 0) {
            bool onKerb = false;
            for (float y : f[at].contactY) onKerb = onKerb || y > 0.5f * kKerbHeight;
            if (onKerb) impact = at;
        } else if (at - impact > Steps(1.5f)) {
            break;
        }
    }
    d.DespawnCar();
    rig.Clear();
    if (reached) *reached = impact >= 0;

    KerbResult out;
    const std::vector<Frame>& f = d.frames();
    if (impact < 0) return out;
    const size_t i0 = static_cast<size_t>(impact);
    const size_t i1 = std::min(f.size(), i0 + static_cast<size_t>(Steps(1.5f)));
    const size_t tail0 = i1 > static_cast<size_t>(Steps(0.4f)) ? i1 - Steps(0.4f) : i0;
    const float reference =
        MeanSigned(f, tail0, i1, [](const Frame& x) { return x.accelVert; });
    const float band = kRideSettleBandG * 9.81f;
    const int lastOut = LastIndexWhere(f, i0, i1, [reference, band](const Frame& x) {
        return std::fabs(x.accelVert - reference) > band;
    });
    const float peakAccel = PeakAbs(f, i0, i1, [](const Frame& x) { return x.accelVert; });
    const float peakWheelAccel = PeakAbs(f, i0, i1, WheelAccelMagnitude);
    float highest = f[i0].pos.y;
    for (size_t i = i0; i < i1; ++i) highest = std::max(highest, f[i].pos.y);

    out.peakBodyG = peakAccel / 9.81f;
    out.transmissibility = peakWheelAccel > 1e-3f ? peakAccel / peakWheelAccel : kNotReached;
    out.settleTimeS = lastOut >= 0 ? static_cast<float>(lastOut - impact) * kDt : 0.f;
    out.maxRiseM = highest - f[i0].pos.y;
    out.peakCompressionM = PeakAbs(f, i0, i1, MaxCompression);
    const int lift = FirstIndexWhere(f, i0, i1, [](const Frame& x) {
        for (bool g : x.grounded) {
            if (!g) return true;
        }
        return false;
    });
    out.liftoff = lift >= 0 ? 1.f : 0.f;
    return out;
}

void RunKerb(Rig& rig, MetricSink& sink) {
    std::printf("[feel] Kerb (%.0f mm high, 200/300/400 mm wide)\n",
                static_cast<double>(kKerbHeight * 1000.f));
    static const float kSpeedsKmh[] = {80.f, 150.f, 220.f};
    static const float kWidthsM[] = {0.2f, 0.3f, 0.4f};
    float worstTransmissibility = 0.f;
    float anyLiftoff = 0.f;
    for (float speedKmh : kSpeedsKmh) {
        for (float widthM : kWidthsM) {
            bool reached = false;
            const KerbResult r = MeasureKerb(rig, speedKmh, widthM, &reached);
            char tag[64];
            std::snprintf(tag, sizeof(tag), "Kerb.%dkmh_%dmm.",
                          static_cast<int>(speedKmh), static_cast<int>(widthM * 1000.f));
            if (!reached) {
                sink.Add(std::string(tag) + "peakBodyG", kNotReached);
                sink.Add(std::string(tag) + "transmissibility", kNotReached);
                sink.Add(std::string(tag) + "settleTimeS", kNotReached);
                sink.Add(std::string(tag) + "maxRiseM", kNotReached);
                sink.Add(std::string(tag) + "peakCompressionM", kNotReached);
                sink.Add(std::string(tag) + "liftoff", kNotReached);
                std::printf("[feel] WARN kerb %s never reached\n", tag);
                continue;
            }
            sink.Add(std::string(tag) + "peakBodyG", r.peakBodyG);
            sink.Add(std::string(tag) + "transmissibility", r.transmissibility);
            sink.Add(std::string(tag) + "settleTimeS", r.settleTimeS);
            sink.Add(std::string(tag) + "maxRiseM", r.maxRiseM);
            sink.Add(std::string(tag) + "peakCompressionM", r.peakCompressionM);
            sink.Add(std::string(tag) + "liftoff", r.liftoff);
            worstTransmissibility = std::max(worstTransmissibility, r.transmissibility);
            anyLiftoff = std::max(anyLiftoff, r.liftoff);
        }
    }
    sink.Add("Kerb.worstTransmissibility", worstTransmissibility);
    sink.Add("Kerb.anyLiftoff", anyLiftoff);
}

// ===========================================================================
// 8. 静止漂移：车"停住"之后还会不会自己走（docs/feel-metrics.md §6 O-2 补正三、
//    docs/tyre-model-v2.md §6.4）。
//
// 现在的纵向力在 v→0 退化成"力 ∝ 速度残差"：它既给不出静摩擦，又会在零速附近
// 反复换向。于是"停下了"只是某一帧的巧合 —— 这一组把这件事变成两个数：同样的
// 刹车输入、10 s 之内车到底走了多远、速度最大到了多少。
//
// 读数窗口 t=2 s → 10 s：前 2 s 是刹车建立 + 悬挂点头的瞬态，不属于漂移。
// `pos` 是**车身原点**（世界 GetTransform 的 body 位姿，不是接地点），所以位移
// 只取水平模长；垂向那点量是悬挂压缩的残余，混进来会掩盖"有没有爬"。
//
// slope 一组用**倾斜重力**造等效坡：世界重力 = n̂ ·(−g)，n̂ 由两个正交的 3°
// 分量合成，合成坡度 √2·tan3° ≈ 7.4%。**这是"等效坡"，不是几何坡**：地面盒
// 顶面仍然水平、接触法线仍然竖直，悬架看到的静态载荷分布与同坡度的真实斜面
// 不同（真实斜面会把法向力、侧偏角与轮心射线一起搬过去）。它只回答一个问题，
// 而且只回答这一个：小常值重力分量起作用时，刹车能不能把车握住。
// 车偏航 30°，让这个合成坡在车身的纵/横两个方向都有分量。
//
// 重力与 AddGround 的先后：Rig::AddGround() 走 CreateBody，**不碰重力** —— 重力
// 存在 rpcScene 的成员里，SetGravity 是唯一写入口（rpcScene.cpp:797），所以
// "先铺地后改重力"不会被覆盖。即便这样，本组仍然在收尾把重力写回竖直：整个
// --feel 共享一个 world，后面的 StepSteer 复现检查必须跑在竖直重力下。

constexpr float kStandstillSeconds = 10.f;
constexpr float kStandstillTransientS = 2.f;
constexpr float kSlopeDeg = 3.f;
constexpr float kSlopeYawDeg = 30.f;

void RunStandstill(Rig& rig, MetricSink& sink) {
    std::printf("[feel] Standstill (flat, then a %.1f%% equivalent slope)\n",
                static_cast<double>(std::sqrt(2.f) * std::tan(kSlopeDeg * kDegToRad) * 100.f));

    CarInput brake;
    brake.brake = 1.f;   // 油门 0：这里只有刹车，没有第二条输入

    // ---- 平地 ----
    rig.AddGround();
    float flatDrift = kNotReached;
    float flatSpeedMax = kNotReached;
    {
        Driver d(rig);
        d.Spawn();
        d.Settle();   // 先让悬挂在竖直重力下压到位，再开始记时
        d.MarkTraceStart();
        // 多走一步，最后一个采样正好落在 t = 10 s（f[i].t = i·kDt，见 Sample()）。
        for (int i = 0; i < Steps(kStandstillSeconds) + 1; ++i) d.StepWith(brake);
        d.DespawnCar();

        const std::vector<Frame>& f = d.frames();
        const size_t i0 = static_cast<size_t>(Steps(kStandstillTransientS));
        const size_t i1 = static_cast<size_t>(Steps(kStandstillSeconds));
        if (f.size() > i1 && i1 > i0) {
            const Vec3 delta = f[i1].pos - f[i0].pos;
            flatDrift = std::sqrt(delta.x * delta.x + delta.z * delta.z);
            flatSpeedMax = PeakAbs(f, i0, i1 + 1, [](const Frame& x) { return x.speed; });
        }
    }
    rig.Clear();
    sink.Add("Standstill.flatDriftM", flatDrift);
    sink.Add("Standstill.flatSpeedMax", flatSpeedMax);

    // ---- 等效坡（倾斜重力）----
    rig.AddGround();   // 先铺地：CreateBody 不会改写重力，下面的 SetGravity 生效到收尾
    const float tanSlope = std::tan(kSlopeDeg * kDegToRad);
    const Vec3 slopeUp = Normalize(Vec3{-tanSlope, 1.f, -tanSlope});
    rig.world.SetGravity(slopeUp * -9.81f);

    float slopeDrift = kNotReached;
    float slopeSpeedMax = kNotReached;
    {
        Driver d(rig);
        d.Spawn();
        // Driver::Spawn 不给姿态，所以只把航向这一段通过 SaveState/RestoreState
        // （引擎公开的回滚入口）写进去，不另开一条 Spawn 路径。
        VehicleSnapshotState pose = d.car().SaveState();
        pose.transform.rotation = Quat::FromAxisAngle(Vec3{0.f, 1.f, 0.f}, kSlopeYawDeg * kDegToRad);
        d.car().RestoreState(pose);
        // 在倾斜载荷下先让悬挂平衡，而且**平衡时就踩着刹车**：这样后面的漂移
        // 只归因于"刹车握不住"，不掺"车先滚了一会儿"。
        for (int i = 0; i < Steps(1.0f); ++i) d.StepWith(brake);

        d.MarkTraceStart();
        for (int i = 0; i < Steps(kStandstillSeconds) + 1; ++i) d.StepWith(brake);
        d.DespawnCar();

        const std::vector<Frame>& f = d.frames();
        const size_t i0 = static_cast<size_t>(Steps(kStandstillTransientS));
        const size_t i1 = static_cast<size_t>(Steps(kStandstillSeconds));
        if (f.size() > i1 && i1 > i0) {
            const Vec3 delta = f[i1].pos - f[i0].pos;
            slopeDrift = std::sqrt(delta.x * delta.x + delta.z * delta.z);
            slopeSpeedMax = PeakAbs(f, i0, i1 + 1, [](const Frame& x) { return x.speed; });
        }
    }
    rig.Clear();
    rig.world.SetGravity(Vec3{0.f, -9.81f, 0.f});   // 后面还有场景要跑，必须还回去
    sink.Add("Standstill.slopeDriftM", slopeDrift);
    sink.Add("Standstill.slopeSpeedMax", slopeSpeedMax);
}

// ===========================================================================
// 9. 5 km/h 的滑移率定义：低速时引擎报的 κ 还是不是教科书那条 (ω·r − v)/v。
//
// 引擎的 κ 用 vRef = max(|vLong|, slipDenomFloor = 0.5) 当分母，分母里的 vLong 是
// **接地点**速度（车体速度 + 悬挂/偏航在接地点上的分量），不是车身前向速度。两条
// 分母在 5 km/h（1.39 m/s，已经高于 0.5 的地板）就不完全一样，差多少必须量出来 ——
// 改低速纵向力之前，先得知道旧定义自己在什么量级上。
//
// ω 的来源：`VehicleState::wheels[]` 里**没有** ω 字段（只有 slipRatio / 载荷 /
// 压缩量 / 接触量），引擎也不归测量台改。这里改用 `Vehicle::SaveState()`（rollback
// 的公开入口，const、无副作用）读 `wheelOmega`。但有一个坑：驱动的后轴是
// `slaved`（TireModel::Compute 只在 !slaved 时积分 omega_，见 vehicle_impl.cpp:229），
// 后轮的 `Omega()` 是一份**不再更新的书签值** —— 拿它算误差量到的是记账，不是模型。
// 所以误差项只对"ω 真的在积分"的前轮取最大值；后轮的那份误差只打一行诊断，
// 不进指标。rearSlipRatio5kmh 才是后轴的量级观察（纯滚动应≈0）。
// 想让这两件事都进指标，需要引擎在 WheelState 里补一个 `omega`（或 `slipDenom`），
// 见报告。

constexpr float kLowSpeedKmh = 5.f;
constexpr float kLowSpeedCruiseS = 2.f;
constexpr float kLowSpeedWindowS = 1.f;

void RunLowSpeedKappa(Rig& rig, MetricSink& sink) {
    std::printf("[feel] LowSpeedKappa (%.0f km/h, %.0f s cruise, last %.0f s averaged)\n",
                static_cast<double>(kLowSpeedKmh), static_cast<double>(kLowSpeedCruiseS),
                static_cast<double>(kLowSpeedWindowS));
    rig.AddGround();
    Driver d(rig);
    d.Spawn();
    d.Settle();
    const float target = kLowSpeedKmh / 3.6f;
    d.ReachSpeed(target);   // 含测量起点归一化（纯滚动 ω = v/r）

    const float r = d.params().wheelRadius;
    const int total = Steps(kLowSpeedCruiseS);
    const int windowFrom = total - Steps(kLowSpeedWindowS);
    float frontSlipMax = 0.f;
    bool haveSample = false;
    double rearSlipSum = 0.0;
    int rearSlipCount = 0;

    for (int i = 0; i < total; ++i) {
        d.StepCruise(target);   // 小油门稳态直行：PI 贴着 5 km/h，不碰刹车
        if (i < windowFrom) continue;
        const VehicleState& st = d.car().State();
        const VehicleSnapshotState snap = d.car().SaveState();
        // vLong 用**车身前向速度**（指标定义），不是接地点速度。
        const float vLong = st.forwardSpeed;
        if (std::fabs(vLong) < 0.1f) continue;   // 定义本身在 v→0 不成立
        for (int w = 0; w < 4; ++w) {
            // ⑤ 只读**物理量**：稳态直行时轮子必须给出一点滑移才能产生力，
            // 所以 κ 应该很小但不为零。T-17 之前这里比的是"上报值 vs 子步末轮速"，
            // 而 T-17 让上报值就取子步末轮速 —— 那条比较因此退化成恒真（比的是
            // 同一个数），再也发现不了任何不一致，已退役（见 tyre-model-v2 §6.6）。
            const float kappa = std::fabs(st.wheels[w].slipRatio);
            if (w < 2) frontSlipMax = std::max(frontSlipMax, kappa);
            haveSample = true;
        }
        rearSlipSum += 0.5 * (static_cast<double>(st.wheels[2].slipRatio) +
                             static_cast<double>(st.wheels[3].slipRatio));
        ++rearSlipCount;
    }
    d.DespawnCar();
    rig.Clear();

    // 两条读数分开看：前轴是"模型自己给出的滑移"，后轴是"命令转速与实际车速的差"。
    std::printf("[feel] LowSpeedKappa front |kappa| max %.6g, rear mean kappa %.6g\n",
                static_cast<double>(frontSlipMax),
                rearSlipCount > 0 ? rearSlipSum / static_cast<double>(rearSlipCount) : -999.0);
    sink.Add("LowSpeedKappa.frontSlip5kmh", haveSample ? frontSlipMax : kNotReached);
    sink.Add("LowSpeedKappa.rearSlipRatio5kmh",
             rearSlipCount > 0
                 ? static_cast<float>(rearSlipSum / static_cast<double>(rearSlipCount))
                 : kNotReached);
}

// ===========================================================================
// 10. 停车后的蠕行：100 km/h 全制动之后，车到底什么时候真的停住。
//
// 输入与 RunBraking 逐字相同（油门 0、刹车 1；ABS 档位由 APEX_FEEL_ABS 决定，
// 这里不写死），但**不**在 speed < 0.3 处收摊：ABS=Off 的 100 km/h 制动实测
// 2.1 s 就停在 28.7 m 处，然后以 ±0.05 m/s 在 0.30 附近抖到 6.1 s 才被判"停住"
// （docs/feel-metrics.md §6 O-2 补正三）。两个数分开量：
//   creepLast3sM    —— speed 首次 < 0.3 m/s 之后 3 s 内，车还走了多远（净位移）；
//   stopTimeToRestS —— speed 首次 < 0.05 m/s、且其后 0.5 s 一直 < 0.05 的时刻。
// 采样率就是物理步长 1/240 s（4.2 ms）：0.30 m/s 的抖振一个周期约 0.1 s，判据不会
// 被采样率骗到；但"保持"只回看 0.5 s，不是"一直到仿真结束"—— 所以它是"停住的
// 首次时刻"，不是"最后一次抖动之后的时刻"。

constexpr float kCreepTriggerSpeed = 0.3f;
constexpr float kCreepWindowS = 3.f;
constexpr float kRestSpeed = 0.05f;
constexpr float kRestHoldS = 0.5f;
constexpr float kCreepMaxSeconds = 25.f;

void RunBrakeCreep(Rig& rig, MetricSink& sink) {
    std::printf("[feel] BrakeCreep (100 km/h -> 0, then %.0f s of held brake)\n",
                static_cast<double>(kCreepMaxSeconds));
    rig.AddGround();
    Driver d(rig);
    d.Spawn();
    d.Settle();
    d.ReachSpeed(100.f / 3.6f, 1.5f);
    d.MarkTraceStart();

    CarInput brake;
    brake.brake = 1.f;
    int creepAt = -1;
    int restAt = -1;
    int restCandidate = -1;
    const int holdSteps = Steps(kRestHoldS);
    const int creepSteps = Steps(kCreepWindowS);
    for (int i = 0; i < Steps(kCreepMaxSeconds); ++i) {
        d.StepWith(brake);
        const std::vector<Frame>& f = d.frames();
        const int at = static_cast<int>(f.size()) - 1;
        if (creepAt < 0 && f[at].speed < kCreepTriggerSpeed) creepAt = at;
        if (restAt < 0) {
            if (f[at].speed < kRestSpeed) {
                if (restCandidate < 0) restCandidate = at;
                else if (at - restCandidate >= holdSteps) restAt = restCandidate;
            } else {
                restCandidate = -1;   // 抖回来了：这次"停住"不算
            }
        }
        // 两个读数都定下来了就收摊，不必跑满 25 s
        if (restAt >= 0 && creepAt >= 0 && at - creepAt >= creepSteps) break;
    }
    d.DespawnCar();
    rig.Clear();

    const std::vector<Frame>& f = d.frames();
    float creepM = kNotReached;
    if (creepAt >= 0 && static_cast<int>(f.size()) > creepAt + creepSteps) {
        const Vec3 delta = f[creepAt + creepSteps].pos - f[creepAt].pos;
        creepM = std::sqrt(delta.x * delta.x + delta.z * delta.z);
    }
    if (creepAt < 0) std::printf("[feel] WARN BrakeCreep never fell below %.2f m/s\n",
                                 static_cast<double>(kCreepTriggerSpeed));
    if (restAt < 0) std::printf("[feel] WARN BrakeCreep never held below %.2f m/s for %.1f s "
                                "(min speed %.3f m/s, final %.3f m/s)\n",
                                static_cast<double>(kRestSpeed), static_cast<double>(kRestHoldS),
                                static_cast<double>(f.empty()
                                                        ? kNotReached
                                                        : std::min_element(
                                                              f.begin(), f.end(),
                                                              [](const Frame& a, const Frame& b) {
                                                                  return a.speed < b.speed;
                                                              })
                                                              ->speed),
                                static_cast<double>(f.empty() ? kNotReached : f.back().speed));
    sink.Add("BrakeCreep.creepLast3sM", creepM);
    sink.Add("BrakeCreep.stopTimeToRestS", restAt >= 0 ? f[restAt].t : kNotReached);
}

}  // namespace

// ===========================================================================
// 入口

int RunFeelSuite(IPhysicsWorld& world, const Config& config, const std::string& outJson) {
    const int hz = std::clamp(config.GetInt("physics", "hz", 240), 60, 1000);
    std::printf("[feel] response quality suite (docs/feel-metrics.md §2)\n");
    // main_tests 交来的是 MakeWorld()：它只决定后端、不带车参数（drive-test 三张图
    // 共用它，语义不能动）。手感基线要求"世界 + 车"成对，所以这里用 MakeFeelWorld()
    // 现造一份，步长也显式给成 1/240。底层那份因此不用——是故意换掉，不是漏了。
    (void)world;
    TestWorld test = MakeFeelWorld(SeasonCarParams(config, kDt), kDt);
    std::printf("[feel] fixed step 1/240 s; assists/first-party params as shipped\n");
    if (hz != 240) {
        std::printf("[feel] WARN config physics.hz = %d, but the harness world is built at "
                    "1/240 (MakeFeelWorld); every number below is at 1/240\n", hz);
    }

    test.world->SetGravity({0.f, -9.81f, 0.f});
    Rig rig{*test.world, test.car};
    MetricSink sink;

    // 车本身的指纹：两组基线的差别必须能一眼看出是"换了车"还是"改了物理"。
    const VehicleParams& car = rig.car;
    sink.Add("Meta.massKg", car.mass);
    sink.Add("Meta.tyreMuPeakD0", car.frontTire.D0);
    sink.Add("Meta.tyreFzRefN", car.frontTire.Fz0);
    sink.Add("Meta.tyreLoadExp", car.frontTire.loadExp);
    sink.Add("Meta.aeroClA", car.aero.downforceArea);
    sink.Add("Meta.aeroCdA", car.aero.dragArea);
    sink.Add("Meta.brakeForceMaxN", car.gearbox.brakeForceMax);
    sink.Add("Meta.capabilitiesMask", static_cast<float>(car.capabilities));

    StepResult step100;
    RunStepSteer(rig, sink, &step100);
    RunSweepSteer(rig, 100.f, sink);
    RunCircle(rig, sink);
    RunBraking(rig, sink);
    RunCornerThrottle(rig, sink);
    RunSingleBump(rig, sink);
    RunKerb(rig, sink);
    // 新组一律追加在末尾：既有 158 项的名字与顺序都是契约，插在中间等于换基线。
    // 这两组只记录、不进 tools/verify.py 的判据（AP-05 / AP-09：先把读数跑稳，
    // 再决定"多大算错"）。
    RunSweepSteerRaw(rig, sink);
    RunRideDecay(rig, sink);
    // 低速/静止的读数（T-06 的前置条件）：先把"停不住"量成数，再动纵向力模型。
    // Standstill 会临时把世界重力改成倾斜的等效坡，收尾自己写回竖直 —— 下面的
    // StepSteer 复现检查依赖这一点。
    RunStandstill(rig, sink);
    RunLowSpeedKappa(rig, sink);
    RunBrakeCreep(rig, sink);

    // 返回值非 0 只表示"激励本身没跑起来"，不表示"手感不好"（见 tests.h 的契约）。
    if (!rig.ok) {
        std::printf("[feel] FAIL a scenario body failed to spawn\n");
        return 1;
    }

    // 复现性自证（never-again AP-09 的做法：指标自己得能被证伪）：
    // 跑完全部七组之后，同一个场景再测一次。世界不重建、只固定创建顺序；这个数一旦
    // 漂移，说明指标依赖句柄历史，基线就不能跨改动使用，必须先改场景隔离。
    std::printf("[feel] StepSteer repeat check\n");
    {
        rig.AddGround();
        const StepResult again = MeasureStepSteer(rig, 100.f);
        rig.Clear();
        const float scale = std::fabs(step100.yawGainDegPerDeg) > 1e-6f
                                ? std::fabs(step100.yawGainDegPerDeg)
                                : 1.f;
        const float driftPct =
            std::fabs(again.yawGainDegPerDeg - step100.yawGainDegPerDeg) / scale * 100.f;
        sink.Add("StepSteer.repeatDriftPct", driftPct);
        if (driftPct != 0.f) {
            std::printf("[feel] WARN StepSteer repeat drifted %.3g%% "
                        "(%.6g -> %.6g deg/s per deg)\n",
                        static_cast<double>(driftPct),
                        static_cast<double>(step100.yawGainDegPerDeg),
                        static_cast<double>(again.yawGainDegPerDeg));
        }
    }

    std::printf("\n");
    sink.Print();
    if (sink.size() == 0) {
        std::printf("[feel] FAIL no metric produced\n");
        return 1;
    }
    if (!outJson.empty() && !sink.WriteJson(outJson)) return 1;
    return 0;
}

}  // namespace apex::tests
