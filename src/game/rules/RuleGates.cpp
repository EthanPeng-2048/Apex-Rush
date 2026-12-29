#include "game/rules/RuleGates.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "game/rules/RuleLimits.h"

namespace apex::rules {

namespace {

int g_fail = 0;

void Check(bool ok, const char* what, float got, float want) {
    std::printf("[%s] %s (got %.3f, target %.3f)\n", ok ? "PASS" : "FAIL", what,
                static_cast<double>(got), static_cast<double>(want));
    if (!ok) ++g_fail;
}

template <typename... Args>
void Info(const char* fmt, Args... args) {
    std::printf("[info] ");
    std::printf(fmt, static_cast<double>(args)...);
    std::printf("\n");
}

// ------------------------------------------------------------------ 夹具 -----
//
// 为什么不靠作者地图：R-04/R-05/R-07/R-13 需要 pit 走廊与 sector 区，而仓库里
// 三张图只有 shanghai_intl 同时具备（且它归别人）。门禁如果只在那张图上跑，
// 换一张图就静默不判（AP-06 的"看不见所以不管"）。所以这里的判据全部跑在
// **合成夹具**上：几何是我自己给的，所以"哪边是弯心"这种事实**由构造决定**，
// 不靠被测代码自证。

// 一段圆弧：半径 R，从 θ=0 扫到 90°。`toRight` 决定向 +X 还是 −X 转。
// θ=0 处切线 = +Z；toRight 时圆心在 +X 一侧（= right 一侧），所以**内侧 = 正
// lateral**。这就是 R-02 符号的独立事实来源。
MapData MakeArcMap(bool toRight, float radius = 120.f) {
    MapData map;
    map.materials = DefaultMaterials();
    ProfileKey key;
    key.u = 0.f;
    key.params.halfWidthL = 7.f;
    key.params.halfWidthR = 7.f;
    key.params.lineWidth = 0.12f;
    key.params.kerbWidth = 1.f;
    key.params.runoffInnerL = 2.f;
    key.params.runoffInnerR = 2.f;
    key.params.camber = 0.05f;

    Corridor main;
    main.name = "main";
    main.closed = false;
    main.terrainBlend = false;
    const float sign = toRight ? 1.f : -1.f;
    for (int i = 0; i <= 10; ++i) {
        const float th = (3.14159265f / 2.f) * (static_cast<float>(i) / 10.f);
        CorridorPoint p;
        p.position = {sign * radius * (1.f - std::cos(th)), 0.f, radius * std::sin(th)};
        main.points.push_back(p);
    }
    main.profile.push_back(key);
    Zone sector;
    sector.kind = ZoneKind::Sector;
    sector.startFrac = 0.f;
    sector.endFrac = 1.f;
    main.zones.push_back(sector);
    map.corridors.push_back(main);
    return map;
}

// 闭环椭圆（长轴 220 / 短轴 150，两侧曲率符号都出现）+ pit 走廊 + 3 个 sector
// + 一条 DRS 直道 + pit_speed 区间。R-04/R-05/R-07/R-09/R-13 都在它上面跑。
MapData MakeLoopMap() {
    MapData map;
    map.materials = DefaultMaterials();
    ProfileKey key;
    key.u = 0.f;
    key.params.halfWidthL = 7.f;
    key.params.halfWidthR = 7.f;
    key.params.lineWidth = 0.12f;
    key.params.kerbWidth = 1.f;
    key.params.runoffInnerL = 2.f;
    key.params.runoffInnerR = 2.f;
    key.params.camber = 0.05f;

    Corridor main;
    main.name = "main";
    main.closed = true;
    main.terrainBlend = false;
    for (int i = 0; i < 28; ++i) {
        const float th = 6.2831853f * (static_cast<float>(i) / 28.f);
        CorridorPoint p;
        p.position = {220.f * std::cos(th), 0.f, 150.f * std::sin(th)};
        main.points.push_back(p);
    }
    main.profile.push_back(key);
    for (int s = 0; s < 3; ++s) {
        Zone z;
        z.kind = ZoneKind::Sector;
        z.startFrac = static_cast<float>(s) / 3.f;
        z.endFrac = static_cast<float>(s + 1) / 3.f;
        main.zones.push_back(z);
    }
    Zone drs;
    drs.kind = ZoneKind::Drs;
    drs.startFrac = 0.40f;
    drs.endFrac = 0.55f;
    main.zones.push_back(drs);

    Corridor pit;
    pit.name = "pit";
    pit.closed = false;
    pit.terrainBlend = false;
    // 维修道必须与主赛道**同向平行**：R-05 的相对接近速度是沿主赛道切线投影的，
    // 若夹具把 pit 摆成反向，pit 车自己的速度就在投影里主导（60 km/h 的假接近）。
    // 椭圆在 (t = 3π/2, z = −150) 处切线是 +X，所以 pit 放在 z = −185 沿 +X。
    for (int i = 0; i <= 8; ++i) {
        CorridorPoint p;
        p.position = {-90.f + 180.f * (static_cast<float>(i) / 8.f), 0.f, -185.f};
        pit.points.push_back(p);
    }
    pit.profile.push_back(key);
    Zone pitZone;
    pitZone.kind = ZoneKind::PitSpeed;
    pitZone.startFrac = 0.12f;
    pitZone.endFrac = 0.88f;
    pit.zones.push_back(pitZone);
    map.corridors.push_back(main);
    map.corridors.push_back(pit);
    return map;
}

struct Fixture {
    MapData map;
    Track track;
    void Build(IPhysicsWorld& world) { track.BuildOffline(map, world); }
};

constexpr float kWheelbase = 3.6f;
constexpr float kTrackWidth = 1.58f;
// 标定车的横向抓地预算：读引擎那一份（LateralGripLimit），不再自带一个
// kGripRef=0.75 —— 那个数只有真车的一半，于是 R-07 黄旗限速门禁在"一半抓地"的
// 车上标定，对生产路径没有判别力（docs/never-again.md AP-01，T36）。
static const float kALatBase = apex::LateralGripLimit(apex::VehicleParams{}, 0.f);

// 在 (走廊, 弧长, 横向偏移) 处按赛道朝向摆一台车，返回它的规则采样。
CarSample MakeCar(const Track& track, int corridor, float dMain, float corridorD, float lateral,
                  float speedKmh, int lap, float progress, float yawDeg = 0.f) {
    CarSample car;
    car.present = true;
    const TrackFrame frame = FrameAt(track, corridor, corridorD);
    const Vec3 fwd = track.ForwardAt(corridor, corridorD);
    const float yaw = std::atan2(fwd.x, fwd.z) + yawDeg * 0.0174532925f;
    car.chassis.position = frame.center + frame.right * lateral + Vec3{0.f, 0.5f, 0.f};
    car.chassis.rotation = Quat::FromAxisAngle(Vec3{0.f, 1.f, 0.f}, yaw);
    car.speedKmh = speedKmh;
    car.speed = speedKmh / 3.6f;
    car.velocity = Normalize(Vec3{fwd.x, 0.f, fwd.z}) * car.speed;
    car.d = dMain;
    car.corridor = corridor;
    car.corridorD = corridorD;
    car.inPitZone = corridor >= 0 && track.InZone(ZoneKind::PitSpeed, corridorD, corridor);
    car.lap = lap;
    car.progress = progress;
    return car;
}

int OutWheelCount(const Track& track, int corridor, float d, float lateral, float yawDeg) {
    const CarSample car = MakeCar(track, corridor, d, d, lateral, 0.f, 1, 0.f, yawDeg);
    const std::array<Vec3, 4> hubs = WheelHubs(car.chassis, kWheelbase, kTrackWidth);
    const WheelOutside wo = WheelsOutside(track, corridor, hubs, d);
    int n = 0;
    for (int i = 0; i < 4; ++i) {
        if (wo.outLeft[i] || wo.outRight[i]) ++n;
    }
    return n;
}

// 扫横向偏移，找"恰好 want 个轮子在外"的位置（从 dir 侧扫进线内）。这样夹具
// 不必猜半宽/白线宽——它量的是被测代码给出的白线位置，判据仍是"轮心在白线外"。
// 找不到就返回 false：夹具失败必须显形，不许退回到某个默认值继续跑（AP-06）。
bool FindLateral(const Track& track, int corridor, float d, float yawDeg, int want, float dir,
                 float* outLateral) {
    for (int i = 0; i <= 1400; ++i) {
        const float lat = dir * (14.f - 0.02f * static_cast<float>(i));
        if (OutWheelCount(track, corridor, d, lat, yawDeg) == want) {
            if (outLateral != nullptr) *outLateral = lat;
            return true;
        }
    }
    if (outLateral != nullptr) *outLateral = 0.f;
    return false;
}

bool HasEvent(const std::vector<PenaltyEvent>& evs, int seat, PenaltyKind kind) {
    for (const PenaltyEvent& e : evs) {
        if (e.seat == seat && e.kind == kind) return true;
    }
    return false;
}

int CountEvent(const std::vector<PenaltyEvent>& evs, int seat, PenaltyKind kind) {
    int n = 0;
    for (const PenaltyEvent& e : evs) {
        if (e.seat == seat && e.kind == kind) ++n;
    }
    return n;
}

float SumEventValue(const std::vector<PenaltyEvent>& evs, int seat, PenaltyKind kind) {
    float v = 0.f;
    for (const PenaltyEvent& e : evs) {
        if (e.seat == seat && e.kind == kind) v += e.value;
    }
    return v;
}

// 喂一帧（1 车或 N 车）。
void Step(RuleSystem& sys, const std::vector<CarSample>& cars, bool racing = true, float dt = 0.05f) {
    Frame frame;
    frame.dt = dt;
    frame.racing = racing;
    frame.carCount = static_cast<int>(cars.size());
    frame.cars = cars.data();
    sys.Tick(frame);
}

void ConfigureFixture(RuleSystem& sys, const Track& track, const RuleLimits& limits, int cars) {
    sys.Configure(limits, &track);
    for (int i = 0; i < cars; ++i) sys.SetCarGeometry(i, kWheelbase, kTrackWidth, kALatBase);
}

// 夹具自检：合成地图一旦没建起来（走廊被跳过 / 区被丢掉），依赖它的门禁会
// "静默不判"——那是 AP-06。所以每个夹具先把自己打印一遍。
void DumpFixture(const char* what, const Track& track) {
    std::printf("[info] %s fixture: %d corridors, lap %.1f m\n", what, track.CorridorCount(),
                static_cast<double>(track.TotalLength()));
    for (int c = 0; c < track.CorridorCount(); ++c) {
        const TrackCorridor& corr = track.CorridorAt(c);
        std::printf("[info]   corridor %d '%s' len=%.1f samples=%zu zones=%zu\n", c,
                    corr.name.c_str(), static_cast<double>(corr.length), corr.samples.size(),
                    corr.zones.size());
        for (const ZoneRange& z : corr.zones) {
            std::printf("[info]     zone kind=%d [%.1f, %.1f]\n", static_cast<int>(z.kind),
                        static_cast<double>(z.start), static_cast<double>(z.end));
        }
    }
}

}  // namespace

// =========================================================== R-01 四轮出界 ==
//
// 判别力：① 四轮在外 → 判 ② 三轮在外 → 不判 ③ 四轮在线内 → 不判
// ④ 右侧镜像同 ① ⑤ 只漂 0.14 s（< offtrack_min_s）→ 不判（去抖确实在跑）
int RunRulesOffTrackTest(IPhysicsWorld& world, const Config& config) {
    g_fail = 0;
    const std::string mapName = config.GetString("race", "map", "test_circuit");
    Fixture fx;
    fx.map = LoadMapData(DataPath("assets/maps"), mapName);
    if (!fx.map.ok) {
        std::printf("[FAIL] rules: off-track: map '%s' failed to load\n", mapName.c_str());
        return 1;
    }
    fx.Build(world);
    const Track& track = fx.track;
    const float d = 0.5f * track.TotalLength();

    auto run = [&](float lateral, int steps, float yawDeg = 0.f) {
        RuleSystem sys;
        ConfigureFixture(sys, track, DefaultRuleLimits(), 1);
        std::vector<CarSample> cars{MakeCar(track, 0, d, d, lateral, 100.f, 1, 0.f, yawDeg)};
        for (int i = 0; i < steps; ++i) Step(sys, cars);
        return sys;
    };

    // ① 四轮在外 → 判 ② 三轮在外 → 不判 ③ 四轮在线内 → 不判 ④ 右侧镜像同 ①
    float lat4 = 0.f;
    float lat3 = 0.f;
    float lat0 = 0.f;
    float lat4r = 0.f;
    const bool found4 = FindLateral(track, 0, d, 0.f, 4, -1.f, &lat4);
    const bool found3 = FindLateral(track, 0, d, 45.f, 3, -1.f, &lat3);
    const bool found0 = FindLateral(track, 0, d, 0.f, 0, -1.f, &lat0);
    const bool found4r = FindLateral(track, 0, d, 0.f, 4, 1.f, &lat4r);
    Check(found4 && found3 && found0 && found4r,
          "rules: the fixture can place 4/3/0 wheels outside (the placement is real)",
          (found4 ? 1.f : 0.f) + (found3 ? 2.f : 0.f) + (found0 ? 4.f : 0.f) +
              (found4r ? 8.f : 0.f),
          15.f);

    const RuleSystem four = run(lat4, 4);
    const RuleSystem three = run(lat3, 4, 45.f);   // 三轮在外的姿态是斜着的，必须同一个姿态
    const RuleSystem zero = run(lat0, 4);
    Info("off-track: lat(4 out)=%.2f lat(3 out)=%.2f lat(0 out)=%.2f lat(4 out, right)=%.2f", lat4,
         lat3, lat0, lat4r);
    Check(four.Car(0).offPhase == OffPhase::Off, "rules: four wheels past the line is off-track",
          static_cast<float>(four.Car(0).offPhase), static_cast<float>(OffPhase::Off));
    Check(three.Car(0).offPhase != OffPhase::Off,
          "rules: three wheels past the line is not off-track (old centre-based code would fire)",
          static_cast<float>(three.Car(0).offPhase), 0.f);
    Check(zero.Car(0).offPhase == OffPhase::OnTrack, "rules: four wheels inside the line is clean",
          static_cast<float>(zero.Car(0).offPhase), static_cast<float>(OffPhase::OnTrack));

    // 右侧镜像：白线是剖面 lateral[7]，符号搞反会让整条判定镜像。
    const RuleSystem fourRight = run(lat4r, 4);
    Check(fourRight.Car(0).offPhase == OffPhase::Off,
          "rules: the right-hand line is judged too (sign convention holds)",
          static_cast<float>(fourRight.Car(0).offPhase), static_cast<float>(OffPhase::Off));

    // 去抖：只在外 0.10 s（2 个判定周期）→ 不能进入 Off。
    const RuleSystem brief = run(lat4, 2);
    Check(brief.Car(0).offPhase == OffPhase::Candidate,
          "rules: a 0.10 s excursion stays a candidate (offtrack_min_s = 0.15 s)",
          static_cast<float>(brief.Car(0).offPhase), static_cast<float>(OffPhase::Candidate));
    return g_fail;
}

// =============================================================== R-02 切弯 ==
int RunRulesCutTest(IPhysicsWorld& world, const Config& config) {
    (void)config;
    g_fail = 0;
    // ---- 符号自证：合成右弯/左弯，内侧由构造给定，不看被测代码 ----
    Fixture right;
    right.map = MakeArcMap(true);
    right.Build(world);
    Fixture left;
    left.map = MakeArcMap(false);
    left.Build(world);
    const float dMid = 0.5f * right.track.CorridorAt(0).length;
    const float curvRight = SignedCurvatureAt(right.track, 0, dMid);
    const float curvLeft = SignedCurvatureAt(left.track, 0, dMid);
    Info("cut: signed curvature right=%.5f left=%.5f", curvRight, curvLeft);
    Check(curvRight > 0.f, "rules: a bend toward +lateral is a right-hand corner (positive)",
          curvRight, 0.05f);
    Check(curvLeft < 0.f, "rules: the mirrored bend is a left-hand corner (negative)", curvLeft,
          -0.05f);
    Check(InsideSide(curvRight) == 1, "rules: the inside of a right-hand corner is +lateral",
          static_cast<float>(InsideSide(curvRight)), 1.f);

    // ---- 20 m 内侧出界 → cut（arc ≈ 20）----
    // 轨迹：3 个采样在同一点（过 offtrack_min_s 去抖），再沿弧长推进 10 步 × 2 m，
    // 最后一步回线内触发判定。
    auto driveSegment = [](RuleSystem& sys, const Track& track, float d0, float lat, float arcM,
                           int segSteps) {
        std::vector<CarSample> cars{MakeCar(track, 0, d0, d0, lat, 60.f, 1, 0.f)};
        // 4 帧同点：第 1 帧进 Candidate，第 4 帧累计 0.15 s ≥ offtrack_min_s → Off，
        // 此时 entryD = d0（arc 从 d0 起算，正是"进入出界段"的那一刻）。
        for (int i = 0; i < 4; ++i) Step(sys, cars);
        for (int i = 1; i <= segSteps; ++i) {
            const float d = d0 + arcM * static_cast<float>(i) / static_cast<float>(segSteps);
            cars[0] = MakeCar(track, 0, d, d, lat, 60.f, 1, 0.f);
            Step(sys, cars);
        }
        const float dEnd = d0 + arcM;
        cars[0] = MakeCar(track, 0, dEnd, dEnd, 0.f, 60.f, 1, 0.f);
        Step(sys, cars);
    };

    RuleSystem inside;
    ConfigureFixture(inside, right.track, DefaultRuleLimits(), 1);
    driveSegment(inside, right.track, 40.f, 9.f, 20.f, 10);   // +lateral = 内侧
    const std::vector<PenaltyEvent> inEvents = inside.DrainEvents();
    Check(HasEvent(inEvents, 0, PenaltyKind::LapInvalid),
          "rules: cutting the inside earns the arc it skipped",
          static_cast<float>(CountEvent(inEvents, 0, PenaltyKind::LapInvalid)), 1.f);
    const float arc = SumEventValue(inEvents, 0, PenaltyKind::LapInvalid);
    Check(std::fabs(arc - 20.f) <= 0.5f, "rules: the measured cut arc is the distance skipped",
          arc, 20.f);
    Check(inside.Car(0).lapDirty, "rules: a cut marks the lap dirty",
          inside.Car(0).lapDirty ? 1.f : 0.f, 1.f);

    // ---- 外侧出界 20 m → 不判（同样四轮在外，只是不在弯心那一侧）----
    RuleSystem outside;
    ConfigureFixture(outside, right.track, DefaultRuleLimits(), 1);
    driveSegment(outside, right.track, 40.f, -9.f, 20.f, 10);
    const std::vector<PenaltyEvent> outEvents = outside.DrainEvents();
    Check(!HasEvent(outEvents, 0, PenaltyKind::LapInvalid),
          "rules: running wide on the outside is not a cut",
          static_cast<float>(CountEvent(outEvents, 0, PenaltyKind::LapInvalid)), 0.f);

    // ---- 内侧 1.5 m（< cut_gain_min_m）→ 不判 ----
    RuleSystem small;
    ConfigureFixture(small, right.track, DefaultRuleLimits(), 1);
    driveSegment(small, right.track, 40.f, 9.f, 1.5f, 3);
    Check(!HasEvent(small.DrainEvents(), 0, PenaltyKind::LapInvalid),
          "rules: a 1.5 m inner excursion is below cut_gain_min_m", 1.5f, 2.f);

    // ---- 判别力：把 cut_gain_min_m 调到 0.5，同一段 1.5 m 必须变判 ----
    RuleLimits loose = DefaultRuleLimits();
    loose.cutGainMinM = 0.5f;
    RuleSystem smallLoose;
    ConfigureFixture(smallLoose, right.track, loose, 1);
    driveSegment(smallLoose, right.track, 40.f, 9.f, 1.5f, 3);
    Check(HasEvent(smallLoose.DrainEvents(), 0, PenaltyKind::LapInvalid),
          "rules: cut_gain_min_m really drives the threshold (0.5 m -> judged)", 0.5f, 1.f);

    // ---- 左弯镜像：同侧的 −lateral 出界必须判 ----
    RuleSystem leftInside;
    ConfigureFixture(leftInside, left.track, DefaultRuleLimits(), 1);
    driveSegment(leftInside, left.track, 40.f, -9.f, 20.f, 10);
    Check(HasEvent(leftInside.DrainEvents(), 0, PenaltyKind::LapInvalid),
          "rules: the mirrored corner judges its own inside", 0.f, 1.f);
    return g_fail;
}

// ============================================================== R-03 抢跳 ==
int RunRulesJumpStartTest(IPhysicsWorld& world, const Config& config) {
    (void)config;
    g_fail = 0;
    Fixture fx;
    fx.map = MakeArcMap(true);
    fx.Build(world);

    // 一个"倒计时踏板序列"：先 0.1（在门下），再 0.9（过门），发生在 toGreen 处。
    auto runRule = [&](float toGreenAtEdge, float throttleAfter, float window, float dtBefore) {
        RuleLimits limits = DefaultRuleLimits();
        limits.jumpWindowS = window;
        RuleSystem sys;
        ConfigureFixture(sys, fx.track, limits, 1);
        std::vector<CarSample> cars{MakeCar(fx.track, 0, 40.f, 40.f, 0.f, 0.f, 0, 0.f)};
        Frame frame;
        frame.countdown = true;
        frame.carCount = 1;
        frame.cars = cars.data();
        frame.dt = 0.05f;
        // 门之前：throttle = 0.1（低于 0.2 的上升沿门槛）
        cars[0].throttle = 0.1f;
        frame.secondsToGreen = toGreenAtEdge + dtBefore;
        sys.Tick(frame);
        // 上升沿
        cars[0].throttle = throttleAfter;
        frame.secondsToGreen = toGreenAtEdge;
        sys.Tick(frame);
        return HasEvent(sys.DrainEvents(), 0, PenaltyKind::DriveThrough);
    };

    Check(runRule(0.3f, 0.9f, 0.5f, 0.1f), "rules: a jump start needs input before green", 0.f, 1.f);
    Check(!runRule(0.8f, 0.9f, 0.5f, 0.1f),
          "rules: an input edge 0.8 s before green is outside the window", 0.f, 0.f);
    Check(!runRule(-0.1f, 0.9f, 0.5f, 0.1f),
          "rules: an input edge after green is a normal start", 0.f, 0.f);
    Check(!runRule(0.3f, 0.4f, 0.5f, 0.1f),
          "rules: throttle only reaching 0.4 is not a jump-start edge", 0.f, 0.f);
    // 判别力：窗口设 1.0 s 时，0.8 s 前的那一脚必须变判。
    Check(runRule(0.8f, 0.9f, 1.0f, 0.1f),
          "rules: jump_window_s really drives the window (1.0 s -> judged)", 0.f, 1.f);
    return g_fail;
}

// ========================================================== R-04 维修区限速 ==
int RunRulesPitSpeedTest(IPhysicsWorld& world, const Config& config) {
    (void)config;
    g_fail = 0;
    Fixture fx;
    fx.map = MakeLoopMap();
    std::printf("[info] pit-speed map: %zu corridors\n", fx.map.corridors.size());
    for (const Corridor& c : fx.map.corridors) {
        std::printf("[info]   src '%s' knots=%zu zones=%zu closed=%d\n", c.name.c_str(),
                    c.points.size(), c.zones.size(), c.closed ? 1 : 0);
    }
    fx.Build(world);
    const Track& track = fx.track;
    const int pitId = 1;
    const TrackCorridor& pit = track.CorridorAt(pitId);
    float zoneStart = 0.f, zoneEnd = 0.f;
    for (const ZoneRange& z : pit.zones) {
        if (z.kind == ZoneKind::PitSpeed) {
            zoneStart = z.start;
            zoneEnd = z.end;
            break;
        }
    }

    // 一次只喂一帧：进入限速区后的第一帧就判（episode 只判一次）。
    auto runRule = [&](float corridorD, float kmh, const RuleLimits& limits) {
        RuleSystem sys;
        ConfigureFixture(sys, track, limits, 1);
        const float mainD = track.ProjectDistance(0, track.PositionAt(pitId, corridorD));
        std::vector<CarSample> cars{
            MakeCar(track, pitId, mainD, corridorD, 0.f, kmh, 1, 0.f)};
        Step(sys, cars);
        Step(sys, cars);
        return sys;
    };

    const RuleLimits base = DefaultRuleLimits();
    const float inside = zoneStart + 50.f;
    const int judged = CountEvent(runRule(inside, 90.f, base).DrainEvents(), 0,
                                  PenaltyKind::Time5s);
    const int beforeLine = CountEvent(runRule(zoneStart - 20.f, 90.f, base).DrainEvents(), 0,
                                      PenaltyKind::Time5s);
    const int at79 = CountEvent(runRule(inside, 79.9f, base).DrainEvents(), 0, PenaltyKind::Time5s);
    const int at801 = CountEvent(runRule(inside, 80.1f, base).DrainEvents(), 0, PenaltyKind::Time5s);
    const int at95 = CountEvent(runRule(inside, 95.f, base).DrainEvents(), 0, PenaltyKind::Time10s);
    Info("pit: zone [%.1f, %.1f] m, inside=%.1f m", zoneStart, zoneEnd, inside);
    Check(judged == 1, "rules: pit speeding is judged between the entry and exit lines",
          static_cast<float>(judged), 1.f);
    Check(beforeLine == 0, "rules: 90 km/h before the entry line is not a pit violation",
          static_cast<float>(beforeLine), 0.f);
    Check(at79 == 0, "rules: 79.9 km/h under an 80 limit is legal (strict >)",
          static_cast<float>(at79), 0.f);
    Check(at801 == 1, "rules: 80.1 km/h is already over the limit", static_cast<float>(at801), 1.f);
    Check(at95 == 1, "rules: +15 km/h lands in the Time10s tier", static_cast<float>(at95), 1.f);

    // 判别力：限速设 100 时 90 km/h 必须不判（证明读的是 limits，不是常数）。
    RuleLimits fast = base;
    fast.pitSpeedKmh = 100.f;
    Check(CountEvent(runRule(inside, 90.f, fast).DrainEvents(), 0, PenaltyKind::Time5s) == 0,
          "rules: pit_speed_kmh really drives the limit (100 -> legal)", 0.f, 0.f);

    // 一次穿越只判一次：连续 40 帧超速仍然只有 1 个罚则。
    RuleSystem sustained;
    ConfigureFixture(sustained, track, base, 1);
    const float mainD = track.ProjectDistance(0, track.PositionAt(pitId, inside));
    std::vector<CarSample> cars{MakeCar(track, pitId, mainD, inside, 0.f, 85.f, 1, 0.f)};
    for (int i = 0; i < 40; ++i) Step(sustained, cars);
    Check(CountEvent(sustained.DrainEvents(), 0, PenaltyKind::Time5s) == 1,
          "rules: one pit-lane pass earns one penalty, not 20 Hz x seconds", 1.f, 1.f);
    return g_fail;
}

// ======================================================== R-05 不安全合流 ==
int RunRulesUnsafeReleaseTest(IPhysicsWorld& world, const Config& config) {
    (void)config;
    g_fail = 0;
    Fixture fx;
    fx.map = MakeLoopMap();
    fx.Build(world);
    const Track& track = fx.track;
    const int pitId = 1;
    float zoneEnd = 0.f;
    for (const ZoneRange& z : track.CorridorAt(pitId).zones) {
        if (z.kind == ZoneKind::PitSpeed) zoneEnd = z.end;
    }
    const float exitMainD = track.ProjectDistance(0, track.PositionAt(pitId, zoneEnd));
    const float lapLen = track.TotalLength();

    // B 出 pit；A 在主赛道 gapM 处。相对接近速度 = A 的速度沿赛道切向投影。
    auto runRule = [&](float gapM, float aSpeedKmh) {
        RuleSystem sys;
        ConfigureFixture(sys, track, DefaultRuleLimits(), 2);
        const float mainD = exitMainD;
        std::vector<CarSample> cars(2);
        // 第一帧：B 还在出口线之前（armed）
        cars[0] = MakeCar(track, pitId, mainD, zoneEnd - 2.f, 0.f, 60.f, 1, 0.f, 0.f);
        cars[1] = MakeCar(track, 0, std::fmod(exitMainD + gapM + lapLen, lapLen),
                          std::fmod(exitMainD + gapM + lapLen, lapLen), 0.f, aSpeedKmh, 1,
                          static_cast<float>(std::fmod(exitMainD + gapM + lapLen, lapLen) / lapLen));
        Step(sys, cars);
        // 第二帧：B 越过出口线 → 判
        cars[0] = MakeCar(track, pitId, mainD, zoneEnd + 2.f, 0.f, 60.f, 1, 0.f, 0.f);
        Step(sys, cars);
        return sys;
    };

    // A 的速度决定相对接近速度（B 一律 60 km/h）：100 → 接近 40；65 → 接近 5；
    // 20 → A 更慢（负接近）。
    const int ahead30 = CountEvent(runRule(30.f, 100.f).DrainEvents(), 0, PenaltyKind::Time5s);
    const int ahead80 = CountEvent(runRule(80.f, 100.f).DrainEvents(), 0, PenaltyKind::Time5s);
    const int closing5 = CountEvent(runRule(30.f, 65.f).DrainEvents(), 0, PenaltyKind::Time5s);
    // A 在减速（相对速度为负）：窗内也不判——方向而不是距离在起作用。
    const int reversed = CountEvent(runRule(-30.f, 20.f).DrainEvents(), 0, PenaltyKind::Time5s);
    Info("release: A 100 km/h gaps +30/+80, closing 40/5 km/h; exitMainD=%.1f", exitMainD);
    Check(ahead30 == 1, "rules: an unsafe release needs a car inside the conflict window",
          static_cast<float>(ahead30), 1.f);
    Check(ahead80 == 0, "rules: a car 80 m ahead is outside the window (+60 m)",
          static_cast<float>(ahead80), 0.f);
    Check(closing5 == 0, "rules: 5 km/h of closing speed is not an unsafe release",
          static_cast<float>(closing5), 0.f);
    Check(reversed == 0, "rules: a car closing from behind (negative) does not trigger",
          static_cast<float>(reversed), 0.f);
    return g_fail;
}

// ========================================================= R-06 碰撞归责 ==
int RunRulesContactFaultTest(IPhysicsWorld& world, const Config& config) {
    (void)config;
    g_fail = 0;
    Fixture fx;
    fx.map = MakeArcMap(true);
    fx.Build(world);

    const Vec3 fwd{0.f, 0.f, 1.f};
    // 造一次接触。`aggressor` 是后车（progress 更小），`headDeg` 是它的车头与
    // "后车→前车"方向的夹角；`impactKmh` 是沿法线的闭合速度。
    auto runContact = [&](int aggressor, float impactKmh, float headDeg, const RuleLimits& limits) {
        RuleSystem sys;
        ConfigureFixture(sys, fx.track, limits, 2);
        // seatA 固定 0、seatB 固定 1，两车都朝 +Z 行驶，法线 A→B 由"谁在前"决定。
        // ① aggressor=0：A 在后 → A→B 指向前方（+Z），progressA < progressB
        // ② aggressor=1：B 在后 → A→B 指向后方（−Z），progressB < progressA
        const bool aRear = aggressor == 0;
        ContactSample c;
        c.seatA = 0;
        c.seatB = 1;
        c.normal = aRear ? fwd : Vec3{0.f, 0.f, -1.f};
        c.impactSpeed = impactKmh / 3.6f;
        const float th = headDeg * 0.0174532925f;
        // 后车车头 = +Z 绕 Y 轴偏 headDeg（始终朝前，只是歪了 headDeg）。
        const Vec3 aggFwd{std::sin(th), 0.f, std::cos(th)};
        c.velA = aRear ? fwd * c.impactSpeed : Vec3{0.f, 0.f, 0.f};
        c.velB = aRear ? Vec3{0.f, 0.f, 0.f} : fwd * c.impactSpeed;
        c.fwdA = aRear ? aggFwd : fwd;
        c.fwdB = aRear ? fwd : aggFwd;
        c.progressA = aRear ? 0.40f : 0.42f;
        c.progressB = aRear ? 0.42f : 0.40f;
        Frame frame;
        frame.dt = 0.05f;
        frame.racing = true;
        frame.carCount = 2;
        std::vector<CarSample> cars(2, MakeCar(fx.track, 0, 40.f, 40.f, 0.f, 0.f, 1, 0.f));
        frame.cars = cars.data();
        frame.contacts = &c;
        frame.contactCount = 1;
        sys.Tick(frame);
        return sys;
    };

    const RuleLimits base = DefaultRuleLimits();
    RuleSystem rearEnd = runContact(0, 45.f, 0.f, base);
    const std::vector<PenaltyEvent> ev = rearEnd.DrainEvents();
    Check(HasEvent(ev, 0, PenaltyKind::Time5s),
          "rules: rear-ending a car ahead is a fault", static_cast<float>(HasEvent(ev, 0,
          PenaltyKind::Time5s)), 1.f);
    Check(!HasEvent(ev, 1, PenaltyKind::Warning) && !HasEvent(ev, 1, PenaltyKind::Time5s),
          "rules: being rear-ended is not a fault", 0.f, 0.f);

    RuleSystem sysB = runContact(1, 45.f, 0.f, base);
    const std::vector<PenaltyEvent> evB = sysB.DrainEvents();
    for (const PenaltyEvent& e : evB) {
        Info("contact (rear car = B): seat=%.0f kind=%.0f value=%.1f", e.seat,
             static_cast<double>(e.kind), e.value);
    }
    Check(HasEvent(evB, 1, PenaltyKind::Time5s), "rules: the aggressor is whoever closes in",
          static_cast<float>(HasEvent(evB, 1, PenaltyKind::Time5s)), 1.f);

    // 并排 45° 掠碰：车头不指向接触法线 → 不归责。
    const std::vector<PenaltyEvent> evSide = runContact(0, 45.f, 45.f, base).DrainEvents();
    Check(!HasEvent(evSide, 0, PenaltyKind::Time5s) && !HasEvent(evSide, 0, PenaltyKind::Warning),
          "rules: a 45-degree side scrape is not a rear-end", 0.f, 0.f);

    // 5 km/h 推挤 < contact_min_kmh(25) → 不判。
    const std::vector<PenaltyEvent> evSoft = runContact(0, 5.f, 0.f, base).DrainEvents();
    Check(evSoft.empty(), "rules: 5 km/h contact is below contact_min_kmh", 0.f, 0.f);
    // 判别力：contact_min_kmh 设 5 → 同一输入必须变判。
    RuleLimits touchy = base;
    touchy.contactMinKmh = 5.f;
    const std::vector<PenaltyEvent> evSoft2 = runContact(0, 5.f, 0.f, touchy).DrainEvents();
    Check(!evSoft2.empty(), "rules: contact_min_kmh really drives the gate (5 -> judged)", 0.f, 1.f);

    // 重判：>= contact_drive_through_kmh → DriveThrough（R-13 的入口）。
    const std::vector<PenaltyEvent> evHard = runContact(0, 70.f, 0.f, base).DrainEvents();
    Check(HasEvent(evHard, 0, PenaltyKind::DriveThrough),
          "rules: a 70 km/h impact becomes a drive-through", 0.f, 1.f);
    return g_fail;
}

// ============================================================ R-07 黄旗 ==
int RunRulesYellowSectorTest(IPhysicsWorld& world, const Config& config) {
    (void)config;
    g_fail = 0;
    Fixture fx;
    fx.map = MakeLoopMap();
    fx.Build(world);
    const Track& track = fx.track;
    const float lapLen = track.TotalLength();

    // 在 sector 0 里造一台"失能车"（四轮出界 + 5 m/s），把它变成黄旗。
    auto makeYellow = [&](RuleSystem& sys, float dYellow) {
        std::vector<CarSample> cars(2);
        cars[0] = MakeCar(track, 0, dYellow, dYellow, 9.f, 18.f, 1, 0.f);   // 出界 + 5 m/s
        cars[1] = MakeCar(track, 0, dYellow + 400.f, dYellow + 400.f, 0.f, 0.f, 1,
                          (dYellow + 400.f) / lapLen);
        for (int i = 0; i < 60; ++i) Step(sys, cars);   // 3.0 s
        sys.DrainEvents();
    };

    // 一台车定速跑黄区。`factor` 乘 V_ref(d)。
    auto cruise = [&](float factor, const RuleLimits& limits, bool* yellowOut) {
        RuleSystem sys;
        ConfigureFixture(sys, track, limits, 2);
        const float dY = 0.10f * lapLen;   // sector 0
        makeYellow(sys, dY);
        if (yellowOut != nullptr) *yellowOut = sys.YellowSpeedLimit(1, dY) > 0.f;
        const float vRef = std::sqrt(kALatBase / std::max(std::fabs(track.CurvatureAt(dY)),
                                                         kCurvFloor));
        std::vector<CarSample> cars(2);
        cars[0] = MakeCar(track, 0, dY, dY, 9.f, 18.f, 1, 0.f);
        cars[1] = MakeCar(track, 0, dY, dY, 0.f, factor * vRef * 3.6f, 1, dY / lapLen);
        for (int i = 0; i < 14; ++i) Step(sys, cars);   // 0.7 s > yellow_over_s (0.5)
        const std::vector<PenaltyEvent> ev = sys.DrainEvents();
        return CountEvent(ev, 1, PenaltyKind::LapInvalid);
    };

    const RuleLimits base = DefaultRuleLimits();
    const int slow = cruise(0.70f, base, nullptr);
    const int flat = cruise(1.00f, base, nullptr);
    RuleLimits wide = base;
    wide.yellowSpeedFactor = 1.2f;
    const int flatWide = cruise(1.00f, wide, nullptr);
    Info("yellow: 0.70xVref=%.0f 1.00xVref=%.0f (factor 1.2)=%.0f", slow, flat, flatWide);
    Check(slow == 0, "rules: 0.70 x V_ref under a yellow flag is legal", static_cast<float>(slow),
          0.f);
    Check(flat == 1, "rules: a yellow sector limit is the AI's own pace, not a constant",
          static_cast<float>(flat), 1.f);
    Check(flatWide == 0, "rules: yellow_speed_factor really drives the limit (1.2 -> legal)",
          static_cast<float>(flatWide), 0.f);
    return g_fail;
}

// ============================================================ R-08 蓝旗 ==
int RunRulesBlueFlagTest(IPhysicsWorld& world, const Config& config) {
    (void)config;
    g_fail = 0;
    Fixture fx;
    fx.map = MakeLoopMap();
    fx.Build(world);
    const Track& track = fx.track;
    const float lapLen = track.TotalLength();

    // 被套圈车 B（lap 1）在前，套圈车 A（lap 2）在后面 60 m。
    // ①A 完成超越 → 不判 ②B 加速跑 200 m 没让过 → Time5s
    auto runRule = [&](bool pass, float windowM, float travelA) {
        RuleLimits limits = DefaultRuleLimits();
        limits.bluePassWindowM = windowM;
        RuleSystem sys;
        ConfigureFixture(sys, track, limits, 2);
        float dA = 400.f;
        float dB = dA + 60.f;
        std::vector<CarSample> cars(2);
        for (int i = 0; i < 30; ++i) {
            const float advance = travelA * static_cast<float>(i) / 30.f;
            dA += travelA / 30.f;
            // ① A 追上并越过 B；② B 同速前进，A 永远差 60 m
            dB = pass ? dB + travelA / 60.f : dB + travelA / 30.f;
            cars[0] = MakeCar(track, 0, std::fmod(dB, lapLen), std::fmod(dB, lapLen), 0.f, 200.f, 1,
                              dB / lapLen);
            cars[1] = MakeCar(track, 0, std::fmod(dA, lapLen), std::fmod(dA, lapLen), 0.f, 216.f, 2,
                              dB / lapLen + 1.f);
            Step(sys, cars);
        }
        return CountEvent(sys.DrainEvents(), 0, PenaltyKind::Time5s);
    };

    const int passed = runRule(true, DefaultRuleLimits().bluePassWindowM, 200.f);
    const int ignored = runRule(false, DefaultRuleLimits().bluePassWindowM, 200.f);
    const int ignoredWide = runRule(false, 400.f, 200.f);
    Info("blue: passed=%.0f ignored=%.0f (window 400)=%.0f", passed, ignored, ignoredWide);
    Check(passed == 0, "rules: a blue flag clears when the car is let through",
          static_cast<float>(passed), 0.f);
    Check(ignored == 1, "rules: a blue flag must clear inside the pass window",
          static_cast<float>(ignored), 1.f);
    Check(ignoredWide == 0, "rules: blue_pass_window_m really drives the window (400 -> legal)",
          static_cast<float>(ignoredWide), 0.f);
    return g_fail;
}

// ============================================================== R-09 DRS ==
int RunRulesDrsTest(IPhysicsWorld& world, const Config& config) {
    (void)config;
    g_fail = 0;
    Fixture fx;
    fx.map = MakeLoopMap();
    fx.Build(world);
    const Track& track = fx.track;
    const float lapLen = track.TotalLength();
    // 找一个在 DRS 区里的弧长
    float dDrs = -1.f;
    for (float d = 0.f; d < lapLen; d += 5.f) {
        if (track.InDrsZone(d)) {
            dDrs = d;
            break;
        }
    }
    if (dDrs < 0.f) {
        std::printf("[FAIL] rules: DRS gate needs a drs zone in the fixture\n");
        return 1;
    }

    auto runRule = [&](float gapSeconds, float drsGapS) {
        RuleLimits limits = DefaultRuleLimits();
        limits.drsGapS = drsGapS;
        RuleSystem sys;
        ConfigureFixture(sys, track, limits, 2);
        const float speed = 60.f;                       // m/s，前车同速
        const float gapM = gapSeconds * speed;
        std::vector<CarSample> cars(2);
        cars[0] = MakeCar(track, 0, dDrs, dDrs, 0.f, speed * 3.6f, 1, dDrs / lapLen);
        const float dAhead = std::fmod(dDrs + gapM, lapLen);
        cars[1] = MakeCar(track, 0, dAhead, dAhead, 0.f, speed * 3.6f, 1,
                          cars[0].progress + gapM / lapLen);
        Step(sys, cars);
        return sys.DrsAvailable(0);
    };

    const bool subSecond = runRule(0.8f, 1.f);
    const bool tooFar = runRule(1.5f, 1.f);
    const bool disabled = runRule(5.0f, 0.f);
    Info("drs: 0.8s=%.0f 1.5s=%.0f (drs_gap_s=0, 5s)=%.0f", subSecond, tooFar, disabled);
    Check(subSecond, "rules: DRS needs both the zone and a sub-second gap to the car ahead",
          subSecond ? 1.f : 0.f, 1.f);
    Check(!tooFar, "rules: a 1.5 s gap to the car ahead does not grant DRS", 0.f, 0.f);
    Check(disabled, "rules: drs_gap_s = 0 disables the gap rule (zone only)", disabled ? 1.f : 0.f,
          1.f);
    return g_fail;
}

// ======================================================= R-10 圈速无效 ==
int RunRulesInvalidLapTest(IPhysicsWorld& world, const Config& config) {
    (void)config;
    g_fail = 0;
    Fixture fx;
    fx.map = MakeArcMap(true);
    fx.Build(world);
    RuleSystem sys;
    ConfigureFixture(sys, fx.track, DefaultRuleLimits(), 1);
    Step(sys, std::vector<CarSample>{MakeCar(fx.track, 0, 40.f, 40.f, 0.f, 90.f, 1, 0.f)});

    const RuleSystem::LapOutcome clean = sys.OnLapComplete(0, 1, 100.f);
    Check(clean.valid, "rules: a clean first lap is valid", 0.f, 1.f);
    // 第二圈更快，但先跑一段内侧 20 m 出界（R-02 会把 lapDirty 置位）。
    {
        const float d0 = 40.f;
        std::vector<CarSample> seg{MakeCar(fx.track, 0, d0, d0, 9.f, 60.f, 2, 1.f)};
        for (int i = 0; i < 4; ++i) Step(sys, seg);
        for (int i = 1; i <= 10; ++i) {
            const float d = d0 + 2.f * static_cast<float>(i);
            seg[0] = MakeCar(fx.track, 0, d, d, 9.f, 60.f, 2, 1.f);
            Step(sys, seg);
        }
        seg[0] = MakeCar(fx.track, 0, d0 + 20.f, d0 + 20.f, 0.f, 60.f, 2, 1.f);
        Step(sys, seg);
    }
    Check(sys.Car(0).lapDirty, "rules: the cut really marks the lap dirty", 0.f, 1.f);
    const RuleSystem::LapOutcome fast = sys.OnLapComplete(0, 2, 95.f);
    Info("invalid lap: clean best=%.2f fast valid=%.0f fast best=%.2f", clean.bestLapTime,
         fast.valid ? 1.0 : 0.0, fast.bestLapTime);
    Check(!fast.valid, "rules: an invalid lap cannot become the best lap", 0.f, 0.f);
    Check(std::fabs(clean.bestLapTime - 100.f) < 0.01f,
          "rules: the clean lap is the best one after lap 1", clean.bestLapTime, 100.f);
    Check(std::fabs(fast.bestLapTime - 100.f) < 0.01f,
          "rules: the faster dirty lap did not overwrite best", fast.bestLapTime, 100.f);

    // 判别力：同一圈不脏时 best 必须变成 95（证明 gate 读的是 lapDirty 位）。
    RuleSystem sys3;
    ConfigureFixture(sys3, fx.track, DefaultRuleLimits(), 1);
    Step(sys3, std::vector<CarSample>{MakeCar(fx.track, 0, 40.f, 40.f, 0.f, 90.f, 1, 0.f)});
    sys3.OnLapComplete(0, 1, 100.f);
    const RuleSystem::LapOutcome ok = sys3.OnLapComplete(0, 2, 95.f);
    Check(std::fabs(ok.bestLapTime - 95.f) < 0.01f,
          "rules: a clean faster lap does become the best (dirty bit is the gate)", ok.bestLapTime,
          95.f);
    return g_fail;
}

// ======================================================= R-11 删除最佳圈 ==
int RunRulesBestLapDeletedTest(IPhysicsWorld& world, const Config& config) {
    (void)config;
    g_fail = 0;
    Fixture fx;
    fx.map = MakeArcMap(true);
    fx.Build(world);
    RuleSystem sys;
    ConfigureFixture(sys, fx.track, DefaultRuleLimits(), 1);
    Step(sys, std::vector<CarSample>{MakeCar(fx.track, 0, 40.f, 40.f, 0.f, 90.f, 1, 0.f)});
    sys.OnLapComplete(0, 1, 98.f);
    sys.OnLapComplete(0, 2, 95.f);
    // 第三圈 1:36 但无效
    {
        const float d0 = 40.f;
        std::vector<CarSample> seg{MakeCar(fx.track, 0, d0, d0, 9.f, 60.f, 1, 0.f)};
        Step(sys, seg);
        Step(sys, seg);
        Step(sys, seg);
        for (int i = 1; i <= 10; ++i) {
            const float d = d0 + 2.f * static_cast<float>(i);
            seg[0] = MakeCar(fx.track, 0, d, d, 9.f, 60.f, 1, 0.f);
            Step(sys, seg);
        }
        seg[0] = MakeCar(fx.track, 0, d0 + 20.f, d0 + 20.f, 0.f, 60.f, 1, 0.f);
        Step(sys, seg);
    }
    const RuleSystem::LapOutcome third = sys.OnLapComplete(0, 3, 96.f);
    Check(!third.valid, "rules: the 1:36 lap is recorded as invalid", 0.f, 0.f);
    Check(std::fabs(third.bestLapTime - 95.f) < 0.01f, "rules: best is still 1:35", third.bestLapTime,
          95.f);
    Check(sys.DeleteBestLap(0), "rules: the best lap can be deleted after the fact", 0.f, 1.f);
    Check(std::fabs(sys.Car(0).bestLapTime - 98.f) < 0.01f,
          "rules: deleting the best lap falls back to the next valid one", sys.Car(0).bestLapTime,
          98.f);
    Check(sys.DeleteBestLap(0), "rules: the fallback lap can be deleted too", 0.f, 1.f);
    Check(std::fabs(sys.Car(0).bestLapTime) < 0.01f,
          "rules: with no valid lap left the best falls to zero", sys.Car(0).bestLapTime, 0.f);
    return g_fail;
}

// ========================================================= R-12 罚时一次 ==
int RunRulesPenaltyOnceTest(IPhysicsWorld& world, const Config& config) {
    (void)config;
    g_fail = 0;
    Fixture fx;
    fx.map = MakeLoopMap();
    fx.Build(world);
    const Track& track = fx.track;
    const int pitId = 1;
    float zoneStart = 0.f;
    for (const ZoneRange& z : track.CorridorAt(pitId).zones) {
        if (z.kind == ZoneKind::PitSpeed) zoneStart = z.start;
    }
    const float mainD = track.ProjectDistance(0, track.PositionAt(pitId, zoneStart + 40.f));

    RuleSystem sys;
    ConfigureFixture(sys, track, DefaultRuleLimits(), 1);
    std::vector<CarSample> cars{
        MakeCar(track, pitId, mainD, zoneStart + 40.f, 0.f, 90.f, 1, 0.f)};
    Step(sys, cars);
    const float first = sys.ApplyFinishPenalties(0);
    const float second = sys.ApplyFinishPenalties(0);
    Info("penalty once: first=%.1f s second=%.1f s (penaltyMs=%.0f)", first, second,
         sys.Car(0).penaltyMs);
    Check(std::fabs(first - 5.f) < 0.01f, "rules: time penalties are applied once, at the finish",
          first, 5.f);
    Check(std::fabs(second) < 0.01f, "rules: a second finish application adds nothing", second,
          0.f);
    // 重开一局：RulesReset 之后上一局的罚时必须清零，否则第二局会变成 +10 s。
    sys.Reset();
    Check(std::fabs(sys.Car(0).penaltyMs) < 0.01f,
          "rules: RulesReset clears the accumulated penalty (no leak into the next race)",
          sys.Car(0).penaltyMs, 0.f);
    Check(std::fabs(sys.ApplyFinishPenalties(0)) < 0.01f,
          "rules: after a reset the finish adds zero", 0.f, 0.f);
    return g_fail;
}

// ====================================================== R-13 通过维修区 ==
int RunRulesDriveThroughTest(IPhysicsWorld& world, const Config& config) {
    (void)config;
    g_fail = 0;
    Fixture fx;
    fx.map = MakeLoopMap();
    fx.Build(world);
    const Track& track = fx.track;
    const int pitId = 1;
    const float pitLen = track.CorridorAt(pitId).length;
    float zoneStart = 0.f, zoneEnd = 0.f;
    for (const ZoneRange& z : track.CorridorAt(pitId).zones) {
        if (z.kind == ZoneKind::PitSpeed) {
            zoneStart = z.start;
            zoneEnd = z.end;
        }
    }

    // 先造一次 drive-through（撞车 70 km/h），再验服务/未服务。
    auto issue = [&](RuleSystem& sys) {
        ConfigureFixture(sys, track, DefaultRuleLimits(), 2);
        ContactSample c;
        c.seatA = 0;
        c.seatB = 1;
        c.normal = Vec3{0.f, 0.f, 1.f};
        c.impactSpeed = 70.f / 3.6f;
        c.velA = Vec3{0.f, 0.f, 70.f / 3.6f};
        c.fwdA = Vec3{0.f, 0.f, 1.f};
        c.fwdB = Vec3{0.f, 0.f, 1.f};
        c.progressA = 0.40f;
        c.progressB = 0.42f;
        Frame frame;
        frame.dt = 0.05f;
        frame.racing = true;
        frame.carCount = 2;
        std::vector<CarSample> cars(2, MakeCar(track, 0, 40.f, 40.f, 0.f, 50.f, 1, 0.f));
        frame.cars = cars.data();
        frame.contacts = &c;
        frame.contactCount = 1;
        sys.Tick(frame);
        sys.DrainEvents();
    };

    // ① 从入口开到出口，全程 > 5 m/s → Served
    RuleSystem served;
    issue(served);
    Check(served.Car(0).drive == DriveState::Pending, "rules: a 70 km/h contact queues a drive-through",
          static_cast<float>(served.Car(0).drive), static_cast<float>(DriveState::Pending));
    {
        std::vector<CarSample> cars(2);
        for (float d = zoneStart + 5.f; d <= zoneEnd - 2.f; d += 5.f) {
            const float mainD = track.ProjectDistance(0, track.PositionAt(pitId, d));
            cars[0] = MakeCar(track, pitId, mainD, d, 0.f, 60.f, 1, 0.f);
            cars[1] = MakeCar(track, 0, 0.f, 0.f, 0.f, 0.f, 1, 0.5f);
            Step(served, cars);
        }
        // 出口线那一步：只有跨过去才算服务（§R-13 ①）
        const float exitD = zoneEnd + 2.f;
        cars[0] = MakeCar(track, pitId, track.ProjectDistance(0, track.PositionAt(pitId, exitD)),
                          exitD, 0.f, 60.f, 1, 0.f);
        Step(served, cars);
    }
    Check(served.Car(0).drive == DriveState::Served,
          "rules: a drive-through is served between the pit lines",
          static_cast<float>(served.Car(0).drive), static_cast<float>(DriveState::Served));

    // ② 中途停车 3 s → 回到 Pending（未服务）
    RuleSystem stopped;
    issue(stopped);
    {
        std::vector<CarSample> cars(2);
        const float mid = 0.5f * (zoneStart + zoneEnd);
        const float midMain = track.ProjectDistance(0, track.PositionAt(pitId, mid));
        cars[0] = MakeCar(track, pitId, midMain, mid, 0.f, 0.f, 1, 0.f);
        cars[1] = MakeCar(track, 0, 0.f, 0.f, 0.f, 0.f, 1, 0.5f);
        for (int i = 0; i < 60; ++i) Step(stopped, cars);   // 3 s 停着
        cars[0] = MakeCar(track, pitId, track.ProjectDistance(0, track.PositionAt(pitId, zoneEnd + 2.f)),
                          zoneEnd + 2.f, 0.f, 60.f, 1, 0.f);
        Step(stopped, cars);
    }
    Check(stopped.Car(0).drive == DriveState::Pending,
          "rules: stopping in the pit lane does not serve a drive-through",
          static_cast<float>(stopped.Car(0).drive), static_cast<float>(DriveState::Pending));

    // ③ 3 圈不进 pit → Expired + 20000 ms
    RuleSystem expired;
    issue(expired);
    for (int lap = 1; lap <= 3; ++lap) expired.OnLapComplete(0, lap, 90.f);
    Check(expired.Car(0).drive == DriveState::Expired,
          "rules: an unserved drive-through expires after drive_through_laps",
          static_cast<float>(expired.Car(0).drive), static_cast<float>(DriveState::Expired));
    const float finish = expired.ApplyFinishPenalties(0);
    Info("drive-through: expired finish penalty = %.1f s", finish);
    Check(std::fabs(finish - 20.f) < 0.01f, "rules: an expired drive-through becomes +20 s", finish,
          20.f);

    // 判别力：drive_through_laps = 1 时第 1 圈末就必须过期。
    RuleLimits tight = DefaultRuleLimits();
    tight.driveThroughLaps = 1.f;
    RuleSystem quick;
    ConfigureFixture(quick, track, tight, 2);
    {
        ContactSample c;
        c.seatA = 0;
        c.seatB = 1;
        c.normal = Vec3{0.f, 0.f, 1.f};
        c.impactSpeed = 70.f / 3.6f;
        c.velA = Vec3{0.f, 0.f, 70.f / 3.6f};
        c.fwdA = Vec3{0.f, 0.f, 1.f};
        c.fwdB = Vec3{0.f, 0.f, 1.f};
        c.progressA = 0.40f;
        c.progressB = 0.42f;
        Frame frame;
        frame.dt = 0.05f;
        frame.racing = true;
        frame.carCount = 2;
        std::vector<CarSample> cars(2, MakeCar(track, 0, 40.f, 40.f, 0.f, 50.f, 1, 0.f));
        frame.cars = cars.data();
        frame.contacts = &c;
        frame.contactCount = 1;
        quick.Tick(frame);
    }
    quick.OnLapComplete(0, 1, 90.f);
    Check(quick.Car(0).drive == DriveState::Expired,
          "rules: drive_through_laps really drives the deadline (1 -> expired on lap 1)",
          static_cast<float>(quick.Car(0).drive), static_cast<float>(DriveState::Expired));
    (void)pitLen;
    return g_fail;
}

// ========================================================= R-14 取消资格 ==
int RunRulesDisqualifyTest(IPhysicsWorld& world, const Config& config) {
    (void)config;
    g_fail = 0;
    Fixture fx;
    fx.map = MakeLoopMap();
    fx.Build(world);
    const Track& track = fx.track;
    const int pitId = 1;
    float zoneStart = 0.f;
    for (const ZoneRange& z : track.CorridorAt(pitId).zones) {
        if (z.kind == ZoneKind::PitSpeed) zoneStart = z.start;
    }
    const float mainD = track.ProjectDistance(0, track.PositionAt(pitId, zoneStart + 40.f));

    auto pitRun = [&](float kmh, const RuleLimits& limits) {
        RuleSystem sys;
        ConfigureFixture(sys, track, limits, 1);
        std::vector<CarSample> cars{
            MakeCar(track, pitId, mainD, zoneStart + 40.f, 0.f, kmh, 1, 0.f)};
        Step(sys, cars);
        sys.DrainEvents();
        return sys.Car(0).disqualified;
    };

    const RuleLimits base = DefaultRuleLimits();
    const bool dsq = pitRun(170.f, base);          // > 2 x 80
    const bool fastLegal = pitRun(150.f, base);    // 150 < 160 → 不是 DSQ 档
    RuleLimits lenient = base;
    lenient.pitSpeedDsqFactor = 3.f;
    const bool dsqLenient = pitRun(170.f, lenient);
    Info("dsq: 170=%.0f 150=%.0f (factor 3.0, 170)=%.0f", dsq, fastLegal, dsqLenient);
    Check(dsq, "rules: disqualification has one deterministic trigger (pit speed > 2x limit)", 0.f,
          1.f);
    Check(!fastLegal, "rules: 150 km/h is over the limit but below the DSQ factor", 0.f, 0.f);
    Check(!dsqLenient, "rules: pit_speed_dsq_factor really drives the DSQ threshold (3.0)", 0.f,
          0.f);

    // ② 累计 3 次未服务 drive-through → DSQ；③ 只有 1 次 → 不 DSQ
    //    （这里数的是 R-14 的计数，不是 R-06 的去抖，所以把 contact_cooldown_s
    //     关掉：否则同一对车 2 s 内只判一次，凑不出 3 次。）
    RuleLimits repeated = base;
    repeated.contactCooldownS = 0.f;
    auto unserved = [&](int times) {
        RuleSystem sys;
        ConfigureFixture(sys, track, repeated, 2);
        for (int t = 0; t < times; ++t) {
            ContactSample c;
            c.seatA = 0;
            c.seatB = (t % 2 == 0) ? 1 : 0;
            c.seatB = 1;
            c.normal = Vec3{0.f, 0.f, 1.f};
            c.impactSpeed = 70.f / 3.6f;
            c.velA = Vec3{0.f, 0.f, 70.f / 3.6f};
            c.fwdA = Vec3{0.f, 0.f, 1.f};
            c.fwdB = Vec3{0.f, 0.f, 1.f};
            c.progressA = 0.40f;
            c.progressB = 0.42f;
            Frame frame;
            frame.dt = 0.05f;
            frame.racing = true;
            frame.carCount = 2;
            std::vector<CarSample> cars(2, MakeCar(track, 0, 40.f, 40.f, 0.f, 50.f, 1, 0.f));
            frame.cars = cars.data();
            frame.contacts = &c;
            frame.contactCount = 1;
            sys.Tick(frame);
            sys.DrainEvents();
            // 让这次 drive-through 过期（3 圈不进 pit）
            for (int lap = 1; lap <= 3; ++lap) sys.OnLapComplete(0, lap, 90.f);
            sys.DrainEvents();
        }
        return sys.Car(0).disqualified;
    };
    Check(unserved(3), "rules: three unserved drive-throughs disqualify", 0.f, 1.f);
    Check(!unserved(1), "rules: one unserved drive-through does not disqualify", 0.f, 0.f);
    return g_fail;
}

// ================================================== 横向查询与剖面一致性 ==
int RunRulesLateralAgreementTest(IPhysicsWorld& world, const Config& config) {
    g_fail = 0;
    const std::string mapName = config.GetString("race", "map", "test_circuit");
    Fixture fx;
    fx.map = LoadMapData(DataPath("assets/maps"), mapName);
    if (!fx.map.ok) {
        std::printf("[FAIL] rules: lateral: map '%s' failed to load\n", mapName.c_str());
        return 1;
    }
    fx.Build(world);
    const Track& track = fx.track;

    float worst = 0.f;
    float worstShift = 0.f;
    int samples = 0;
    for (int c = 0; c < track.CorridorCount(); ++c) {
        const float length = track.CorridorAt(c).length;
        for (float d = 0.f; d < length; d += 5.f) {
            const CrossProfile cp = track.BandsAt(c, d);
            if (!cp.valid) continue;
            const TrackFrame frame = FrameAt(track, c, d);
            for (int k = 0; k < kBandBoundaryCount; ++k) {
                const Vec3 p = frame.center + frame.right * cp.lateral[k];
                const float back = LateralAt(track, c, d, p);
                worst = std::max(worst, std::fabs(back - cp.lateral[k]));
                // 判别力：横向挪 0.5 m，查询必须跟着变 0.5 m（不是返回剖面值）
                const Vec3 q = frame.center + frame.right * (cp.lateral[k] + 0.5f);
                const float shifted = LateralAt(track, c, d, q);
                worstShift = std::max(worstShift,
                                      std::fabs((shifted - back) - 0.5f));
                ++samples;
            }
        }
    }
    Info("lateral: %.0f samples, max error %.6f m, max shift error %.6f m",
         static_cast<double>(samples), worst, worstShift);
    Check(samples > 1000, "rules: the lateral query agrees with BandsAt at every sample",
          static_cast<float>(samples), 1000.f);
    Check(worst < 1e-3f, "rules: LateralAt reproduces every band boundary", worst, 0.f);
    Check(worstShift < 1e-3f, "rules: LateralAt tracks a 0.5 m shift (it is really computing)",
          worstShift, 0.f);
    return g_fail;
}

// ========================================================= limits.csv 数据 ==
int RunRulesLimitsDataTest(IPhysicsWorld& world, const Config& config) {
    (void)world;
    g_fail = 0;
    // 1) 默认表就是 25 个 key，顺序与 blob 一致
    const LimitSpec* specs = LimitSpecs();
    Check(kLimitKeyCount == 25, "rules: limits.csv has 25 keys",
          static_cast<float>(kLimitKeyCount), 25.f);
    Check(static_cast<float>(sizeof(RuleLimits)) == 100.f, "rules: RuleLimits is 25 packed floats",
          static_cast<float>(sizeof(RuleLimits)), 100.f);

    // 2) 解析：合法行覆盖默认值
    const char* good = "# comment\npit_speed_kmh,90,km/h,pit\ncut_gain_min_m,3.5,m,\n";
    const auto parsed = ParseLimitsCsv(good);
    Check(parsed.has_value(), "rules: a well-formed limits.csv parses", parsed ? 1.f : 0.f, 1.f);
    if (parsed) {
        Check(std::fabs(parsed->pitSpeedKmh - 90.f) < 0.01f, "rules: overrides are applied",
              parsed->pitSpeedKmh, 90.f);
        Check(std::fabs(parsed->cutGainMinM - 3.5f) < 0.01f, "rules: a trailing empty note is legal",
              parsed->cutGainMinM, 3.5f);
        Check(std::fabs(parsed->pitSpeedMajorKmh - DefaultRuleLimits().pitSpeedMajorKmh) < 0.01f,
              "rules: keys that are absent keep the default", parsed->pitSpeedMajorKmh,
              DefaultRuleLimits().pitSpeedMajorKmh);
    }

    // 3) 边界检查：未知 key / 重复 key / 单位不符 / 越界 / 列数不足 / 非数字
    //    —— 一条都不许静默丢弃（map_csv.cpp:517-532 的反面）。
    auto rejects = [](const char* text) { return !ParseLimitsCsv(text).has_value(); };
    Check(rejects("ppsit_speed_kmh,90,km/h,typo"), "rules: an unknown key is a hard error", 0.f,
          1.f);
    Check(rejects("pit_speed_kmh,90,km/h,a\npit_speed_kmh,95,km/h,b"),
          "rules: a duplicate key is a hard error", 0.f, 1.f);
    Check(rejects("pit_speed_kmh,90,s,wrong unit"), "rules: a wrong unit is a hard error", 0.f,
          1.f);
    Check(rejects("pit_speed_kmh,999,km/h,out of range"), "rules: an out-of-range value is a hard error",
          0.f, 1.f);
    Check(rejects("pit_speed_kmh,90"), "rules: a row with fewer than 3 columns is a hard error", 0.f,
          1.f);
    Check(rejects("pit_speed_kmh,fast,km/h,not a number"), "rules: a non-numeric value is a hard error",
          0.f, 1.f);
    Check(rejects("cut_gain_min_m,nan,m,nan"), "rules: NaN is rejected", 0.f, 1.f);

    // 4) 版本兼容：v5（无 blob）→ 默认值；v6（blob）→ 往返一致
    const auto v5 = DecodeLimitsBlobCompat({});
    Check(v5.has_value() && !v5->fromBlob, "rules: a v5 map without a limits blob still loads",
          v5 ? (v5->fromBlob ? 1.f : 0.f) : -1.f, 0.f);
    RuleLimits custom = DefaultRuleLimits();
    custom.pitSpeedKmh = 65.f;
    custom.yellowSpeedFactor = 0.6f;
    const std::string blob = EncodeLimitsBlob(custom);
    Check(blob.size() == 100, "rules: the limits blob is 100 B", static_cast<float>(blob.size()),
          100.f);
    const auto back = DecodeLimitsBlobCompat(std::span<const std::byte>(
        reinterpret_cast<const std::byte*>(blob.data()), blob.size()));
    Check(back.has_value() && back->fromBlob, "rules: a v6 limits blob decodes",
          back ? 1.f : 0.f, 1.f);
    if (back) {
        Check(std::fabs(back->limits.pitSpeedKmh - 65.f) < 0.01f,
              "rules: the v6 blob round-trips every key", back->limits.pitSpeedKmh, 65.f);
        Check(std::fabs(back->limits.yellowSpeedFactor - 0.6f) < 0.01f,
              "rules: the v6 blob keeps non-default values", back->limits.yellowSpeedFactor, 0.6f);
    }
    // 判别力：截断/超长的 blob 必须报错（不许当成默认值静默通过）
    std::string shortBlob = blob.substr(0, 96);
    Check(!DecodeLimitsBlobCompat(std::span<const std::byte>(
              reinterpret_cast<const std::byte*>(shortBlob.data()), shortBlob.size()))
               .has_value(),
          "rules: a truncated limits blob is an error, not a silent default", 0.f, 1.f);

    // 5) 作者源：每张图的 limits.csv 必须能解析（有就必须合法）
    const std::vector<std::string> maps = ListMaps(DataPath("assets/maps"));
    int authorFiles = 0;
    for (const std::string& name : maps) {
        const LimitsLoad load = LoadLimitsForMap(DataPath("assets/maps"), name);
        if (load.fromAuthorSource) {
            ++authorFiles;
            std::printf("[info] rules: limits for '%s' from %s\n", name.c_str(),
                        load.origin.c_str());
        }
        if (!load.error.empty()) {
            std::printf("[FAIL] rules: limits for '%s': %s\n", name.c_str(), load.error.c_str());
            ++g_fail;
        }
    }
    Check(authorFiles == static_cast<int>(maps.size()),
          "rules: every map ships a limits.csv", static_cast<float>(authorFiles),
          static_cast<float>(maps.size()));
    (void)config;
    return g_fail;
}

}  // namespace apex::rules
