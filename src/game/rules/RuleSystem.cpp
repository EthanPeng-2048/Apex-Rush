#include "game/rules/RuleSystem.h"

#include <algorithm>
#include <cmath>

namespace apex::rules {

namespace {
// R-06 条件 3：aggressor 的车头要指向接触法线（30°）。
constexpr float kHeadOnCos = 0.86602540378f;
}  // namespace

const char* PenaltyKindName(PenaltyKind kind) {
    switch (kind) {
        case PenaltyKind::None:
            return "-";
        case PenaltyKind::Warning:
            return "WARNING";
        case PenaltyKind::LapInvalid:
            return "LAP INVALID";
        case PenaltyKind::BestLapDeleted:
            return "BEST DELETED";
        case PenaltyKind::Time5s:
            return "+5s";
        case PenaltyKind::Time10s:
            return "+10s";
        case PenaltyKind::DriveThrough:
            return "DRIVE-THROUGH";
        case PenaltyKind::Disqualified:
            return "DISQUALIFIED";
    }
    return "?";
}

float PenaltyTimeMs(PenaltyKind kind) {
    switch (kind) {
        case PenaltyKind::Time5s:
            return 5000.f;
        case PenaltyKind::Time10s:
            return 10000.f;
        default:
            return 0.f;
    }
}

void RuleSystem::Configure(const RuleLimits& limits, const Track* track) {
    limits_ = limits;
    track_ = track;
    pitCorridor_ = -1;
    pitZoneStart_ = 0.f;
    pitZoneEnd_ = 0.f;
    pitExitMainD_ = 0.f;
    if (track == nullptr) return;
    // 维修区 = 名字叫 pit 的走廊（main.cpp:3064 同一套认定：corridors[0] 是主赛道）。
    for (int c = 1; c < track->CorridorCount(); ++c) {
        if (track->CorridorAt(c).name == "pit") {
            pitCorridor_ = c;
            break;
        }
    }
    if (pitCorridor_ < 0) return;
    // 出入口线 = pit_speed 区间的两端（§R-04「入口/出口线怎么定」：不另立几何）。
    for (const ZoneRange& z : track->CorridorAt(pitCorridor_).zones) {
        if (z.kind != ZoneKind::PitSpeed) continue;
        pitZoneStart_ = z.start;
        pitZoneEnd_ = z.end;
        break;
    }
    if (pitZoneEnd_ > pitZoneStart_) {
        pitExitMainD_ = track->ProjectDistance(0, track->PositionAt(pitCorridor_, pitZoneEnd_));
    }
    accum_ = 0.f;
}

void RuleSystem::SetCarGeometry(int seat, float wheelbase, float trackWidth, float aLatBase) {
    if (seat < 0 || seat >= static_cast<int>(calib_.size())) return;
    calib_[static_cast<size_t>(seat)].wheelbase = wheelbase;
    calib_[static_cast<size_t>(seat)].trackWidth = trackWidth;
    calib_[static_cast<size_t>(seat)].aLatBase = aLatBase;
}

void RuleSystem::Reset() {
    cars_.fill(CarRuleState{});
    yellowMask_ = 0;
    yellowClearS_.fill(0.f);
    yellowCauseS_.fill(0.f);
    events_.clear();
    accum_ = 0.f;
    greenSeen_ = false;
    // calib_ 不动：RulesReset 清的是比赛状态，不是车。
}

const CarRuleState& RuleSystem::Car(int seat) const {
    static const CarRuleState kEmpty{};
    if (seat < 0 || seat >= static_cast<int>(cars_.size())) return kEmpty;
    return cars_[static_cast<size_t>(seat)];
}

int RuleSystem::PitCorridor() const { return pitCorridor_; }
float RuleSystem::PitZoneStart() const { return pitZoneStart_; }
float RuleSystem::PitZoneEnd() const { return pitZoneEnd_; }

void RuleSystem::Push(int seat, PenaltyKind kind, float value) {
    CarRuleState& st = cars_[static_cast<size_t>(seat)];
    PenaltyEvent ev;
    ev.seat = seat;
    ev.kind = kind;
    ev.lap = 0;
    ev.value = value;
    events_.push_back(ev);
    // 罚时在这里一次性累计（R-12 的"只加一次"由 ApplyFinishPenalties 保证）。
    st.penaltyMs += PenaltyTimeMs(kind);
    if (kind == PenaltyKind::DriveThrough) {
        st.drive = DriveState::Pending;
        st.driveLapsLeft = std::max(1, static_cast<int>(limits_.driveThroughLaps));
        st.servingStopped = false;
    }
    if (kind == PenaltyKind::Disqualified) st.disqualified = true;
}

void RuleSystem::MarkLapDirty(int seat) { cars_[static_cast<size_t>(seat)].lapDirty = true; }

void RuleSystem::Disqualify(int seat, const char* /*reason*/) {
    if (seat < 0 || seat >= static_cast<int>(cars_.size())) return;
    CarRuleState& st = cars_[static_cast<size_t>(seat)];
    if (st.disqualified) return;
    Push(seat, PenaltyKind::Disqualified, 0.f);
}

void RuleSystem::NotifyReset(int seat) {
    if (seat < 0 || seat >= static_cast<int>(cars_.size())) return;
    CarRuleState& st = cars_[static_cast<size_t>(seat)];
    ++st.resetSerial;
    // 瞬移回中线会让弧长跳变几百米；不丢弃这一段，每次自动重置都会被判成
    // "切弯 50 m"（§4.4 最后一行）。
    st.offPhase = OffPhase::OnTrack;
    st.offCandidateS = 0.f;
    st.offArcM = 0.f;
    st.offSide = 0;
    st.offTrackNow = false;
    for (int i = 0; i < 4; ++i) {
        st.wheelLateral[i] = 0.f;
        st.wheelOut[i] = false;
    }
    st.lastCorridorD = -1.f;
}

float RuleSystem::YellowSpeedLimit(int seat, float d) const {
    if (track_ == nullptr) return 0.f;
    const size_t idx = static_cast<size_t>(std::clamp(seat, 0, 7));
    float aLatBase = calib_[idx].aLatBase;
    // 未校准时用引擎那份横向抓地预算（不再自带一个 0.75 的字面量 —— 那是第二份
    // 真源，且只有真车一半，T36）。
    if (aLatBase <= 0.f) aLatBase = LateralGripLimit(VehicleParams{}, 0.f);
    const float curv = std::max(std::fabs(track_->CurvatureAt(d)), kCurvFloor);
    const float vRef = std::sqrt(aLatBase / curv);
    return limits_.yellowSpeedFactor * vRef;
}

bool RuleSystem::DrsAvailable(int seat) const {
    if (seat < 0 || seat >= static_cast<int>(cars_.size())) return false;
    return cars_[static_cast<size_t>(seat)].drsAvailable;
}

bool RuleSystem::InYellowSector(int seat) const {
    if (seat < 0 || seat >= static_cast<int>(cars_.size())) return false;
    return cars_[static_cast<size_t>(seat)].inYellowSector;
}

std::vector<PenaltyEvent> RuleSystem::DrainEvents() {
    std::vector<PenaltyEvent> out;
    out.swap(events_);
    return out;
}

// ---------------------------------------------------------------- R-10/R-11 --

void RuleSystem::RecomputeBest(int seat) {
    CarRuleState& st = cars_[static_cast<size_t>(seat)];
    float best = 0.f;
    for (const LapRecord& lap : st.laps) {
        if (!lap.used || !lap.valid || lap.lapTime <= 0.f) continue;
        if (best <= 0.f || lap.lapTime < best) best = lap.lapTime;
    }
    st.bestLapTime = best;
}

RuleSystem::LapOutcome RuleSystem::OnLapComplete(int seat, int lap, float lapTime) {
    LapOutcome out;
    if (seat < 0 || seat >= static_cast<int>(cars_.size())) return out;
    CarRuleState& st = cars_[static_cast<size_t>(seat)];
    const bool valid = !st.lapDirty;
    // 越线那一刻写 ring（§4.5）。`lapTime` 照常记，有效位来自 lapDirty。
    st.laps[static_cast<size_t>(st.lapRingNext)] = LapRecord{lap, lapTime, valid, true};
    st.lapRingNext = (st.lapRingNext + 1) % kLapRingSize;
    st.lapDirty = false;
    st.lapOffTrackCount = 0;
    st.offWarned = false;
    RecomputeBest(seat);
    TickDriveLap(seat);
    out.valid = valid;
    out.lastLapTime = lapTime;
    out.bestLapTime = st.bestLapTime;
    return out;
}

bool RuleSystem::DeleteBestLap(int seat) {
    if (seat < 0 || seat >= static_cast<int>(cars_.size())) return false;
    CarRuleState& st = cars_[static_cast<size_t>(seat)];
    if (st.bestLapTime <= 0.f) return false;
    bool cleared = false;
    for (LapRecord& lap : st.laps) {
        if (!lap.used || !lap.valid) continue;
        if (std::fabs(lap.lapTime - st.bestLapTime) > 1e-4f) continue;
        lap.valid = false;
        cleared = true;
    }
    if (!cleared) return false;
    const float before = st.bestLapTime;
    RecomputeBest(seat);
    Push(seat, PenaltyKind::BestLapDeleted, before);
    return true;
}

void RuleSystem::TickDriveLap(int seat) {
    CarRuleState& st = cars_[static_cast<size_t>(seat)];
    if (st.drive != DriveState::Pending) return;
    st.driveLapsLeft -= 1;
    if (st.driveLapsLeft > 0) return;
    // R-13 ②：圈内未服务 → 折算 +20 s，并计入 R-14 的 DSQ 计数。
    st.drive = DriveState::Expired;
    st.penaltyMs += limits_.driveThroughExpireMs;
    PenaltyEvent ev;
    ev.seat = seat;
    ev.kind = PenaltyKind::Time10s;   // 事件只用于 HUD；罚时已按 expire_ms 累计
    ev.value = limits_.driveThroughExpireMs;
    events_.push_back(ev);
    ++st.unservedDriveThroughs;
    if (st.unservedDriveThroughs >= 3) Push(seat, PenaltyKind::Disqualified, 0.f);
}

float RuleSystem::ApplyFinishPenalties(int seat) {
    if (seat < 0 || seat >= static_cast<int>(cars_.size())) return 0.f;
    CarRuleState& st = cars_[static_cast<size_t>(seat)];
    if (st.penaltyApplied) return 0.f;
    st.penaltyApplied = true;
    return st.penaltyMs / 1000.f;
}

// ------------------------------------------------------------------ 主循环 --

void RuleSystem::Tick(const Frame& frame) {
    if (track_ == nullptr || frame.cars == nullptr || frame.carCount <= 0) return;
    const int count = std::min(frame.carCount, static_cast<int>(cars_.size()));

    // R-03：输入边沿按 sim 帧采（倒计时期间没有别的规则要判）。
    if (frame.countdown) {
        EvaluateJumpStart(frame);
        accum_ = 0.f;
        greenSeen_ = false;
        return;
    }
    if (!frame.racing) return;
    if (!greenSeen_) {
        // Countdown → Racing 那一刻（§4.3）：旗语回到绿、本圈重新开始记。
        greenSeen_ = true;
        yellowMask_ = 0;
        yellowCauseS_.fill(0.f);
        yellowClearS_.fill(0.f);
        for (int s = 0; s < count; ++s) {
            cars_[static_cast<size_t>(s)].lapDirty = false;
            cars_[static_cast<size_t>(s)].jumpJudged = false;
        }
    }

    accum_ += frame.dt;
    if (accum_ < kEvalPeriod) return;
    const float step = std::min(accum_, 0.2f);
    accum_ = 0.f;

    for (int s = 0; s < count; ++s) {
        CarRuleState& st = cars_[static_cast<size_t>(s)];
        const CarSample& car = frame.cars[s];
        if (!car.present) continue;
        for (float& cd : st.contactCooldown) cd = std::max(0.f, cd - step);

        // 出口线穿越（R-05 / R-13 共用同一份判据，避免两套"出维修区"定义）。
        bool crossedExit = false;
        if (pitCorridor_ >= 0) {
            if (car.corridor == pitCorridor_) {
                if (st.lastCorridorD >= 0.f && st.lastCorridorD < pitZoneEnd_ &&
                    car.corridorD >= pitZoneEnd_) {
                    crossedExit = true;
                }
                st.lastCorridorD = car.corridorD;
            } else {
                st.lastCorridorD = -1.f;
            }
        }

        EvaluateOffTrack(s, car, step);
        EvaluatePitSpeed(s, car);
        EvaluateDriveThrough(s, car, crossedExit);
        if (crossedExit) EvaluateUnsafeRelease(s, car, frame);
    }
    EvaluateYellow(frame, step);
    EvaluateBlueFlag(frame, step);
    EvaluateDrs(frame);
    EvaluateContacts(frame, step);
}

// -------------------------------------------------------------------- R-03 ---

void RuleSystem::EvaluateJumpStart(const Frame& frame) {
    const int count = std::min(frame.carCount, static_cast<int>(cars_.size()));
    for (int s = 0; s < count; ++s) {
        const CarSample& car = frame.cars[s];
        if (!car.present) continue;
        CarRuleState& st = cars_[static_cast<size_t>(s)];
        const float prev = st.prevThrottle;
        st.prevThrottle = car.throttle;
        if (st.jumpJudged) continue;
        // 上升沿：< 0.2 → ≥ 0.5（§R-03）。落在 [green − jump_window_s, green) 内才判。
        const bool edge = prev < 0.2f && car.throttle >= 0.5f;
        if (!edge) continue;
        if (frame.secondsToGreen < 0.f) continue;                    // 已经绿了
        if (frame.secondsToGreen > limits_.jumpWindowS) continue;    // 太早，不在窗口
        st.jumpJudged = true;
        Push(s, PenaltyKind::DriveThrough, frame.secondsToGreen);
    }
}

// -------------------------------------------------------------- R-01 / R-02 ---

void RuleSystem::EvaluateOffTrack(int seat, const CarSample& car, float step) {
    CarRuleState& st = cars_[static_cast<size_t>(seat)];
    // 走廊归属（§R-01 第 3 条）：车在 pit 走廊（走廊 1）时不判 R-01——pit lane 里
    // 压线是维修区违规，不是赛道边界。
    if (pitCorridor_ >= 0 && car.corridor == pitCorridor_) {
        st.offPhase = OffPhase::OnTrack;
        st.offCandidateS = 0.f;
        st.offArcM = 0.f;
        st.offTrackNow = false;
        for (int i = 0; i < 4; ++i) st.wheelOut[i] = false;
        return;
    }
    const CarCalib& cal = calib_[static_cast<size_t>(seat)];
    const std::array<Vec3, 4> hubs = WheelHubs(car.chassis, cal.wheelbase, cal.trackWidth);
    const WheelOutside wo = WheelsOutside(*track_, 0, hubs, car.d);
    for (int i = 0; i < 4; ++i) {
        st.wheelLateral[i] = wo.lateral[i];
        st.wheelOut[i] = wo.outLeft[i] || wo.outRight[i];
    }
    const bool out = wo.fourWheelsOut();
    st.offTrackNow = out;
    const float length = track_->TotalLength();

    switch (st.offPhase) {
        case OffPhase::OnTrack:
            if (out) {
                st.offPhase = OffPhase::Candidate;
                st.offCandidateS = 0.f;
                st.offSide = wo.side();
            }
            break;
        case OffPhase::Candidate:
            if (!out) {
                // 去抖：不足 offtrack_min_s 就回内 → 丢弃，不记事件。
                st.offPhase = OffPhase::OnTrack;
                st.offCandidateS = 0.f;
            } else {
                st.offCandidateS += step;
                st.offSide = wo.side();
                if (st.offCandidateS >= limits_.offTrackMinS) {
                    st.offPhase = OffPhase::Off;
                    st.offEntryD = car.d;
                    st.offPrevD = car.d;
                    st.offArcM = 0.f;
                    st.offSegmentSerial = st.resetSerial;
                }
            }
            break;
        case OffPhase::Off:
            if (st.offSegmentSerial != st.resetSerial) {
                // 期间被自动重置过：这一段作废（弧长跳变不是切弯）。
                st.offPhase = OffPhase::OnTrack;
                st.offArcM = 0.f;
                break;
            }
            if (out) {
                st.offArcM += WrapDelta(car.d, st.offPrevD, length);
                st.offPrevD = car.d;
            } else {
                JudgeCut(seat);
                st.offPhase = OffPhase::OnTrack;
                st.offArcM = 0.f;
                st.offSide = 0;
            }
            break;
    }
}

void RuleSystem::JudgeCut(int seat) {
    CarRuleState& st = cars_[static_cast<size_t>(seat)];
    const float arc = st.offArcM;
    if (st.offSide == 0) return;
    if (arc > 0.f) ++st.lapOffTrackCount;
    // R-01 的附加罚：单圈出界次数超过 offtrack_warn_count → Warning（只发一次）。
    if (!st.offWarned && static_cast<float>(st.lapOffTrackCount) > limits_.offTrackWarnCount) {
        st.offWarned = true;
        Push(seat, PenaltyKind::Warning, static_cast<float>(st.lapOffTrackCount));
    }
    // R-02：出界发生在弯的内侧，且沿弧长前进 ≥ cut_gain_min_m。
    // 为什么不用时间差：时间差需要一条参考圈，而参考圈受驾驶水平/物理标定影响；
    // 弧长判据只用本车这一段自己的两个数，与速度无关、可离线复现。
    const float midD = st.offEntryD + 0.5f * arc;
    const float curv = SignedCurvatureAt(*track_, 0, midD);
    const int inside = InsideSide(curv);
    const bool cut = (st.offSide == inside) && arc >= limits_.cutGainMinM;
    if (!cut) return;
    MarkLapDirty(seat);
    Push(seat, PenaltyKind::LapInvalid, arc);
    if (arc >= limits_.cutHeavyM) Push(seat, PenaltyKind::Time5s, arc);
}

// -------------------------------------------------------------------- R-04 ---

void RuleSystem::EvaluatePitSpeed(int seat, const CarSample& car) {
    CarRuleState& st = cars_[static_cast<size_t>(seat)];
    if (pitCorridor_ < 0) return;
    const bool inZone = car.inPitZone && car.corridor == pitCorridor_;
    if (!inZone) {
        // 离开限速区 → 下一段进入重新开一个 episode（一次穿越只判一次，避免
        // 20 Hz 判出 20 个 +5 s）。
        st.pitEpisodeOpen = false;
        st.pitJudged = false;
        return;
    }
    if (!st.pitEpisodeOpen) {
        st.pitEpisodeOpen = true;
        st.pitJudged = false;
    }
    if (st.pitJudged) return;
    const float limit = limits_.pitSpeedKmh;
    if (car.speedKmh <= limit) return;   // 严格大于，不做"超一点就算了"的容差
    st.pitJudged = true;
    const float over = car.speedKmh - limit;
    if (car.speedKmh > limit * limits_.pitSpeedDsqFactor) {
        Push(seat, PenaltyKind::Disqualified, over);
    } else if (over <= limits_.pitSpeedMajorKmh) {
        Push(seat, PenaltyKind::Time5s, over);
    } else {
        Push(seat, PenaltyKind::Time10s, over);
    }
}

// -------------------------------------------------------------------- R-05 ---

void RuleSystem::EvaluateUnsafeRelease(int seat, const CarSample& car, const Frame& frame) {
    if (pitCorridor_ < 0) return;
    const float length = track_->TotalLength();
    const Vec3 exitForward = track_->ForwardAt(0, pitExitMainD_);
    const float limit = limits_.unsafeReleaseClosingKmh;
    for (int other = 0; other < frame.carCount; ++other) {
        if (other == seat) continue;
        const CarSample& a = frame.cars[other];
        if (!a.present || a.corridor != 0) continue;
        const float gap = WrapDelta(a.d, pitExitMainD_, length);
        if (gap < -limits_.unsafeReleaseBehindM || gap > limits_.unsafeReleaseAheadM) continue;
        // 相对接近速度：沿出口处赛道切线的投影（A 比 B 快多少，m/s）。
        const float closing = Dot(a.velocity - car.velocity, exitForward) * 3.6f;
        if (closing < limit) continue;
        Push(seat, PenaltyKind::Time5s, gap);
        break;   // 一次放出只判一次（同一次穿越可能有几辆车在窗内）
    }
}

// --------------------------------------------------------------- R-13 服务 ---

void RuleSystem::EvaluateDriveThrough(int seat, const CarSample& car, bool crossedExit) {
    CarRuleState& st = cars_[static_cast<size_t>(seat)];
    if (st.drive == DriveState::Pending) {
        if (car.inPitZone && car.corridor == pitCorridor_) {
            st.drive = DriveState::Serving;
            st.servingStopped = false;
        }
        return;
    }
    if (st.drive != DriveState::Serving) return;
    if (car.speed <= kDriveThroughMinSpeed) st.servingStopped = true;
    if (crossedExit) {
        if (!st.servingStopped) {
            st.drive = DriveState::Served;
            PenaltyEvent ev;
            ev.seat = seat;
            ev.kind = PenaltyKind::None;
            ev.value = 0.f;
            events_.push_back(ev);
        } else {
            // 中途停车不算服务：退回未服务，不消耗圈数。
            st.drive = DriveState::Pending;
            st.servingStopped = false;
        }
        return;
    }
    // 中途掉头/退出 pit 走廊 → 回到 Pending（不消耗圈数）。
    if (st.lastCorridorD < 0.f && !car.inPitZone) {
        st.drive = DriveState::Pending;
        st.servingStopped = false;
    }
}

// -------------------------------------------------------------------- R-06 ---

void RuleSystem::EvaluateContacts(const Frame& frame, float step) {
    (void)step;
    const float minImpact = limits_.contactMinKmh / 3.6f;
    for (int i = 0; i < frame.contactCount; ++i) {
        const ContactSample& c = frame.contacts[i];
        if (c.seatA < 0 || c.seatB < 0 || c.seatA == c.seatB) continue;
        if (c.seatA >= static_cast<int>(cars_.size()) ||
            c.seatB >= static_cast<int>(cars_.size())) {
            continue;
        }
        if (c.impactSpeed < minImpact) continue;
        const Vec3 n = c.normal;   // A → B
        // 谁是"从后面顶上去"的那辆：progress 含圈数（Game.cpp:1225），后面的那辆
        // 才是候选 aggressor。
        //
        // 与 rules-v3 §R-06 的字面公式的差异（写清楚，不偷偷改）：文档写
        // `aggressor = Dot(vA − vB, n) > 0 ? A : B`。那个式子的物理含义是
        // "这一对的间距在缩小"，不是"谁在往里挤"——当前车静止、后车追尾时，
        // 它会把静止的前车判成 aggressor，再被 `rearEnd` 否掉，于是**真正的
        // 追尾永远不判**（门禁 6 的 ② 会红）。所以这里把"在后"（progress 次序）
        // 作为归属条件、把"间距在缩小"作为必要条件，两条合起来才是文档 §R-06 的
        // 意图（"rear-ending a car ahead is a fault, being rear-ended is not"）。
        const bool aRear = c.progressA < c.progressB;
        const int aggSeat = aRear ? c.seatA : c.seatB;
        const int vicSeat = aRear ? c.seatB : c.seatA;
        const Vec3 aggVel = aRear ? c.velA : c.velB;
        const Vec3 vicVel = aRear ? c.velB : c.velA;
        const Vec3 aggForward = aRear ? c.fwdA : c.fwdB;
        // 后车 → 前车的方向：n 是 A→B，所以 A 在后时它就是 n，否则取反。
        const Vec3 nRearToFront = aRear ? n : Vec3{-n.x, -n.y, -n.z};
        // 1) 间距在缩小：后车相对前车的速度指向前车。
        const bool closing = Dot(aggVel - vicVel, nRearToFront) > 0.f;
        // 2) 不是并排擦碰：后车的车头要指向接触法线（cos 30° 以内）。
        const bool headOn = Dot(Normalize(aggForward), Normalize(nRearToFront)) > kHeadOnCos;
        if (!(closing && headOn)) continue;
        CarRuleState& st = cars_[static_cast<size_t>(aggSeat)];
        if (st.contactCooldown[static_cast<size_t>(vicSeat)] > 0.f) continue;
        // 去抖：同一对 seat 每 contact_cooldown_s 只判一次（一次长刮蹭不会被
        // 240 Hz 判 480 次）。
        st.contactCooldown[static_cast<size_t>(vicSeat)] = limits_.contactCooldownS;
        const float kmh = c.impactSpeed * 3.6f;
        if (kmh >= limits_.contactDriveThroughKmh) {
            Push(aggSeat, PenaltyKind::DriveThrough, kmh);
        } else if (kmh >= limits_.contactPenaltyKmh) {
            Push(aggSeat, PenaltyKind::Time5s, kmh);
        } else {
            Push(aggSeat, PenaltyKind::Warning, kmh);
        }
    }
}

// -------------------------------------------------------------------- R-07 ---

void RuleSystem::EvaluateYellow(const Frame& frame, float step) {
    const int sectors = SectorCount(*track_, 0);
    if (sectors <= 0) return;
    // 1) 黄旗本身：某 sector 内有车"失能"（四轮出界 且 speed < 8 m/s）持续
    //    ≥ yellow_cause_s → 该 sector 变黄；恢复需要该 sector 内无失能车
    //    持续 ≥ yellow_clear_s。
    for (int8_t s = 0; s < sectors && s < 16; ++s) {
        bool disabled = false;
        for (int k = 0; k < frame.carCount; ++k) {
            const CarSample& car = frame.cars[k];
            if (!car.present) continue;
            if (SectorIndexAt(*track_, 0, car.d) != s) continue;
            if (cars_[static_cast<size_t>(k)].offTrackNow &&
                car.speed < kYellowDisabledSpeed) {
                disabled = true;
                break;
            }
        }
        const std::uint16_t bit = static_cast<std::uint16_t>(1u << s);
        if (disabled) {
            yellowClearS_[static_cast<size_t>(s)] = 0.f;
            yellowCauseS_[static_cast<size_t>(s)] += step;
            if (yellowCauseS_[static_cast<size_t>(s)] >= limits_.yellowCauseS) {
                yellowMask_ |= bit;
            }
        } else {
            yellowCauseS_[static_cast<size_t>(s)] = 0.f;
            if (yellowMask_ & bit) {
                yellowClearS_[static_cast<size_t>(s)] += step;
                if (yellowClearS_[static_cast<size_t>(s)] >= limits_.yellowClearS) {
                    yellowMask_ &= static_cast<std::uint16_t>(~bit);
                }
            }
        }
    }

    // 2) 黄旗下超速 + 3) 黄旗下超车。界限用 V_yellow(d) = factor × V_ref(d)，
    //    即"必须降到 AI 自己过弯速度的 factor 倍"——不依赖作者逐段填速度。
    for (int k = 0; k < frame.carCount; ++k) {
        const CarSample& car = frame.cars[k];
        if (!car.present) continue;
        CarRuleState& st = cars_[static_cast<size_t>(k)];
        const int sector = SectorIndexAt(*track_, 0, car.d);
        const bool yellow = sector >= 0 && (yellowMask_ & (1u << sector)) != 0;
        st.sector = sector;
        st.inYellowSector = yellow;
        if (!yellow) {
            st.yellowOverS = 0.f;
            st.yellowOverJudged = false;
            st.sectorOrder.fill(0);
            continue;
        }
        const float vYellow = YellowSpeedLimit(k, car.d);
        if (car.speed > vYellow) {
            st.yellowOverS += step;
            if (!st.yellowOverJudged && st.yellowOverS >= limits_.yellowOverS) {
                st.yellowOverJudged = true;
                MarkLapDirty(k);
                Push(k, PenaltyKind::LapInvalid, car.speed - vYellow);
                Push(k, PenaltyKind::Warning, car.speed - vYellow);
            }
        } else {
            st.yellowOverS = 0.f;
            st.yellowOverJudged = false;
        }
        // 超车：同 sector 内 progress 次序互换 → Time5s（给超过去的那辆）。
        for (int o = 0; o < frame.carCount; ++o) {
            if (o == k) continue;
            const CarSample& other = frame.cars[o];
            if (!other.present) continue;
            if (SectorIndexAt(*track_, 0, other.d) != sector) continue;
            const float rel = WrapDelta(car.d, other.d, track_->TotalLength());
            const std::int8_t sign = rel > 0.f ? 1 : (rel < 0.f ? -1 : 0);
            const std::int8_t prev = st.sectorOrder[static_cast<size_t>(o)];
            st.sectorOrder[static_cast<size_t>(o)] = sign;
            if (prev < 0 && sign > 0) Push(k, PenaltyKind::Time5s, rel);
        }
    }
}

// -------------------------------------------------------------------- R-08 ---

void RuleSystem::EvaluateBlueFlag(const Frame& frame, float step) {
    (void)step;
    const float length = track_->TotalLength();
    for (int b = 0; b < frame.carCount; ++b) {
        const CarSample& me = frame.cars[b];
        if (!me.present) continue;
        CarRuleState& st = cars_[static_cast<size_t>(b)];
        // 被套圈车 B：找一辆"A 圈数更多 且 在 B 后方 gap 秒以内"的车 A。
        int lapperSeat = -1;
        float bestGapS = 1e9f;
        float gapM = 0.f;
        for (int a = 0; a < frame.carCount; ++a) {
            if (a == b) continue;
            const CarSample& other = frame.cars[a];
            if (!other.present) continue;
            if (other.lap <= me.lap) continue;                 // A 必须圈数更多
            const float gap = WrapDelta(me.d, other.d, length);  // A 在 B 后面多少米
            if (gap <= 0.f) continue;
            const float gapS = gap / std::max(other.speed, 5.f);  // 防空速除零
            if (gapS > limits_.blueFlagGapS) continue;
            if (gapS < bestGapS) {
                bestGapS = gapS;
                lapperSeat = a;
                gapM = gap;
            }
        }
        if (lapperSeat < 0) {
            // 没人在接近：蓝旗撤回（不判罚）。圈数变化时也重开窗口。
            st.blueFlag = false;
            st.blueJudged = false;
            st.blueTravelledM = 0.f;
            continue;
        }
        if (!st.blueFlag) {
            st.blueFlag = true;
            st.blueJudged = false;
            st.blueTravelledM = 0.f;
            st.blueLastD = frame.cars[lapperSeat].d;
        }
        const float travelled = WrapDelta(frame.cars[lapperSeat].d, st.blueLastD, length);
        st.blueLastD = frame.cars[lapperSeat].d;
        if (travelled > 0.f) st.blueTravelledM += travelled;
        // 超越完成判据：A 的弧长次序越过 B（wrap(dB − dA) 由正变负）。
        // 注：rules-v3 §R-08 写的 `progress(B) > progress(A)` 在跨圈时恒真
        // （progress 含圈数），照抄会永不判罚；这里用同一个 wrap 语义的弧长次序。
        const bool passed = WrapDelta(me.d, frame.cars[lapperSeat].d, length) < 0.f;
        if (passed) {
            st.blueFlag = false;
            st.blueJudged = false;
            st.blueTravelledM = 0.f;
            continue;
        }
        if (!st.blueJudged && st.blueTravelledM >= limits_.bluePassWindowM) {
            st.blueJudged = true;
            Push(b, PenaltyKind::Time5s, gapM);
        }
    }
}

// -------------------------------------------------------------------- R-09 ---

void RuleSystem::EvaluateDrs(const Frame& frame) {
    const float length = track_->TotalLength();
    for (int k = 0; k < frame.carCount; ++k) {
        const CarSample& car = frame.cars[k];
        if (!car.present) continue;
        CarRuleState& st = cars_[static_cast<size_t>(k)];
        // 前车 = progress 最近的、正在前面那辆（含套圈）。
        int aheadSeat = -1;
        float bestProgressGap = 1e9f;
        for (int o = 0; o < frame.carCount; ++o) {
            if (o == k) continue;
            const CarSample& other = frame.cars[o];
            if (!other.present) continue;
            const float dp = other.progress - car.progress;
            if (dp <= 0.f) continue;
            if (dp < bestProgressGap) {
                bestProgressGap = dp;
                aheadSeat = o;
            }
        }
        bool gapOk = true;
        const float gapRule = EffectiveDrsGapS();
        if (gapRule > 0.f) {
            if (aheadSeat < 0) {
                gapOk = false;   // 没有前车就没有"1 秒内"可言
            } else {
                const float gapM = WrapDelta(frame.cars[aheadSeat].d, car.d, length);
                const float gapS = gapM / std::max(car.speed, 5.f);
                gapOk = gapM > 0.f && gapS <= gapRule;
            }
        }
        st.drsAvailable = track_->InDrsZone(car.d) && gapOk;
        // 黄旗下 DRS 必须关闭：开着就判 LapInvalid + Warning（每个 episode 一次）。
        const int sector = SectorIndexAt(*track_, 0, car.d);
        const bool yellow = sector >= 0 && (yellowMask_ & (1u << sector)) != 0;
        if (yellow && car.drsActive) {
            if (!st.drsViolationJudged) {
                st.drsViolationJudged = true;
                MarkLapDirty(k);
                Push(k, PenaltyKind::LapInvalid, 0.f);
                Push(k, PenaltyKind::Warning, 0.f);
            }
        } else if (!yellow) {
            st.drsViolationJudged = false;
        }
    }
}

}  // namespace apex::rules
