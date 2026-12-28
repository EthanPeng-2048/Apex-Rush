#pragma once

// 判罚状态机（docs/rules-v3.md §2 的 14 条规则 + §4 的三张 FSM）。
//
// 分层（AGENTS.md 硬红线）：本层**不碰物理世界**。Game 每个 sim 帧把已 Publish 的
// `VehicleState` 采样成 `CarSample`、把 `world_->DrainContacts()` 的结果映射成
// `ContactSample`（physics 只 Publish，Game 侧 stage Drain），再交给 `Tick`。
// 反向拉（规则层去问物理/去改输入）在这里是不可能的：本层只写自己的状态与事件。
//
// 采样率（§2 统一约定）：几何查询与判定按 20 Hz 节流（`kEvalPeriod`），R-03 例外
// ——它判的是**输入边沿**，按 sim 帧采（20 Hz 会漏掉一帧的踩油门）。
//
// 每条规则的注释只回答三件事：什么时候触发、边界怎么定、怎么避免误判。

#include <array>
#include <cstdint>
#include <vector>

#include "game/rules/RuleGeometry.h"
#include "game/rules/RuleLimits.h"

namespace apex::rules {

// 全表固定（§2）。数值进网络字节（Penalty.penalty = u8）。
enum class PenaltyKind : std::uint8_t {
    None = 0,
    Warning = 1,
    LapInvalid = 2,
    BestLapDeleted = 3,
    Time5s = 4,
    Time10s = 5,
    DriveThrough = 6,
    Disqualified = 7,
};
const char* PenaltyKindName(PenaltyKind kind);
// 罚时的毫秒数（Time5s → 5000）；非时间罚返回 0。
float PenaltyTimeMs(PenaltyKind kind);

struct PenaltyEvent {
    int seat = 0;
    PenaltyKind kind = PenaltyKind::Warning;
    int lap = 0;
    float value = 0.f;   // 米数/超速量，HUD 用（进网络时量化成 u16）
};

// 每车每帧的输入采样（Game 填）。`throttle` 是**车手意图**：倒计时期间
// ApplyPlayerIntent 会把 CarInput 清零（Game.cpp:976-977），所以车永远不可能
// 真的抢跑，R-03 判的就是这个原始轴值。
struct CarSample {
    bool present = false;
    Transform chassis;
    Vec3 velocity;
    float speed = 0.f;      // m/s
    float speedKmh = 0.f;
    int lap = 0;
    float d = 0.f;          // 主赛道弧长
    float progress = 0.f;   // lap + d/L（Game.cpp:1225）
    int corridor = 0;       // CorridorIdAt(pos)
    float corridorD = 0.f;  // 所在走廊的弧长
    bool drsActive = false;
    float throttle = 0.f;
    bool finished = false;
    bool inPitZone = false;  // 在 pit 走廊的 pit_speed 区间内
};

// 一条接触（Game 从 ContactEvent 映射）。只保留归责需要的量：法线、闭合速度、
// 双方速度/朝向/进度——全部是 physics 已 Publish 的东西。
struct ContactSample {
    int seatA = -1;
    int seatB = -1;
    Vec3 normal;            // A → B
    float impactSpeed = 0.f;
    Vec3 velA, velB;
    Vec3 fwdA, fwdB;
    float progressA = 0.f;
    float progressB = 0.f;
};

struct Frame {
    float dt = 0.f;
    bool countdown = false;
    float secondsToGreen = 0.f;   // Countdown 期间 ≥ 0，绿 = racing
    bool racing = false;
    int carCount = 0;
    const CarSample* cars = nullptr;
    int contactCount = 0;
    const ContactSample* contacts = nullptr;
};

enum class OffPhase : std::uint8_t { OnTrack = 0, Candidate = 1, Off = 2 };
enum class DriveState : std::uint8_t {
    None = 0,
    Pending = 1,
    Serving = 2,
    Served = 3,
    Expired = 4,
};

struct LapRecord {
    int lap = 0;
    float lapTime = 0.f;
    bool valid = false;
    bool used = false;   // 环里这一格被写过（否则是初始 0）
};

constexpr int kLapRingSize = 8;

// 每车规则状态（§P0「状态」组）。挂在 seat 上而不是 Racer 上：规则层是唯一
// 真源，Game 只读它（避免"两处各记一份 lapDirty"这种 AP-01 同型错误）。
struct CarRuleState {
    // ---- R-01 / R-02：出界段 FSM（§4.4）----
    OffPhase offPhase = OffPhase::OnTrack;
    float offCandidateS = 0.f;
    float offEntryD = 0.f;
    float offArcM = 0.f;
    float offPrevD = 0.f;
    int offSide = 0;
    int lapOffTrackCount = 0;
    bool offWarned = false;
    // 自动重置（Game.cpp:1236-1248）会让弧长跳变，出界段必须作废，否则一次
    // 重置就被判成"切弯 50 m"。serial 由 Game 调 NotifyReset 自增。
    int resetSerial = 0;
    int offSegmentSerial = 0;
    bool offTrackNow = false;
    float wheelLateral[4] = {};
    bool wheelOut[4] = {};

    // ---- R-10 / R-11：圈有效（§4.5）----
    bool lapDirty = false;
    std::array<LapRecord, kLapRingSize> laps{};
    int lapRingNext = 0;
    float bestLapTime = 0.f;

    // ---- R-12 / R-13 / R-14 ----
    float penaltyMs = 0.f;
    bool penaltyApplied = false;
    DriveState drive = DriveState::None;
    int driveLapsLeft = 0;
    bool servingStopped = false;
    int unservedDriveThroughs = 0;
    bool disqualified = false;

    // ---- R-03 ----
    float prevThrottle = 0.f;
    bool jumpJudged = false;

    // ---- R-04 ----
    bool pitEpisodeOpen = false;
    bool pitJudged = false;

    // ---- R-05 ----
    bool pitExitArmed = true;

    // ---- R-06 ----
    std::array<float, 8> contactCooldown{};

    // ---- R-07 ----
    float yellowOverS = 0.f;
    bool yellowOverJudged = false;
    std::array<std::int8_t, 8> sectorOrder{};

    // ---- R-08 ----
    bool blueFlag = false;
    float blueTravelledM = 0.f;
    float blueLastD = 0.f;
    bool blueJudged = false;

    // ---- R-09 ----
    bool drsAvailable = false;
    bool drsViolationJudged = false;

    // 当前所在 sector 与"它现在是黄旗"（HUD / AI 读这一份，不各自重算）
    int sector = -1;
    bool inYellowSector = false;

    // R-05/R-13 的出口线穿越检测（上一采样的 pit 走廊弧长；不在走廊上 = −1）
    float lastCorridorD = -1.f;
};

// 每车几何校准（轮距/轴距 + 轮胎抓地预算）。`aLatBase` 与 AI 的 vTarget 用同
// 一个式子（Game.cpp:1044-1045），所以 R-07 的"AI 自己过弯速度的 0.75 倍"不是
// 一个新常数。配置放在 Reset 之外：RulesReset 只清比赛状态，不清车。
struct CarCalib {
    float wheelbase = 3.6f;
    float trackWidth = 1.58f;
    float aLatBase = 0.f;
};

class RuleSystem {
public:
    // 每场开始调用一次：装填阈值与赛道。`track` 必须活得比本对象久。
    void Configure(const RuleLimits& limits, const Track* track);
    void SetCarGeometry(int seat, float wheelbase, float trackWidth, float aLatBase);
    // §4.3：进入 Menu/RaceSetup/Finished→Countdown 都清空。
    void Reset();

    // 每 sim 帧调用。内部按 20 Hz 节流（R-03 除外）。
    void Tick(const Frame& frame);

    // 自动重置：作废当前出界段（§4.4 最后一行）。
    void NotifyReset(int seat);

    // R-10/R-11：一次越线。返回该圈是否有效；有效时顺带更新 bestLapTime。
    struct LapOutcome {
        bool valid = true;
        float lastLapTime = 0.f;
        float bestLapTime = 0.f;
    };
    LapOutcome OnLapComplete(int seat, int lap, float lapTime);

    // R-11：对当前最佳圈追判删除（回落到 ring 里最近的有效圈）。
    bool DeleteBestLap(int seat);

    // R-12：完赛时一次性应用罚时（含 R-13 过期折算）。第二次调用返回 0。
    float ApplyFinishPenalties(int seat);

    // R-14：立即取消资格（终态）。
    void Disqualify(int seat, const char* reason);

    const CarRuleState& Car(int seat) const;
    const RuleLimits& Limits() const { return limits_; }
    // 全局旗语（§4.7）：bit i = sector i 是黄旗。
    std::uint16_t YellowMask() const { return yellowMask_; }
    bool GreenFlag() const { return yellowMask_ == 0; }

    // R-07：某车在 d 处的黄旗限速（m/s）。调用方（AI）取 min(vTarget, 这个值)。
    float YellowSpeedLimit(int seat, float d) const;
    // R-09：某车当前是否拿到"可用"位（区 + 前车差）。
    bool DrsAvailable(int seat) const;
    // 测试钩子：改 R-09 的 1 s 前车规则（0 = 只判区内）。单车门禁用它。
    // 存在这里而不是只改 limits_，因为 Configure 可能晚于这个调用（门禁在
    // 倒计时阶段就开始判 DRS），那样覆盖会被冲掉。
    void SetDrsGapS(float seconds) { drsGapOverride_ = seconds; }
    float EffectiveDrsGapS() const {
        return drsGapOverride_ >= 0.f ? drsGapOverride_ : limits_.drsGapS;
    }
    // 某车所在 sector 是否黄旗（HUD / AI 用）。
    bool InYellowSector(int seat) const;

    std::vector<PenaltyEvent> DrainEvents();

private:
    void EvaluateJumpStart(const Frame& frame);
    void EvaluateOffTrack(int seat, const CarSample& car, float step);
    void JudgeCut(int seat);
    void EvaluatePitSpeed(int seat, const CarSample& car);
    void EvaluateUnsafeRelease(int seat, const CarSample& car, const Frame& frame);
    void EvaluateContacts(const Frame& frame, float step);
    void EvaluateYellow(const Frame& frame, float step);
    void EvaluateBlueFlag(const Frame& frame, float step);
    void EvaluateDrs(const Frame& frame);
    void EvaluateDriveThrough(int seat, const CarSample& car, bool crossedExit);
    void TickDriveLap(int seat);

    void Push(int seat, PenaltyKind kind, float value);
    void MarkLapDirty(int seat);
    void RecomputeBest(int seat);
    int PitCorridor() const;
    float PitZoneStart() const;
    float PitZoneEnd() const;
    bool TrackReady() const { return track_ != nullptr && track_->CorridorCount() > 0; }

    RuleLimits limits_{};
    // >= 0 时覆盖 limits_.drsGapS（单车门禁用）。见 SetDrsGapS。
    float drsGapOverride_ = -1.f;
    const Track* track_ = nullptr;
    int pitCorridor_ = -1;
    float pitZoneStart_ = 0.f;
    float pitZoneEnd_ = 0.f;
    float pitExitMainD_ = 0.f;

    std::array<CarRuleState, 8> cars_{};
    std::array<CarCalib, 8> calib_{};
    std::uint16_t yellowMask_ = 0;
    std::array<float, 8> yellowClearS_{};
    std::array<float, 8> yellowCauseS_{};
    std::vector<PenaltyEvent> events_;
    float accum_ = 0.f;
    bool greenSeen_ = false;
};

// 20 Hz 判定周期（§2 统一约定）。R-03 不看它。
constexpr float kEvalPeriod = 0.05f;
// V_ref 的曲率下限：与 AI 的 vTarget 用同一个数（Game.cpp:1042），所以"黄旗限速
// = AI 自己过弯速度的 0.75 倍"这句定义在代码里是同一个式子。
constexpr float kCurvFloor = 0.0012f;
// R-07 的"失去行进能力"速度门限（m/s）：§R-07 原文给的 8 m/s。
constexpr float kYellowDisabledSpeed = 8.f;
// R-13 的"未停车"判据（m/s）：§R-13 原文给的 5 m/s。
constexpr float kDriveThroughMinSpeed = 5.f;

}  // namespace apex::rules
