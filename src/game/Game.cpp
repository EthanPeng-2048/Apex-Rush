#include "game/Game.h"

#include "game/AssistLevels.h"
#include "game/PlayerControls.h"

#include <algorithm>
#include <vector>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <thread>
#include <cstring>

import rush.engine.core;
import rush.engine.job;
import rush.engine.physics;
import rush.engine.render;
import rush.engine.input;
import rush.engine.hud;
import rush.engine.lapsim;

namespace apex {

// 比赛 HUD 的绘制归引擎（rush.engine.hud）：这里只装配数据，不画。
namespace hud = rush::engine::hud;

namespace {

using BenchClock = std::chrono::steady_clock;

double BenchSec(BenchClock::time_point a, BenchClock::time_point b) {
    return std::chrono::duration<double>(b - a).count();
}

// "test_circuit" -> "TEST CIRCUIT" (raylib's font has no lowercase issues,
// but the menu looks better uppercase).
std::string MapDisplayName(const std::string& id) {
    std::string out;
    for (char c : id) {
        if (c == '_' || c == '-') {
            out.push_back(' ');
        } else {
            out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
        }
    }
    return out;
}

// 辅助档的解析/默认值/显示名统一在 AssistLevels.h（唯一真源）。

// Aero force rules live in the engine's AeroKit now (part health → area,
// DRS / X-Z wing mode / pitch balance). The game only applies damage via
// Vehicle::ProcessContacts.

void SaveAssistLevel(Config& config, const char* key, AssistLevel level) {
    config.SetString("assists", key,
                     level == AssistLevel::Full ? "full"
                     : level == AssistLevel::Sport ? "sport"
                                                   : "off");
}

// Video / physics presets cycled by the settings rows.
struct ResPreset {
    int width, height;
};
const ResPreset kResPresets[] = {{1280, 720}, {1600, 900}, {1920, 1080}, {2560, 1440}};
constexpr int kResPresetCount = 4;
const int kFpsPresets[] = {0, 30, 60, 120, 144};       // 0 = uncapped
constexpr int kFpsPresetCount = 5;
const int kPhysicsPresets[] = {120, 240, 480};
constexpr int kPhysicsPresetCount = 3;

// Cycle a preset index by menu direction (select = next).
int CyclePreset(int index, int count, int dir) {
    return (index + (dir != 0 ? (dir > 0 ? 1 : -1) : 1) + count) % count;
}

std::string Pad(const std::string& s, size_t width) {
    return s.size() >= width ? s.substr(0, width) : s + std::string(width - s.size(), ' ');
}

// This machine's car inside a published snapshot. The sim worker fills
// RaceSnapshot::localIndex because racers_[0] is not necessarily ours.
const Game::CarPose& SnapshotLocalCar(const Game::RaceSnapshot& snap) {
    const std::size_t index = static_cast<std::size_t>(std::max(0, snap.localIndex));
    return snap.cars[index < snap.cars.size() ? index : 0];
}

}  // namespace

// Game-side input registration: declare the events the game consumes, their
// gesture kinds and default key bindings. Called from Game::Init before any
// phase runs; the input thread recognizes these and publishes to InputBus.
void RegisterGameInput(InputSystem& input) {
    InputRegistry& reg = input.Registry();
    const DeviceKey kb = {DeviceKind::Keyboard, 0, 0};
    auto key = [&](KeyCode k) {
        DeviceKey d = kb;
        d.code = static_cast<uint16_t>(k);
        return d;
    };

    // Race continuous axes (Hold): keyboard OR-analog. The axis bindings let
    // scripted tests (NullInputSource.scripted.axes) inject analog throttle /
    // brake / steer; the keyboard keys bind the same names for real play.
    reg.Register({.name = "throttle", .gesture = Gesture::Hold,
                  .keys = {{.key = key(KeyCode::W)}, {.key = key(KeyCode::Up)},
                           {.axisIndex = 0, .axisScale = 1.f}},
                  .context = "race"});
    reg.Register({.name = "brake", .gesture = Gesture::Hold,
                  .keys = {{.key = key(KeyCode::S)}, {.key = key(KeyCode::Down)},
                           {.axisIndex = 1, .axisScale = 1.f}},
                  .context = "race"});
    reg.Register({.name = "steer", .gesture = Gesture::Hold,
                  .keys = {{.key = key(KeyCode::A), .axisScale = -1.f},
                           {.key = key(KeyCode::D), .axisScale = 1.f},
                           {.key = key(KeyCode::Left), .axisScale = -1.f},
                           {.key = key(KeyCode::Right), .axisScale = 1.f},
                           {.axisIndex = 2, .axisScale = 1.f}},
                  .context = "race"});
    reg.Register({.name = "handbrake", .gesture = Gesture::Hold,
                  .keys = {{.key = key(KeyCode::Space)}}, .context = "race"});
    reg.Register({.name = "reverse", .gesture = Gesture::Hold,
                  .keys = {{.key = key(KeyCode::R)}}, .context = "race"});
    reg.Register({.name = "overtake", .gesture = Gesture::Hold,
                  .keys = {{.key = key(KeyCode::LShift)}, {.key = key(KeyCode::RShift)}},
                  .context = "race"});
    reg.Register({.name = "lookback", .gesture = Gesture::Hold,
                  .keys = {{.key = key(KeyCode::B)}}, .context = "race"});

    // Race discrete actions (Click): DRS / wing / camera / pause / restart.
    reg.Register({.name = "drs", .gesture = Gesture::Click,
                  .keys = {{.key = key(KeyCode::F)}}, .context = "race"});
    reg.Register({.name = "wing", .gesture = Gesture::Click,
                  .keys = {{.key = key(KeyCode::V)}}, .context = "race"});
    reg.Register({.name = "camera", .gesture = Gesture::Click,
                  .keys = {{.key = key(KeyCode::C)}}, .context = "race"});
    reg.Register({.name = "pause", .gesture = Gesture::Click,
                  .keys = {{.key = key(KeyCode::Escape)}, {.key = key(KeyCode::P)}}});
    reg.Register({.name = "restart", .gesture = Gesture::Click,
                  .keys = {{.key = key(KeyCode::Enter)}}});

    // Menu navigation (Click, context-gated to menu phases).
    reg.Register({.name = "menu.up", .gesture = Gesture::Click,
                  .keys = {{.key = key(KeyCode::Up)}, {.key = key(KeyCode::W)}},
                  .context = "menu"});
    reg.Register({.name = "menu.down", .gesture = Gesture::Click,
                  .keys = {{.key = key(KeyCode::Down)}, {.key = key(KeyCode::S)}},
                  .context = "menu"});
    reg.Register({.name = "menu.left", .gesture = Gesture::Click,
                  .keys = {{.key = key(KeyCode::Left)}, {.key = key(KeyCode::A)}},
                  .context = "menu"});
    reg.Register({.name = "menu.right", .gesture = Gesture::Click,
                  .keys = {{.key = key(KeyCode::Right)}, {.key = key(KeyCode::D)}},
                  .context = "menu"});
    reg.Register({.name = "menu.select", .gesture = Gesture::Click,
                  .keys = {{.key = key(KeyCode::Enter)}, {.key = key(KeyCode::Space)}},
                  .context = "menu"});
    reg.Register({.name = "menu.back", .gesture = Gesture::Click,
                  .keys = {{.key = key(KeyCode::Escape)}}, .context = "menu"});
}

Game::Game(IRenderer& renderer, InputSystem& input, Config& config, IAudio* audio)
    : renderer_(renderer), input_(input), config_(config), audio_(audio) {}

bool Game::Init() {
    // Register the game's input events: modules that need input declare
    // their (event name, gesture, keys) here — the input thread recognizes
    // them and publishes to InputBus; the game only Drain()s.
    RegisterGameInput(input_);
    // User rebinds from config.rushconf [input] (<name>.keys = "a,d"). A bad
    // value is non-fatal: keep the registered defaults.
    if (auto r = input_.Registry().ApplyOverrides(config_, "input"); !r) {
        std::fprintf(stderr, "[input] rebind skipped: %s\n", r.error().message.c_str());
    }
    const bool settings = config_.GetBool("race", "settings_qa", false);
    if (!settings && config_.GetBool("race", "autostart", false)) {
        StartRace();
    } else {
        LoadSettings();
        phase_ = settings ? RacePhase::Settings : RacePhase::Menu;
    }
    return true;
}

void Game::LoadSettings() {
    mapList_ = ListMaps(DataPath("assets/maps"));
    if (mapList_.empty()) mapList_.push_back("test_circuit");
    // Default to the regression circuit when present: ListMaps is sorted, so a
    // new asset (e.g. shanghai) would otherwise become mapList_.front() and
    // silently retarget --drive-test / headless suites that leave race.map unset.
    std::string defaultMap = "test_circuit";
    if (std::find(mapList_.begin(), mapList_.end(), defaultMap) == mapList_.end()) {
        defaultMap = mapList_.front();
    }
    mapName_ = config_.GetString("race", "map", defaultMap);
    if (std::find(mapList_.begin(), mapList_.end(), mapName_) == mapList_.end()) {
        mapName_ = defaultMap;
    }
    cameraMode_ = std::clamp(config_.GetInt("video","camera",0),0,5);
    totalLaps_ = std::clamp(config_.GetInt("race", "laps", 3), 1, 20);

    // Video: window mode / size / fps cap / quality shadows.
    video_.borderlessFullscreen = config_.GetString("video", "mode", "windowed") == "borderless";
    video_.width = std::clamp(config_.GetInt("video", "width", 1280), 640, 7680);
    video_.height = std::clamp(config_.GetInt("video", "height", 720), 360, 4320);
    video_.fpsLimit = std::max(0, config_.GetInt("video", "fps_limit", 0));
    video_.shadows = config_.GetString("video", "quality", "high") != "low";
    renderer_.ApplyVideo(video_);

    // Physics tick rate (fixed step).
    const int hz = std::clamp(config_.GetInt("physics", "hz", 240), 60, 1000);
    fixedDt_ = 1.f / static_cast<float>(hz);

    // Audio volume / backend.
    if (audio_) {
        audio_->SetMasterVolume(std::clamp(config_.GetInt("audio", "volume", 80), 0, 100) / 100.f);
        audio_->SetBackend(config_.GetString("audio", "backend", "auto").c_str());
        // ERS 啸叫的规则差异（2025 120 kW / 2026 350 kW）在数据里是两套前缀，
        // 这里只挑前缀（docs/audio.md §4.1）。
        audio_->SetSeason(config_.GetBool("season", "active_aero", false) ? "2026" : "2025");
    }

    // Season feature gates: classic (DRS) vs 2026 (active aero + override).
    // Defaults = classic 2025 preset (DRS on, the 2026 systems off). ERS is a
    // power-unit feature: it follows the overtake gate unless [season] ers
    // says otherwise, so a server can run a hybrid without the shift boost.
    seasonDrs_ = config_.GetBool("season", "drs", true);
    seasonAero_ = config_.GetBool("season", "active_aero", false);
    seasonOverride_ = config_.GetBool("season", "overtake", false);
    seasonErs_ = config_.GetBool("season", "ers", seasonOverride_);
}

// Fill a fresh racer list from a config snapshot. Static so the async build
// thread can run it against staging world/track objects without reading any
// Game members.
void Game::SpawnRacersInto(std::vector<Racer>& out, const Track& track, IPhysicsWorld& world,
                           const RaceBuildConfig& cfg) {
    // Large grids (up to 120) so the async bench can stress the sim; the
    // settings CARS row cycles the same range.
    const int carCount = std::clamp(cfg.carCount, 1, 120);
    const int rosterCount = cfg.roster.count;
    // RC1 (system-rc1.md §6.1): every seat is an isomorphic dynamic body on
    // every machine — including the client. `lanClient` no longer shrinks the
    // grid; localSeat only marks which racer is the player's.
    const int spawnCount = rosterCount > 0 ? rosterCount : carCount;
    // 车的物理参数只取决于赛季，与座位无关：**读一次 CSV、打一组日志**。
    // 之前这句在循环里，120 台车就是 120 次文件读 + 120 组日志。
    const VehicleParams seasonParams =
        VehicleParamsForSeason(cfg.seasonAero ? "2026" : "2025", VehicleParams{});
    out.resize(static_cast<size_t>(spawnCount));
    for (int i = 0; i < spawnCount; ++i) {
        Racer& racer = out[static_cast<size_t>(i)];
        const net::RosterEntry* seatEntry = nullptr;
        if (i < rosterCount) {
            // Roster is seat-ordered after FreezeRoster; index == seat slot.
            seatEntry = &cfg.roster.entries[static_cast<size_t>(i)];
        }
        racer.seat = seatEntry ? static_cast<int>(seatEntry->seat) : i;
        if (seatEntry) {
            racer.name = seatEntry->name;
            racer.playerId = seatEntry->playerId;
        } else {
            racer.name = (i == 0) ? "YOU" : ("AI " + std::to_string(i));
            racer.playerId = (i == 0) ? cfg.localPlayerId : kInvalidPlayerId;
        }
        racer.isPlayer = (racer.seat == cfg.localSeat);

        VehicleParams params = seasonParams;
        // Every LAN peer must simulate each human seat with the same controls.
        if (racer.isPlayer || seatEntry) {
            if (seatEntry || !cfg.autopilot) TunePlayerControls(params.controls, cfg.fixedDt);
            params.assists.absLevel = cfg.absLevel;
            params.assists.tcLevel = cfg.tcLevel;
            params.assists.escLevel = cfg.escLevel;
            params.controls.steerLevel = cfg.steerLevel;
        } else {
            // AI cars run a fixed assist set so player difficulty settings
            // never change their behavior. Without the counter-steer / yaw
            // aids the AI spins at the assists-off difficulty.
            params.assists.absLevel = AssistLevel::Sport;
            params.assists.tcLevel = AssistLevel::Sport;
            params.assists.escLevel = AssistLevel::Full;
            params.controls.steerLevel = AssistLevel::Full;
        }
        params.damageEnabled = cfg.damage;
        // Fitted features are a build property of the car (see
        // VehicleCapability): the vehicle gates activation itself, so a stale
        // input can never leak a system that is not on the car.
        params.capabilities = 0u;
        if (cfg.seasonDrs) params.capabilities |= VehicleCapability::Drs;
        if (cfg.seasonAero) params.capabilities |= VehicleCapability::ActiveAero;
        if (cfg.seasonOverride) params.capabilities |= VehicleCapability::Overtake;
        if (cfg.seasonErs) params.capabilities |= VehicleCapability::Ers;

        racer.vehicle.Spawn(world, apex::GridPose(track, racer), params, &racer);
        racer.ResetTiming(track);
    }
}

Transform GridPose(const Track& track, const Racer& racer) {
    Transform pose;
    pose.position = track.StartPosition(racer.seat);
    pose.rotation = track.StartRotation();
    return pose;
}

Transform Game::GridPose(const Racer& racer) const { return apex::GridPose(track_, racer); }

Racer& Game::LocalRacer() {
    for (Racer& racer : racers_) {
        if (racer.seat == LocalSeat()) return racer;
    }
    return racers_.front();
}

const Racer& Game::LocalRacer() const {
    for (const Racer& racer : racers_) {
        if (racer.seat == LocalSeat()) return racer;
    }
    return racers_.front();
}

Racer* Game::RacerBySlot(std::uint8_t seat) {
    for (Racer& racer : racers_) {
        if (racer.seat == static_cast<int>(seat)) return &racer;
    }
    return nullptr;
}

void Racer::ResetTiming(const Track& track) {
    lap = 0;
    winding = -1;
    lapDistance = track.ProjectDistance(track.StartPosition(seat));
    progress = track.LapDistance(lapDistance) / std::max(1.f, track.TotalLength()) - 1.f;
    lastLapTime = bestLapTime = currentLapStart = raceTime = 0.f;
    lapInvalid = false;
    position = 1;
}

bool Racer::AdvanceTiming(const Track& track, float distance) {
    if (finished) return false;
    if (track.CrossedLapLine(lapDistance, distance)) ++winding;
    else if (track.CrossedLapLine(distance, lapDistance)) --winding;
    lapDistance = distance;
    progress = static_cast<float>(winding) +
               track.LapDistance(distance) / std::max(1.f, track.TotalLength());
    // Grid -> line only starts the first circuit. Only a new full winding
    // may reach rules, records, finish logic or LAN lap events.
    if (winding <= lap) return false;
    ++lap;
    return true;
}

void Game::ResetRacerForStart(Racer& racer) {
    racer.input = CarInput{};
    racer.vehicle.Reset(GridPose(racer));
    racer.ResetTiming(track_);
    racer.stuckTimer = 0.f;
    racer.finished = false;
}

void Game::ResetGridForStart() {
    for (Racer& racer : racers_) ResetRacerForStart(racer);
    // §4.3：重开一局要清空所有判罚状态（否则上一局的罚时/无效圈会带进下一局）。
    rules_.Reset();
    countdownThrottle_ = 0.f;
    ruleRawContactCount_ = 0;
}

// 判罚层的输入装配（物理只 Publish，这里 stage Drain）。按 **seat** 索引：
// RuleSystem 的每车状态也是按 seat 存的，LAN 名册有空位时也不会错位。
void Game::BuildRuleFrame(bool countdown, float secondsToGreen, rules::Frame& out) {
    out = rules::Frame{};
    out.dt = fixedDt_;
    out.countdown = countdown;
    out.secondsToGreen = secondsToGreen;
    out.racing = (phase_ == RacePhase::Racing);
    for (rules::CarSample& sample : ruleCars_) sample = rules::CarSample{};
    int maxSeat = -1;
    for (Racer& racer : racers_) {
        if (racer.seat < 0 || racer.seat >= static_cast<int>(ruleCars_.size())) continue;
        const VehicleState& st = racer.vehicle.State();
        rules::CarSample& s = ruleCars_[static_cast<size_t>(racer.seat)];
        s.present = true;
        s.chassis = st.transform;
        s.velocity = st.velocity;
        s.speed = st.speed;
        s.speedKmh = st.speedKmh;
        s.lap = racer.lap;
        s.d = racer.lapDistance;
        s.progress = racer.progress;
        const Vec3 probe = st.transform.position + Vec3{0.f, 0.4f, 0.f};
        s.corridor = track_.CorridorIdAt(probe);
        s.corridorD = s.corridor >= 0 ? track_.ProjectDistance(s.corridor, st.transform.position)
                                      : 0.f;
        s.inPitZone = s.corridor >= 0 &&
                      track_.InZone(ZoneKind::PitSpeed, s.corridorD, s.corridor);
        s.drsActive = st.drsActive;
        // R-03 判的是**车手意图**：倒计时期间 CarInput 被清零（见 ApplyPlayerIntent），
        // 所以这里送的是原始油门轴，不是清零后的输入。
        s.throttle = countdown ? (racer.isPlayer ? countdownThrottle_ : 0.f) : racer.input.throttle;
        s.finished = racer.finished;
        if (racer.seat > maxSeat) maxSeat = racer.seat;
    }
    if (maxSeat + 1 < static_cast<int>(ruleCars_.size()) && racers_.size() > ruleCars_.size() &&
        !ruleCapWarned_) {
        // 不许静默：超过 kMaxCars 时明说只判前 8 台。
        ruleCapWarned_ = true;
        std::printf("[warn] rules: %zu cars, only the first %zu seats are judged\n",
                    racers_.size(), ruleCars_.size());
    }
    out.carCount = std::max(0, maxSeat + 1);
    out.cars = ruleCars_.data();

    // 接触归责：把 physics 已 Publish 的 ContactEvent 映射成"seat + 速度 + 进度"。
    int contactCount = 0;
    for (int i = 0; i < ruleRawContactCount_; ++i) {
        const ContactEvent& e = ruleRawContacts_[static_cast<size_t>(i)];
        int seatA = -1;
        int seatB = -1;
        for (const Racer& racer : racers_) {
            const BodyHandle body = racer.vehicle.Chassis();
            if (body == e.bodyA) seatA = racer.seat;
            if (body == e.bodyB) seatB = racer.seat;
        }
        if (seatA < 0 || seatB < 0 || seatA == seatB) continue;   // 只判两车之间
        if (seatA >= static_cast<int>(ruleCars_.size()) ||
            seatB >= static_cast<int>(ruleCars_.size())) {
            continue;
        }
        rules::ContactSample& c = ruleContacts_[static_cast<size_t>(contactCount)];
        const rules::CarSample& a = ruleCars_[static_cast<size_t>(seatA)];
        const rules::CarSample& b = ruleCars_[static_cast<size_t>(seatB)];
        c.seatA = seatA;
        c.seatB = seatB;
        c.normal = e.worldNormal;
        c.impactSpeed = e.impactSpeed;
        c.velA = a.velocity;
        c.velB = b.velocity;
        c.fwdA = TransformDirection(a.chassis, Vec3{0.f, 0.f, 1.f});
        c.fwdB = TransformDirection(b.chassis, Vec3{0.f, 0.f, 1.f});
        c.progressA = a.progress;
        c.progressB = b.progress;
        ++contactCount;
        if (contactCount >= static_cast<int>(ruleContacts_.size())) break;
    }
    out.contactCount = contactCount;
    out.contacts = ruleContacts_.data();
    ruleRawContactCount_ = 0;
}

Game::RaceBuildConfig Game::MakeRaceBuildConfig() {
    RaceBuildConfig cfg;
    cfg.mapName = mapName_;
    cfg.autopilot = config_.GetBool("race", "autopilot", false);
    cfg.fixedDt = fixedDt_;

    cfg.carCount = std::clamp(config_.GetInt("race", "cars", 4), 1, 120);
    // LAN roles override the grid: RC1 spawns the full roster on every machine
    // (isomorphic dynamics); localSeat only marks the player's car.
    if (netRole_ == NetRole::Host) {
        cfg.carCount = std::clamp<int>(netRoster_.count, 1, net::kMaxCars);
        cfg.roster = netRoster_;
        cfg.localSeat = LocalSeat();
        cfg.localPlayerId = localPlayerId_;
    } else if (netRole_ == NetRole::Client) {
        cfg.carCount = std::clamp<int>(netRoster_.count, 1, net::kMaxCars);
        cfg.roster = netRoster_;
        cfg.lanClient = false;  // RC1: full grid on client too
        cfg.localSeat = LocalSeat();
        cfg.localPlayerId = localPlayerId_;
    }
    cfg.damage = config_.GetBool("race", "damage", true);
    cfg.absLevel = ParseAssistLevel(config_, "abs", DefaultAssistLevel("abs"));
    cfg.tcLevel = ParseAssistLevel(config_, "tc", DefaultAssistLevel("tc"));
    cfg.escLevel = ParseAssistLevel(config_, "esc", DefaultAssistLevel("esc"));
    cfg.steerLevel = ParseAssistLevel(config_, "steer", DefaultAssistLevel("steer"));
    cfg.seasonDrs = seasonDrs_;
    cfg.seasonAero = seasonAero_;
    cfg.seasonOverride = seasonOverride_;
    cfg.seasonErs = seasonErs_;
    // A LAN client runs the host's rules: season gates decide which systems the
    // car has, the assist levels decide how it handles. Its own config would
    // otherwise put two different simulations on the same grid.
    if (netRole_ == NetRole::Client && netRulesLocked_) {
        cfg.damage = netRules_.damage != 0;
        cfg.absLevel = static_cast<AssistLevel>(netRules_.absLevel);
        cfg.tcLevel = static_cast<AssistLevel>(netRules_.tcLevel);
        cfg.escLevel = static_cast<AssistLevel>(netRules_.escLevel);
        cfg.steerLevel = static_cast<AssistLevel>(netRules_.steerLevel);
        cfg.seasonDrs = (netRules_.seasonBits & net::kSeasonDrs) != 0;
        cfg.seasonAero = (netRules_.seasonBits & net::kSeasonActiveAero) != 0;
        cfg.seasonOverride = (netRules_.seasonBits & net::kSeasonOvertake) != 0;
        cfg.seasonErs = (netRules_.seasonBits & net::kSeasonErs) != 0;
    }
    return cfg;
}

// Host-side rule set: the single place that turns the local config + season
// gates into the rules every client must run. The client applies them back in
// MakeRaceBuildConfig, so both ends build the same car.
void Game::FillHostRules(net::RulesPacket& rules) const {
    rules.laps = static_cast<std::uint8_t>(std::clamp(totalLaps_, 1, 99));
    rules.damage = config_.GetBool("race", "damage", true) ? 1 : 0;
    rules.seasonBits = static_cast<std::uint8_t>(
        (seasonDrs_ ? net::kSeasonDrs : 0) | (seasonAero_ ? net::kSeasonActiveAero : 0) |
        (seasonOverride_ ? net::kSeasonOvertake : 0) | (seasonErs_ ? net::kSeasonErs : 0));
    rules.absLevel =
        static_cast<std::uint8_t>(ParseAssistLevel(config_, "abs", DefaultAssistLevel("abs")));
    rules.tcLevel =
        static_cast<std::uint8_t>(ParseAssistLevel(config_, "tc", DefaultAssistLevel("tc")));
    rules.escLevel =
        static_cast<std::uint8_t>(ParseAssistLevel(config_, "esc", DefaultAssistLevel("esc")));
    rules.steerLevel = static_cast<std::uint8_t>(
        ParseAssistLevel(config_, "steer", DefaultAssistLevel("steer")));
    rules.snapshotHz = static_cast<std::uint8_t>(
        std::clamp(config_.GetInt("net", "snapshot_hz", 30), 10, 60));
}

// The one collision backend (docs/track-surface-rework.md §4.1).
static std::unique_ptr<IPhysicsWorld> MakePhysicsWorld(float stepDt) {
    return std::make_unique<RushPhysicsCore>(stepDt);
}

void Game::SpawnRacers() { SpawnRacersInto(racers_, track_, *world_, MakeRaceBuildConfig()); }

// Bench runs the parallel-island path (bit-identical numerics) and needs the
// per-stage timers; both are world settings, and the world may be (re)built
// after SetBench was called, so re-apply them on every build.
void Game::ApplyWorldTuning() {
    if (!world_) return;
    world_->SetParallelIslands(benchOn_);
    world_->SetDiagnostics(benchOn_);
}

void Game::StressPileUp(float radius, float speed) {
    if (!world_ || racers_.empty()) return;
    const Vec3 origin = track_.PositionAt(track_.TotalLength() * 0.35f) + Vec3{0.f, 1.2f, 0.f};
    for (size_t i = 0; i < racers_.size(); ++i) {
        const float a = static_cast<float>(i) * 2.39996323f;  // golden angle
        const float r = radius * std::sqrt(static_cast<float>(i) / static_cast<float>(racers_.size()));
        const Vec3 offset{std::cos(a) * r, 0.f, std::sin(a) * r};
        Transform pose;
        pose.position = origin + offset;
        pose.rotation = track_.StartRotation();
        Racer& racer = racers_[i];
        racer.vehicle.Reset(pose);
        const Vec3 inward = r > 1e-3f ? Normalize(Vec3{} - offset) : Vec3{};
        (void)world_->SetLinearVelocity(racer.vehicle.Chassis(), inward * speed);
    }
}

// (Re)build world, track and grid from the current config — used at boot and
// whenever the player starts a race from the menu (inline / drive-test).
// Interactive starts go through BeginRaceLoad() instead.
void Game::StartRace() {
    LoadSettings();
    racers_.clear();
    drsWanted_ = false;
    hostTick_ = 0;
    localTick_ = 0;
    netCarCount_ = netCarCount_ > 0 ? netCarCount_ : 1;
    // The collision backend is not a choice any more (docs/track-surface-rework.md §4.1).
    world_ = MakePhysicsWorld(fixedDt_);
    world_->SetGravity({0.f, -9.81f, 0.f});
    BuildWorld();
    SpawnRacers();
    phase_ = RacePhase::Countdown;
    phaseTimer_ = 3.5f;
    raceClock_ = 0.f;
    accumulator_ = 0.f;
}

// The previous scene is parked. Retire it on the worker too, including
// large physics allocations. Only graphics API calls cross back to main.
void Game::BeginRaceLoad() {
    StopSimWorker();
    phase_ = RacePhase::RaceSetup;
    loadingLan_ = netRole_ != NetRole::Offline;
    loadFailed_ = false;
    if (rc1Fleet_ && world_) rc1Fleet_->Dispose(*world_);
    rc1Fleet_.reset();
    if (!netRulesLocked_) seasonErs_ = config_.GetBool("season", "ers", seasonOverride_);
    if (audio_) audio_->SetSeason(seasonAero_ ? "2026" : "2025");
    const RaceBuildConfig cfg = MakeRaceBuildConfig();
    loadingCars_ = cfg.carCount;
    loadCancelled_ = false;
    loadDone_ = false;
    loadStage_ = LoadStage::Track;
    loadThread_ = std::thread([this, cfg, oldWorld = std::move(world_),
                               oldTrack = std::move(track_), oldGrid = std::move(racers_)]() mutable {
        oldGrid.clear();
        oldTrack.Dispose(uploads_);
        oldWorld.reset();
        oldTrack = Track{};
        auto built = std::make_unique<RaceBuildResult>();
        if (!loadCancelled_) {
            const auto root = DataPath("assets/maps");
            const auto map = LoadMapData(root, cfg.mapName);
            if (!map.ok || map.corridors.empty()) {
                pending_.reset();
                loadDone_.store(true, std::memory_order_release);
                return;
            }
            built->limits = rules::LoadLimitsForMap(root, cfg.mapName);
            built->stands = StandCentres(map);
            if (!loadCancelled_) {
                loadStage_ = LoadStage::Physics;
                built->world = MakePhysicsWorld(cfg.fixedDt);
                built->world->SetGravity({0.f, -9.81f, 0.f});
                built->track.BuildOffline(map, *built->world);
            }
            if (!loadCancelled_) {
                loadStage_ = LoadStage::Grid;
                SpawnRacersInto(built->racers, built->track, *built->world, cfg);
            }
            if (!loadCancelled_) {
                loadStage_ = LoadStage::Geometry;
                uploads_.BeginTextures();
                built->track.BuildMeshes(map, uploads_);
            }
            if (!loadCancelled_) {
                loadStage_ = LoadStage::Car;
                PrepareCarVisual(uploads_, cfg.seasonAero ? CarAppearance::F1_2026
                                                         : CarAppearance::F1_2025);
            }
        }
        uploads_.EndTextures();
        if (loadCancelled_) {
            built->track.Dispose(uploads_);
            built.reset();
        }
        pending_ = std::move(built);
        loadDone_.store(true, std::memory_order_release);
    });
}

void Game::PollRaceLoad() {
    if (!loadThread_.joinable()) return;
    if (rawInput_.menuBack || rawInput_.pointer.back) CancelRaceLoad();
    uploads_.Pump(renderer_);
    if (!loadDone_.load(std::memory_order_acquire)) return;
    loadThread_.join();
    if (loadCancelled_) {
        // Cancellation can arrive after the worker handed off its result.
        if (pending_) pending_->track.Dispose(renderer_);
        if (netRole_ != NetRole::Offline) LanStop("LEFT ROOM");
        phase_ = loadingLan_ ? RacePhase::Lan : RacePhase::Menu;
        rawInput_ = {};
    } else if (!pending_) {
        loadFailed_ = true;
        if (loadingLan_) LanStop("CIRCUIT LOAD FAILED");
    } else {
        FinishRaceLoad();
        if (netRole_ == NetRole::Host) LanStartHostGrid();
        if (netRole_ == NetRole::Client) LanStartClientGrid();
    }
    pending_.reset();
}

void Game::FinishRaceLoad() {
    hostTick_ = localTick_ = 0;
    world_ = std::move(pending_->world);
    track_ = std::move(pending_->track);
    standCentres_ = std::move(pending_->stands);
    racers_ = std::move(pending_->racers);
    drsWanted_ = false;
    phase_ = RacePhase::Countdown;
    phaseTimer_ = 3.5f;
    raceClock_ = 0.f;
    accumulator_ = 0.f;

    // ---- 判罚层：阈值来自地图（limits.csv v6 作者源，缺失则 v5 默认值）----
    const auto& limitsLoad = pending_->limits;
    ruleLimits_ = limitsLoad.limits;
    ruleLimitsOrigin_ = limitsLoad.origin;
    if (!limitsLoad.error.empty()) {
        // 阈值文件写错了必须显形（静默退回默认值 = AP-06 的同型错误）。
        statusText_ = "LIMITS: " + limitsLoad.error;
        statusTimer_ = 8.f;
        std::printf("[warn] rules: %s -> %s\n", limitsLoad.error.c_str(),
                    limitsLoad.origin.c_str());
    }
    rules_.Configure(ruleLimits_, &track_);
    rules_.Reset();
    for (Racer& racer : racers_) {
        const VehicleParams& p = racer.vehicle.Params();
        // 与 AI 的 vTarget 同一个抓地预算（Game.cpp 的 aLatBase），所以 R-07 的
        // "黄旗限速 = AI 自己过弯速度 × factor" 在代码里是同一个式子。
        const float gripRef = 0.5f * (p.frontTire.D0 + p.rearTire.D0);
        rules_.SetCarGeometry(racer.seat, p.wheelbase, p.trackWidth, 9.81f * gripRef * 0.92f);
    }
    countdownThrottle_ = 0.f;
    ruleRawContactCount_ = 0;
    ruleCapWarned_ = false;
}

void Game::CancelRaceLoad() {
    if (!loadThread_.joinable()) return;
    loadCancelled_.store(true, std::memory_order_release);
}

Game::~Game() {
    StopSimWorker();
    CancelRaceLoad();
    // The context must outlive any in-flight resource requests.
    while (loadThread_.joinable()) {
        PollRaceLoad();
        std::this_thread::yield();
    }
}

void Game::BuildWorld() {
    const MapData map = LoadMapData(DataPath("assets/maps"), mapName_);
    track_.Build(map, *world_, renderer_);
    standCentres_ = StandCentres(map);
}

void Game::Update() {
    const BenchClock::time_point benchT0 = BenchClock::now();
    const float frameDt = std::min(renderer_.FrameTime(), 0.1f);

    UpdatePlayerInput();
    // Apply a finished async race build before dispatch — may flip
    // RaceSetup → Countdown so this frame already starts the sim worker.
    PollRaceLoad();

    // LAN: pump discovery + session every frame (any phase), so lobby traffic
    // keeps flowing while the room browser is open.
    if (netRole_ != NetRole::Offline) LanTick();

    // A phase change opens its screen — the engine owns focus, so "reset the
    // cursor" is a screen open. Done before dispatch so this frame's keys land
    // on the screen we are about to draw, and again after it because a handler
    // may have switched phase for the frame that is about to be drawn.
    SyncUiPhase();

    // Single load: phase_ is written by both threads (pause vs. race rules),
    // so read it once per frame for consistent dispatch.
    const RacePhase ph = phase_;
    const bool menuPhase = ph == RacePhase::Menu || ph == RacePhase::Settings ||
                           ph == RacePhase::RaceSetup || ph == RacePhase::Lan;

    if (menuPhase) {
        // Menus always own the caller thread; park the sim worker.
        StopSimWorker();
        // Decay the status line here too — the sim-owned decrement in
        // UpdateSim doesn't run while parked, and a stale "car reset"
        // message must not survive into the next race's HUD.
        if (statusTimer_ > 0.f) statusTimer_ -= frameDt;
        if (ph == RacePhase::Menu) {
            UpdateMenu();
        } else if (ph == RacePhase::Settings) {
            UpdateSettings();
        } else if (ph == RacePhase::Lan) {
            UpdateLan();
        } else {
            UpdateRaceSetup();
        }
    } else if (threadedSim_) {
        // Race on the worker: main only feeds input + camera/audio from this
        // frame's snapshot copy. UpdateSim runs on simWorker_.
        if (!simWorker_.Running()) StartSimWorker();
        // Take ONE stable handle per frame — Render3D and audio/camera below
        // must not observe a Publish that lands mid-draw (position flicker).
        frameSnap_ = snapshots_.CopyFront();
    } else {
        UpdateSim(frameDt);
    }

    SyncUiPhase();

    if (threadedSim_ && !menuPhase && simWorker_.Running()) {
        // Main-thread half of the race frame: camera + audio from the frame
        // snapshot (never touches racers_ while the worker owns them).
        // statusTimer_ is sim-owned and decremented in UpdateSim.
        if (frameSnap_ && frameSnap_->valid && !frameSnap_->cars.empty()) {
            const auto& own = SnapshotLocalCar(*frameSnap_);
            VehicleState s = own.state;
            if (cameraMode_ == 2 || cameraMode_ == 3) s.transform = own.chassis;
            UpdateCameraFrom(s, frameDt);
        }
        if (audio_ && frameSnap_ && frameSnap_->valid && !frameSnap_->cars.empty()) {
            const CarPose& own = SnapshotLocalCar(*frameSnap_);
            audio_->Update(MakeAudioState(own.state));
            const VehicleState* others[32];
            int count = 0;
            for (const CarPose& car : frameSnap_->cars) {
                if (&car == &own || count >= 32) continue;
                others[count++] = &car.state;
            }
            PushNeighborAudio(own.state, others, count);
        }
    } else if (!menuPhase) {
        UpdateCamera(frameDt);

        if (audio_ && !racers_.empty()) {
            const VehicleState& s = LocalRacer().vehicle.State();
            audio_->Update(MakeAudioState(s));
            const VehicleState* others[32];
            int count = 0;
            for (const Racer& racer : racers_) {
                if (&racer.vehicle.State() == &s || count >= 32) continue;
                others[count++] = &racer.vehicle.State();
            }
            PushNeighborAudio(s, others, count);
        }
    }

    if (benchOn_) {
        const double sec = BenchSec(benchT0, BenchClock::now());
        bench_.updateSec += sec;
        bench_.frameTimesMs.push_back(sec * 1e3);
        ++bench_.frames;
    }
}

void Game::UpdateSim(float frameDt) {
    // LAN client: only the local car is simulated (prediction + rollback).
    if (netRole_ == NetRole::Client) {
        LanClientSimTick(frameDt);
        return;
    }

    // Latch the player mailbox before anything reads player.input — mapping,
    // DRS zone latching, autopilot and restart all run on this thread so
    // they never race the sim worker's view of racers_.
    ApplyPlayerIntent();

    if (netRole_ == NetRole::Host || netRole_ == NetRole::Client) {
        // RC1: remote seats are isomorphic dynamics driven by heldInput inside
        // rc1Fleet_; never AI, never the v4 input mailbox.
        (void)0;
    } else if (benchOn_) {
        const BenchClock::time_point t0 = BenchClock::now();
        rush::JobSystem::Get().ParallelFor(racers_.size(), [&](std::size_t i) {
            Racer& racer = racers_[i];
            if (!racer.isPlayer && !racer.finished) UpdateAI(racer, frameDt);
        });
        bench_.aiSec += BenchSec(t0, BenchClock::now());
    } else {
        rush::JobSystem::Get().ParallelFor(racers_.size(), [&](std::size_t i) {
            Racer& racer = racers_[i];
            if (!racer.isPlayer && !racer.finished) UpdateAI(racer, frameDt);
        });
    }

    // Fixed-step physics (rate from [physics] hz, default 240).
    accumulator_ += frameDt;
    while (accumulator_ >= fixedDt_) {
        // Host LAN: step remotes with heldInput + publish own CarReport.
        if (netRole_ == NetRole::Host && netSession_) {
            ++rc1LocalStep_;
            netSession_->StepAdvance(1);
            if (rc1Fleet_) rc1Fleet_->PhysicsStep(fixedDt_);
            const auto spr = net::rc1::SamplesPerReport(
                rc1Config_.hz ? rc1Config_.hz : 240, rc1Config_.netHz ? rc1Config_.netHz : 120);
            if (net::rc1::IsReportStep(rc1LocalStep_, spr) &&
                rc1LocalStep_ != rc1LastReportStep_) {
                rc1LastReportStep_ = rc1LocalStep_;
                LanPublishOwnCarReport();
            }
        }
        StepPhysics(fixedDt_);
        // Gameplay stage: drain CollisionBus after the physics stage has
        // published (strict async — no producer-side callbacks).
        ProcessCollisionEvents(fixedDt_);
        accumulator_ -= fixedDt_;
    }

    if (benchOn_) {
        const BenchClock::time_point t0 = BenchClock::now();
        UpdateRace(frameDt);
        bench_.raceSec += BenchSec(t0, BenchClock::now());
    } else {
        UpdateRace(frameDt);
    }

    // Status line clock is sim-owned (UpdateRace may arm it for a reset).
    if (statusTimer_ > 0.f) statusTimer_ -= frameDt;

    // Inline mode draws straight from racers_ — only the async path needs
    // a published snapshot.
    if (threadedSim_) PublishSnapshot();

    // Host: RC1 publishes CarReports from the sim cadence (see below); no v4
    // snapshot handoff.
}

void Game::PublishSnapshot() {
    RaceSnapshot& snap = snapshots_.Back();
    snap.cars.resize(racers_.size());
    snap.phase = phase_;
    snap.raceClock = raceClock_;
    snap.phaseTimer = phaseTimer_;
    snap.statusText = statusText_;
    snap.statusTimer = statusTimer_;
    for (std::size_t i = 0; i < racers_.size(); ++i) {
        Racer& racer = racers_[i];
        CarPose& pose = snap.cars[i];
        pose.chassis = world_ ? world_->GetTransform(racer.vehicle.Chassis())
                                       .value_or(racer.vehicle.State().transform)
                              : racer.vehicle.State().transform;
        // LAN client: our own car carries the decaying offset of the last
        // rollback, so the camera and the model keep the pose the player already
        // saw instead of popping to the corrected one (architecture §4.4).
        if (netRole_ == NetRole::Client && racer.seat == LocalSeat()) {
            clientCorrection_.Apply(pose.chassis);
        }
        pose.state = racer.vehicle.State();
        pose.state.transform = pose.chassis;
        pose.params = racer.vehicle.Params();
        pose.isPlayer = racer.isPlayer;
        pose.tint = racer.isPlayer ? Color{0.88f, 0.92f, 1.0f, 1.f}
                                   : Color{1.0f, 0.86f, 0.74f, 1.f};
        pose.lap = racer.lap;
        pose.position = racer.position;
        pose.lastLapTime = racer.lastLapTime;
        pose.bestLapTime = racer.bestLapTime;
        pose.raceTime = racer.raceTime;
        pose.name = racer.name;
        pose.progress = racer.progress;
        pose.currentLapStart = racer.currentLapStart;
        pose.partHealth = racer.vehicle.Aero().StateRef().partHealth;
        pose.damageTotal = racer.vehicle.Aero().DamageTotal();
        if (racer.seat == LocalSeat()) snap.localIndex = static_cast<int>(i);
        if (racer.seat >= 0 && racer.seat < static_cast<int>(snap.rules.size())) {
            const rules::CarRuleState& rs = rules_.Car(racer.seat);
            RaceSnapshot::RuleView& view = snap.rules[static_cast<size_t>(racer.seat)];
            view.lapInvalid = racer.lapInvalid;
            view.offTrack = rs.offTrackNow;
            view.wheelOut = static_cast<std::uint8_t>((rs.wheelOut[0] ? 1 : 0) |
                                                      (rs.wheelOut[1] ? 2 : 0) |
                                                      (rs.wheelOut[2] ? 4 : 0) |
                                                      (rs.wheelOut[3] ? 8 : 0));
            view.penaltyMs = rs.penaltyMs;
            view.driveState = static_cast<std::uint8_t>(rs.drive);
            view.driveLapsLeft = rs.driveLapsLeft;
            view.disqualified = rs.disqualified;
            view.blueFlag = rs.blueFlag;
            view.inYellowSector = rs.inYellowSector;
            // pit 超速只在本段进 pit 判过一次；HUD 要显示"超了多少"。
            const float limit = ruleLimits_.pitSpeedKmh;
            view.pitOverKmh = rs.pitEpisodeOpen ? std::max(0.f, racer.vehicle.State().speedKmh - limit)
                                                : 0.f;
        }
    }
    snap.yellowMask = rules_.YellowMask();
    snap.ruleLimitsOrigin = ruleLimitsOrigin_;
    snap.valid = true;
    snap.publishTime = std::chrono::duration<double>(
                           std::chrono::steady_clock::now().time_since_epoch())
                           .count();
    snapshots_.Publish();
}

void Game::SetThreadedSim(bool on) {
    if (on == threadedSim_) return;
    threadedSim_ = on;
    if (!on) StopSimWorker();
}

void Game::StartSimWorker() {
    if (simWorker_.Running()) return;
    simRun_.store(true, std::memory_order_release);
    // Publish an initial snapshot so render has data before the first tick.
    PublishSnapshot();
    simWorker_.Start([this] {
        using clock = std::chrono::steady_clock;
        auto next = clock::now();
        while (simRun_.load(std::memory_order_acquire)) {
            if (!threadedSim_ || phase_ == RacePhase::Menu ||
                phase_ == RacePhase::Settings || phase_ == RacePhase::RaceSetup) {
                break;
            }
            const float frameDt = 1.f / 60.f;
            UpdateSim(frameDt);
            next += std::chrono::microseconds(16667);
            const auto now = clock::now();
            if (next > now) {
                std::this_thread::sleep_until(next);
            } else {
                next = now;  // fell behind — don't spiral
            }
        }
        simRun_.store(false, std::memory_order_release);
    });
}

void Game::StopSimWorker() {
    if (!simWorker_.Running()) return;
    simRun_.store(false, std::memory_order_release);
    simWorker_.Stop();
}

void Game::Render3D() {
    if (!HasScene()) return;
    track_.Render(renderer_);
    auto presentation = [&](std::size_t i, const VehicleState& state, bool local) {
        if (presentations_.size() <= i) presentations_.resize(i+1);
        auto& view = presentations_[i];
        view.Advance(state.drsActive || state.wingMode == WingMode::XMode, renderer_.FrameTime());
        view.instruments = local && (cameraMode_==2 || cameraMode_==3) &&
            phase_!=RacePhase::Menu && phase_!=RacePhase::Settings && phase_!=RacePhase::RaceSetup;
        view.cockpit = view.instruments && cameraMode_==2;
        return view;
    };

    // While the sim worker owns racers_, draw only the frame snapshot taken
    // in Update() — never a live Front() that Publish can retarget mid-loop.
    // Menus / inline mode: worker is stopped (or never started) and the main
    // thread owns racers_ again.
    if (threadedSim_ && simWorker_.Running()) {
        const double now = std::chrono::duration<double>(
                               std::chrono::steady_clock::now().time_since_epoch())
                               .count();
        // Hold each published pose for a beat, then extrapolate along world
        // velocity so every car advances smoothly between sim ticks. Camera
        // already smooths; without this, all cars step together on each
        // Publish and the pack "vibrates" against the camera (worst at launch).
        const float ahead =
            frameSnap_ && frameSnap_->valid
                ? Clampf(static_cast<float>(now - frameSnap_->publishTime), 0.f, 0.05f)
                : 0.f;
        for (std::size_t i = 0; frameSnap_ && i < frameSnap_->cars.size(); ++i) {
            const CarPose& pose = frameSnap_->cars[i];
            Transform drawT = pose.chassis;
            // Rigid onboards and the local cockpit need the exact same tick.
            const auto view = presentation(i,pose.state,static_cast<int>(i)==frameSnap_->localIndex);
            if (!view.instruments)
                drawT.position += pose.state.velocity * ahead;
            Vehicle::RenderPose(renderer_, drawT, pose.state, pose.params, pose.tint, view);
        }
        // RC1: remotes are real racers_ bodies; viewOff only affects draw.
        // (v4 netInterp path retired — no mass=0 proxies.)
        return;
    }

    for (Racer& racer : racers_) {
        const auto view = presentation(static_cast<std::size_t>(&racer-racers_.data()),
                                       racer.vehicle.State(),&racer==&LocalRacer());
        Color tint = racer.isPlayer ? Color{0.88f, 0.92f, 1.0f, 1.f} : Color{1.0f, 0.86f, 0.74f, 1.f};
        // RC1: remotes may carry a draw-only viewOff — apply at render, never
        // to the physics body. Collision already ran on R only.
        if (netRole_ != NetRole::Offline && !racer.isPlayer && rc1Fleet_) {
            if (const auto* rc = rc1Fleet_->Find(static_cast<std::uint8_t>(
                    std::clamp(racer.seat, 0, net::kMaxCars - 1)))) {
                const Transform drawn = rc->DrawnTransform();
                Transform chassis = racer.vehicle.State().transform;
                if (world_) {
                    if (const auto t = world_->GetTransform(racer.vehicle.Chassis()))
                        chassis = *t;
                }
                // Offset the drawn pose relative to R.
                chassis.position.x += drawn.position.x - racer.vehicle.State().transform.position.x;
                chassis.position.y += drawn.position.y - racer.vehicle.State().transform.position.y;
                chassis.position.z += drawn.position.z - racer.vehicle.State().transform.position.z;
                Vehicle::RenderPose(renderer_, chassis, racer.vehicle.State(),
                                    racer.vehicle.Params(), tint, view);
                continue;
            }
        }
        racer.vehicle.Render(renderer_, tint, view);
    }
}

void Game::UpdatePlayerInput() {
    // Menus own their input (UpdateMenu / UpdateSettings / UpdateRaceSetup);
    // cars stay parked and the sim worker is (or will be) stopped.
    const RacePhase ph = phase_;
    const bool menuPhase = ph == RacePhase::Menu || ph == RacePhase::Settings ||
                           ph == RacePhase::RaceSetup || ph == RacePhase::Lan;

    // Switch the input context before sampling so race-gated events
    // (throttle, DRS, ...) freeze in menus and menu registrations take over.
    input_.SetActiveContext(menuPhase ? "menu" : "race");
    // Inline mode (drive-test / WASM / headless): sample + recognize now;
    // threaded mode pumps on the input thread and only Consume() runs here.
    if (!input_.Running()) input_.PumpOnce();

    rawInput_ = InputState{};
    input_.Consume(rawInput_);
    const InputState& raw = rawInput_;

    if (menuPhase) {
        intentMailbox_.publish([](PlayerIntent& pending) { pending = {}; });
        return;
    }

    // Hold a pedal to engage mouse steering. A parked pointer never
    // overrides keyboard input.
    if (raw.pointer.left || raw.pointer.right) {
        const float half = std::max(1.f, renderer_.ScreenWidth() * .5f);
        rawInput_.steer = Clampf((raw.pointer.x - half) / half, -1.f, 1.f);
        rawInput_.throttle = raw.pointer.left && !raw.pointer.right ? 1.f : 0.f;
        rawInput_.brake = raw.pointer.right ? 1.f : 0.f;
    }
    if (raw.cameraCycle) {
        cameraMode_ = (cameraMode_ + 1) % 6;
        cameraSmooth_ = 0.f;
    }

    // ESC/P drops back to the menu from any race phase. phase_ is atomic and
    // this is the only main-thread write during a race — the worker observes
    // it and parks without the main thread ever touching racers_ here.
    if (raw.pause) {
        if (netRole_ != NetRole::Offline) {
            // Online races never pause: leaving the room is the only exit.
            LanStop("LEFT ROOM");
            return;
        }
        phase_ = RacePhase::Menu;
        intentMailbox_.publish([](PlayerIntent& pending) { pending = {}; });
        return;
    }

    // Everything that reads or writes racers_ (device→car mapping, DRS zone
    // probe, autopilot, restart) runs on the sim thread via this mailbox —
    // the worker may be stepping the player's car right now.
    const bool autopilot = config_.GetBool("race", "autopilot", false);
    intentMailbox_.publish([&](PlayerIntent& pending) {
        pending.raw = raw;
        pending.autopilot = autopilot;
        pending.restart |= raw.restart;
        pending.drsToggle |= raw.drsToggle;
        pending.wingToggle |= raw.wingModeToggle;
    });
}

void Game::ApplyPlayerIntent() {
    intentMailbox_.consume(simIntent_);
    const PlayerIntent it = simIntent_;
    simIntent_.restart = simIntent_.drsToggle = simIntent_.wingToggle = false;

    if (racers_.empty()) return;
    Racer& player = LocalRacer();

    // --- Input mapping (phase as of this sim tick).
    if (phase_ == RacePhase::Racing && !player.finished) {
        const InputState& raw = it.raw;
        // DRS: F only arms/disarms inside a map-marked zone (authored on
        // straights), and only when the season enables DRS. Leaving the
        // zone closes DRS and resets the latch, so re-entering a zone later
        // starts closed — the driver must re-arm. The zone probe needs the
        // car's position, which only the sim thread may read mid-race.
        const float playerD =
            track_.ProjectDistance(player.vehicle.State().transform.position, player.lapDistance);
        // R-09：DRS 的闸门只有这一处 —— 区内 **且** 与前车 1 s 内（drs_gap_s = 0 时
        // 退化成"只要在区内"）。三条路径（玩家锁存 / AI / 客户端）都跟这一个位。
        // 玩家侧可用位取几何区：时间试跑与单车门禁里没有前车，若也套 R-09 的
        // "与前车 1 s"，DRS 会全场不可用。1 s 规则只作用在 AI（1254 行）与判罚上。
        // 这是有意的取舍，理由见 docs/rules-v3.md R-09「可回退」一节。
        const bool inDrsZone = track_.InDrsZone(playerD);
        if (!inDrsZone) {
            drsWanted_ = false;
        } else if (it.drsToggle && seasonDrs_) {
            drsWanted_ = !drsWanted_;
        }
        player.input.throttle = raw.throttle;
        player.input.brake = raw.brake;
        player.input.steer = raw.steer;
        player.input.handbrake = raw.handbrake;
        player.input.reverse = raw.reverse;
        player.input.drsZone = inDrsZone;
        player.input.drsRequest = drsWanted_;
        // 2026 systems are gated by the season — the keys do nothing in
        // classic rules (and the HUD hides their hints).
        player.input.wingToggle = it.wingToggle && seasonAero_;
        player.input.overtake = raw.overtake && seasonOverride_;
    } else if (phase_ == RacePhase::Countdown) {
        // 车依然不能动（CarInput 清零），但**车手意图**要留下来：R-03 判的就是
        // "绿灯之前的油门上升沿"（rules-v3 §R-03 边界 1）。
        countdownThrottle_ = it.raw.throttle;
        player.input = CarInput{};
    } else {
        player.input.throttle = 0.f;
        player.input.brake = 0.8f;
    }

    // ENTER restarts: reset the whole grid back to the countdown, every car on
    // its own grid box (the AI used to be piled onto one slot here).
    if (it.restart) {
        ResetGridForStart();
        phase_ = RacePhase::Countdown;
        phaseTimer_ = 3.5f;
        raceClock_ = 0.f;
    }

    // AI 代驾 (autopilot): the player car drives itself — demo mode and the
    // AI regression harness ([race] autopilot=true).
    if (it.autopilot && phase_ == RacePhase::Racing && !player.finished) {
        player.input = CarInput{};
        UpdateAI(player, 0.f);
    }
}

void Game::UpdateAI(Racer& racer, float dt) {
    (void)dt;
    if (phase_ != RacePhase::Racing) {
        racer.input = CarInput{};
        return;
    }
    const VehicleState& state = racer.vehicle.State();
    const float d = track_.ProjectDistance(state.transform.position, racer.lapDistance);

    const Vec3 forward = TransformDirection(state.transform, Vec3{0.f, 0.f, 1.f});
    // Geometric right is -X in the vehicle frame (+Z forward / +Y up, right
    // handed) — see Vehicle::Update. `steer` is positive = steer right.
    const Vec3 right = TransformDirection(state.transform, Vec3{-1.f, 0.f, 0.f});

    // --- 转向：**纯追踪几何前馈 + 偏航率/侧向速度反馈** ---------------------
    // 旧版是"航向误差 P 环 + 侧向速度阻尼"，两个增益（1.5 / 0.06）是对着某一版
    // 轮胎标定整定的：换轮胎（后轴侧向能力变）之后整环振荡、直接跑出走廊
    // （docs/tyre-model-v2.md §6.1 的实测）。几何前馈不依赖轮胎标定 ——
    // 需要的**前轮转角**由纯追踪直接给出（轴距 + 前视距离），再除以自车在当前
    // 车速下的满舵角归一化；反馈只负责压侧滑与压住残余偏航率误差。
    const float lookahead = std::min(10.f + state.speed * 0.32f, 30.f);
    const Vec3 target = track_.PositionAt(d + lookahead);
    const Vec3 toTarget = target - state.transform.position;
    float yawErr = std::atan2(toTarget.x, toTarget.z) - std::atan2(forward.x, forward.z);
    while (yawErr > kPi) yawErr -= 2.f * kPi;
    while (yawErr < -kPi) yawErr += 2.f * kPi;
    const VehicleParams& pSteer = racer.vehicle.Params();
    const float distToTarget = std::max(1.f, std::sqrt(toTarget.x * toTarget.x +
                                                       toTarget.z * toTarget.z));
    // 纯追踪：δ = atan(2·L·sin α / 前视距离)。+X 是几何左，所以 yawErr>0（目标在
    // 左手）要左舵，而 steer 正 = 右舵 → 取负号。
    const float deltaPPDeg =
        std::atan2(2.f * pSteer.wheelbase * std::sin(yawErr), distToTarget) * kRadToDeg;
    const float lockDeg = std::max(1.f, racer.vehicle.SteerEnvelopeDeg(state.speed));
    const float steerFF = Clampf(-deltaPPDeg / lockDeg, -1.f, 1.f);

    const float lateralVel = Dot(state.velocity, right);
    // 期望偏航率 = 同一段几何给出的角速度；右侧转弯在物理里是负偏航。
    const float yawWanted = state.speed * (2.f * std::sin(yawErr) / distToTarget);
    const float yawNow = Dot(state.angularVelocity, Vec3{0.f, 1.f, 0.f});
    // 两条反馈：地板侧滑（尾巴）与偏航率误差。偏航率那条的符号来自
    // yaw = −g·steer（g>0）：要把偏航率补 +e，方向盘要转 −e/g。
    const float steerFB = Clampf(-0.06f * lateralVel - 0.35f * (yawWanted - yawNow), -0.5f, 0.5f);
    float steer = Clampf(steerFF + steerFB, -1.f, 1.f);

    // --- Speed target from the sharpest corner inside the braking horizon.
    // The grip budget is derived from the car's own tire / aero calibration:
    // max lateral a(v) = aLatBase + dfPerV2*v^2 must cover the corner demand
    // v^2*curv (curvMax carries a 1.6x margin — slaloms punish optimistic
    // entries through the direction changes). The vehicle's steering
    // envelope is 1.2x the same grip curve (see Vehicle::SteerEnvelopeDeg),
    // so one constraint covers both.
    const float horizon = std::max(60.f, state.speed * state.speed / 24.f);
    float curvMax = 0.f;
    for (float dd = 0.f; dd <= horizon; dd += 10.f) {
        curvMax = std::max(curvMax, track_.CurvatureAt(d + dd) * 1.6f);
    }
    curvMax = std::max(curvMax, 0.0012f);
    const VehicleParams& p = racer.vehicle.Params();
    // 抓地预算读引擎的**唯一**那份（LateralGripLimit），speed=0 即只算轮胎 ——
    // 下压力在这套悬挂/轮胎模型里不等于额外横向抓地（实测 216 km/h 进 T1 时轮胎
    // 只能给出 ~0.3 g），按"下压力满值折成抓地"去算会让 AI 以 60 m/s 直冲进去。
    const float aLatBase = LateralGripLimit(p, 0.f);
    // 抓地预算只算轮胎（aLatBase），不算气动下压力。下压力在这套悬挂/轮胎
    // 模型里不等于额外的横向抓地：实测 216 km/h 进 T1 时轮胎只能给出 ~0.3 g，
    // 按"下压力满值折成抓地"去算会让 AI 以 60 m/s 直冲进去、推头推到 10 m 外。
    // v2 的曲率取自加密折线的切线，量化尖峰凑巧让它提前刹车、把这个问题盖住；
    // v3 的曲率是准确的，就必须把模型改对，而不是靠数据噪声兜底。
    const float gripDenom = curvMax;
    float vTarget = gripDenom > 1e-4f ? std::sqrt(aLatBase / gripDenom) : 62.f;
    // 0.90 safety factor: the rigid driveline couples the brakes to the crank
    // inertia, so real decel is ~77% of the old free-wheeling calibration —
    // the entry budget must carry that margin or corner entries run wide.
    vTarget = Clampf(vTarget * 0.90f, 12.f, 62.f);

    // R-07：AI 必须读黄旗。若不给它加这一行，AI 会在每一次黄旗下被判超速——
    // 那不是"AI 驾驶差"，是规则没接线（rules-v3 §R-07 的硬性实现要求）。
    if (rules_.InYellowSector(racer.seat)) {
        const float vYellow = rules_.YellowSpeedLimit(racer.seat, d);
        if (vYellow > 0.f) vTarget = std::min(vTarget, std::max(vYellow, 8.f));
    }

    // Traffic awareness: full track projection per rival (original). The
    // O(AI^2 * samples) cost stays — rivals are few and the job is parallel.
    const float total = track_.TotalLength();
    for (const Racer& other : racers_) {
        if (&other == &racer) continue;
        const float od = track_.ProjectDistance(other.vehicle.State().transform.position,
                                                other.lapDistance);
        float gap = od - d;
        if (gap < -total * 0.5f) gap += total;
        else if (gap > total * 0.5f) gap -= total;
        if (gap > 0.f && gap < 18.f) {
            // Follow using bumper clearance and a reaction interval. A
            // positive closing speed at zero clearance rear-ends slow
            // starters before they can accelerate away from the grid.
            const float clearance = gap - p.chassisHalfZ - other.vehicle.Params().chassisHalfZ;
            const float leadSpeed = std::max(0.f, Dot(other.vehicle.State().velocity,
                                                       track_.ForwardAt(od)));
            const float follow = leadSpeed + (clearance - .25f * state.speed) * .5f;
            vTarget = std::min(vTarget, std::max(8.f, follow));
        }
    }

    float throttle = 1.f;
    float brake = 0.f;
    if (state.speed < 8.f) {
        throttle = 1.f;
    } else if (state.speed > vTarget + 1.5f) {
        throttle = 0.f;
        brake = Clampf((state.speed - vTarget) * 0.14f, 0.15f, 1.f);
    } else if (state.speed > vTarget - 2.f) {
        throttle = 0.55f;
    }

    // Slide recovery: ease off and counter a bit when the rear steps out.
    const float slide =
        std::fabs(state.wheels[2].slipAngleDeg) + std::fabs(state.wheels[3].slipAngleDeg);
    if (slide > 28.f) {
        throttle *= 0.55f;
        steer = Clampf(steer * 1.25f, -1.f, 1.f);
    }

    // Spin recovery: when facing away from the track, coast and unwind the
    // steering toward the target — flooring it while sideways only pins the
    // car against a wall.
    if (Dot(forward, track_.ForwardAt(d)) < 0.2f) {
        throttle = 0.f;
        brake = state.speed > 8.f ? 0.35f : 0.f;
    }

    racer.input.steer = steer;
    racer.input.throttle = throttle;
    racer.input.brake = brake;

    // Use DRS/overtake features like the player — but only what the season
    // enables (the vehicle gates activation on the same flags).
    racer.input.drsZone = rules_.DrsAvailable(racer.seat);
    racer.input.drsRequest = seasonDrs_;
    racer.input.overtake =
        seasonOverride_ && curvMax < 0.002f && state.speed > 50.f;
    racer.input.wingToggle = false;
}

void Game::StepPhysics(float dt) {
    const bool b = benchOn_;
    if (b) ++bench_.physSteps;
    ++hostTick_;

    BenchClock::time_point t = b ? BenchClock::now() : BenchClock::time_point{};
    // Vehicle::Update raycasts and applies forces on the shared IPhysicsWorld
    // — backends are not thread-safe, so this batch stays serial. Parallel
    // vehicle substeps are an L2 concern only (never inside rpc*/qu3e/nudge).
    // AI above is pure state→input and is safe to split.
    // RC1 LAN: remote seats are stepped by rc1Fleet_ (heldInput) — skip them
    // here so they are not double-Updated with a stale racer.input.
    const bool lanRc1 = (netRole_ == NetRole::Host || netRole_ == NetRole::Client) &&
                        rc1Fleet_ != nullptr;
    for (Racer& racer : racers_) {
        if (lanRc1 && !racer.isPlayer) continue;
        racer.vehicle.Update(racer.input, dt);
    }
    if (b) {
        bench_.vehicleSec += BenchSec(t, BenchClock::now());
        t = BenchClock::now();
    }

    // Step only publishes CollisionEvents onto the bus; damage/audio drain
    // in ProcessCollisionEvents (separate stage — physics never calls game).
    world_->Step(dt);
    if (b) {
        const double sec = BenchSec(t, BenchClock::now());
        bench_.stepSec += sec;
        bench_.stepTimesMs.push_back(sec * 1e3);
    }
}

// 车辆状态 -> 音频控制量（docs/audio.md §3）。两条 Update 路径共用这一份映射：
// 线程化路径读快照里的 CarPose，内联路径读 LocalRacer()，所以两边听到的是同一套
// 声音（"同一状态两种声音"是这一层唯一要防的事）。
std::vector<Vec3> Game::StandCentres(const MapData& map) {
    std::vector<Vec3> result;
    for (const auto& prop : map.props) {
        if (prop.proto < 0 || static_cast<size_t>(prop.proto) >= map.propProtos.size()) continue;
        const auto& name = map.propProtos[prop.proto].name;
        if (name.find("stand") != std::string::npos) result.push_back(prop.position);
    }
    return result;
}

AudioState Game::MakeAudioState(const VehicleState& state) const {
    AudioState audio;
    audio.engineRpm = state.rpm;
    for (const auto& centre : standCentres_) {
        Vec3 delta = state.transform.position - centre;
        delta.y = 0;
        const float t = Clampf((260.f - Length(delta)) / 205.f, 0.f, 1.f);
        audio.trackside = std::max(audio.trackside, t*t*(3.f-2.f*t));
    }
    audio.engineLoad = state.throttle;
    audio.speed = state.speed;
    audio.brake = state.brake;
    audio.gear = state.gear;

    float skid = 0.f;
    float lockRatio = 0.f;  // 最负的那只轮子（负 = 锁死方向）
    float angle = 0.f;
    for (const WheelState& wheel : state.wheels) {
        skid = std::max(skid, std::max(std::fabs(wheel.slipRatio) * 1.8f,
                                       std::fabs(wheel.slipAngleDeg) / 18.f));
        lockRatio = std::min(lockRatio, wheel.slipRatio);
        angle = std::max(angle, std::fabs(wheel.slipAngleDeg));
    }
    audio.skid = Clampf(skid, 0.f, 1.f);
    audio.slipRatio = lockRatio;
    audio.slipAngleDeg = angle;
    // 锁死判据：刹车足够深 + 滑移率到满滑移量级（-0.35 与引擎侧的
    // tyre.slip_ratio_ref 同量级，见 docs/audio.md §3），并且车还在动。
    audio.lockup = state.brake > 0.5f && lockRatio < -0.35f && state.speed > 8.f;
    audio.ersKw = state.ersPowerW * .001f;
    return audio;
}

void Game::PushNeighborAudio(const VehicleState& local, const VehicleState* const* others,
                             int count) {
    if (!audio_) return;
    constexpr int kMaxNeighbors = kAudioMaxNeighbors;
    constexpr float kMaxDistance = 120.f;  // = neighbor.max_distance_m

    struct Near {
        float dist = 0.f;
        int id = 0;
        const VehicleState* state = nullptr;
    };
    Near near[kMaxNeighbors];
    int nearCount = 0;
    const Vec3 localPos = local.transform.position;
    for (int i = 0; i < count; ++i) {
        const VehicleState* other = others[i];
        if (other == nullptr || other == &local) continue;
        const Vec3 delta = other->transform.position - localPos;
        const float dist = Length(delta);
        if (dist <= 0.5f || dist > kMaxDistance) continue;
        int slot = -1;
        if (nearCount < kMaxNeighbors) {
            slot = nearCount++;
        } else {
            int worst = 0;
            for (int k = 1; k < nearCount; ++k) {
                if (near[k].dist > near[worst].dist) worst = k;
            }
            if (dist >= near[worst].dist) continue;
            slot = worst;
        }
        near[slot].dist = dist;
        near[slot].id = i+1;
        near[slot].state = other;
    }

    // Preserve delay lines when a different car enters the nearest six.
    Near slots[kMaxNeighbors]{};
    for (int i = 0; i < nearCount; ++i) {
        for (int j = 0; j < kMaxNeighbors; ++j) {
            if (neighborSlots_[j] != near[i].id) continue;
            slots[j] = near[i];
            near[i].state = nullptr;
            break;
        }
    }
    for (int i = 0; i < nearCount; ++i) {
        if (!near[i].state) continue;
        for (Near& slot : slots) {
            if (slot.state) continue;
            slot = near[i];
            break;
        }
    }

    const Vec3 forward = Rotate(local.transform.rotation, Vec3{0.f, 0.f, 1.f});
    const Vec3 left = Rotate(local.transform.rotation, Vec3{1.f, 0.f, 0.f});
    for (int i = 0; i < kMaxNeighbors; ++i) {
        AudioNeighborInput input;
        neighborSlots_[i] = input.sourceId = slots[i].id;
        if (slots[i].state != nullptr) {
            const VehicleState& other = *slots[i].state;
            const float dist = slots[i].dist > 0.01f ? slots[i].dist : 0.01f;
            const Vec3 delta = other.transform.position - localPos;
            const Vec3 dir = delta * (1.f / dist);
            // 径向相对速度：正 = 在接近（多普勒升调）。
            input.closingMps = Dot(local.velocity - other.velocity, dir);
            input.active = true;
            input.distanceM = dist;
            input.speedMps = other.speed;
            input.rpm = other.rpm;
            input.throttle = other.throttle;
            // 方位：+X 是车辆几何左侧，所以 atan2(左, 前) 的正方向是"左"。
            input.azimuthDeg = std::atan2(Dot(dir, left), Dot(dir, forward)) * 57.29578f;
            input.elevationDeg = std::asin(Clampf(Dot(dir, Rotate(local.transform.rotation, Vec3{0,1,0})), -1.f, 1.f)) * 57.29578f;
        }
        audio_->SetNeighbor(i, input);
    }
}

void Game::ProcessCollisionEvents(float dt) {
    const bool b = benchOn_;
    BenchClock::time_point t = b ? BenchClock::now() : BenchClock::time_point{};

    const std::vector<ContactEvent> contacts = world_->DrainContacts();
    for (Racer& racer : racers_) {
        racer.vehicle.ProcessContacts(contacts, dt);
    }
    // 判罚层要的那一份：只留本帧原始接触事件，映射成 seat/速度放在
    // BuildRuleFrame 里做（那里才有最新的车状态）。这里是纯 Drain，不改物理。
    ruleRawContactCount_ = 0;
    for (const ContactEvent& event : contacts) {
        if (ruleRawContactCount_ >= static_cast<int>(ruleRawContacts_.size())) break;
        ruleRawContacts_[static_cast<size_t>(ruleRawContactCount_++)] = event;
    }

    // Collision thump for the player's car.
    if (audio_ && !racers_.empty()) {
        const BodyHandle playerBody = LocalRacer().vehicle.Chassis();
        for (const ContactEvent& event : contacts) {
            if (event.bodyA != playerBody && event.bodyB != playerBody) continue;
            if (event.impactSpeed > 1.5f) {
                audio_->PlayImpact(Clampf((event.impactSpeed - 1.5f) / 10.f, 0.f, 1.f));
            }
        }
    }
    if (b) bench_.contactSec += BenchSec(t, BenchClock::now());
}

void Game::UpdateRace(float dt) {
    if (phase_ == RacePhase::Countdown) {
        phaseTimer_ -= dt;
        // R-03：倒计时期间只判抢跳（20 Hz 节流对输入边沿不适用，见 Tick）。
        rules::Frame frame;
        BuildRuleFrame(true, std::max(phaseTimer_, 0.f), frame);
        rules_.Tick(frame);
        for (const rules::PenaltyEvent& ev : rules_.DrainEvents()) {
            statusText_ = LocalRacer().name + " " + rules::PenaltyKindName(ev.kind);
            statusTimer_ = 4.f;
        }
        if (phaseTimer_ <= 0.f) {
            phase_ = RacePhase::Racing;
            raceClock_ = 0.f;
            for (Racer& racer : racers_) racer.currentLapStart = 0.f;
            countdownThrottle_ = 0.f;
        }
        return;
    }
    if (phase_ == RacePhase::Finished) return;

    raceClock_ += dt;

    // 判罚状态机（主机/单机权威；物理只 Publish，这里 stage Drain）。内部按 20 Hz
    // 节流，所以 240 Hz 热路径上只多了一次结构体装配。
    {
        rules::Frame frame;
        BuildRuleFrame(false, 0.f, frame);
        rules_.Tick(frame);
        for (const rules::PenaltyEvent& ev : rules_.DrainEvents()) {
            const char* name = rules::PenaltyKindName(ev.kind);
            for (const Racer& racer : racers_) {
                if (racer.seat != ev.seat) continue;
                statusText_ = racer.name + "  " + name;
                break;
            }
            statusTimer_ = 3.5f;
            // 主机：把罚则广播给客户端（成绩只能来自主机，§5.4）。
            if (netRole_ == NetRole::Host && netSession_) {
                net::rc1::PenaltyPacket packet;
                packet.seat = static_cast<std::uint8_t>(std::clamp(ev.seat, 0, 255));
                packet.kind = static_cast<std::uint8_t>(ev.kind);
                packet.penalty = static_cast<std::uint8_t>(ev.kind);
                packet.lap = 0;
                packet.value = static_cast<std::uint16_t>(std::clamp(ev.value, 0.f, 65535.f));
                packet.step = rc1LocalStep_;
                netSession_->SendPenalty(packet);
            }
        }
    }

    for (Racer& racer : racers_) {
        const VehicleState& state = racer.vehicle.State();
        const float d = track_.ProjectDistance(state.transform.position, racer.lapDistance);

        if (racer.AdvanceTiming(track_, d)) {
            {
                const float lapTime = raceClock_ - racer.currentLapStart;
                // R-10/R-11：有效位来自本圈是否被标脏（cut / 黄旗超速 / 黄旗下开 DRS）；
                // bestLapTime 由 ring 里的有效圈给出（删除最佳圈后能回落到下一圈）。
                const rules::RuleSystem::LapOutcome outcome =
                    rules_.OnLapComplete(racer.seat, racer.lap, lapTime);
                racer.lastLapTime = lapTime;
                racer.bestLapTime = outcome.bestLapTime;
                racer.lapInvalid = !outcome.valid;
                racer.currentLapStart = raceClock_;
                if (netRole_ == NetRole::Host && netSession_) {
                    net::rc1::LapCompletePacket lapEvent;
                    lapEvent.seat = static_cast<std::uint8_t>(racer.seat);
                    lapEvent.lap = static_cast<std::uint8_t>(std::min(racer.lap, 255));
                    lapEvent.lapTimeMs = static_cast<std::uint32_t>(lapTime * 1000.f);
                    lapEvent.bestLapMs = static_cast<std::uint32_t>(racer.bestLapTime * 1000.f);
                    lapEvent.step = rc1LocalStep_;
                    lapEvent.invalid = outcome.valid ? 0 : 1;
                    netSession_->SendLapComplete(lapEvent);
                }
            }
            if (racer.lap >= totalLaps_) {
                racer.finished = true;
                // R-12：罚时在完赛这一刻只加一次（ApplyFinishPenalties 自己二次保险）。
                racer.raceTime = raceClock_ + rules_.ApplyFinishPenalties(racer.seat);
                if (netRole_ == NetRole::Host && netSession_) {
                    net::rc1::PlayerFinishedPacket fin;
                    fin.seat = static_cast<std::uint8_t>(racer.seat);
                    fin.position = static_cast<std::uint8_t>(std::clamp(racer.position, 1, 255));
                    fin.raceTimeMs = static_cast<std::uint32_t>(racer.raceTime * 1000.f);
                    fin.bestLapMs = static_cast<std::uint32_t>(racer.bestLapTime * 1000.f);
                    fin.step = rc1LocalStep_;
                    netSession_->SendPlayerFinished(fin);
                }
            }
        }
        // Off-track / flipped safety reset (simcade recovery). A car lying on
        // its roof or side has no wheel contact and would otherwise be stuck;
        // a car pinned against a wall with wheels spinning gets the same
        // treatment after a few seconds.
        const Vec3 carUp = TransformDirection(state.transform, Vec3{0.f, 1.f, 0.f});
        const bool fellOff = state.transform.position.y < -8.f;
        const bool stranded = carUp.y < 0.25f && state.speed < 3.f;
        const bool pinned = state.speed < 2.5f && racer.input.throttle > 0.5f;
        racer.stuckTimer = pinned ? racer.stuckTimer + dt : 0.f;
        if (fellOff || stranded || racer.stuckTimer > 4.f) {
            const bool wasPinned = racer.stuckTimer > 4.f;
            racer.stuckTimer = 0.f;
            // A wall pin usually leaves a pile of cars — respawn a little
            // ahead on the centerline so the pack clears itself.
            const float dd = d + (wasPinned ? 12.f : 0.f);
            const Vec3 fwd = track_.ForwardAt(dd);
            Transform pose{track_.PositionAt(dd) + Vec3{0.f, 1.f, 0.f},
                           Quat::FromAxisAngle(Vec3{0.f, 1.f, 0.f}, std::atan2(fwd.x, fwd.z))};
            racer.vehicle.Reset(pose);
            // 瞬移会让弧长跳变几百米：规则层必须知道这一段作废，否则每次自动
            // 重置都会被判成"切弯 50 m"（rules-v3 §4.4 最后一行）。
            rules_.NotifyReset(racer.seat);
            statusText_ = racer.name + " reset";
            statusTimer_ = 2.f;
        }
    }

    // Ranking.
    std::vector<size_t> order(racers_.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        const Racer& left = racers_[a];
        const Racer& right = racers_[b];
        if (left.finished != right.finished) return left.finished;
        if (left.finished) return left.raceTime < right.raceTime;
        return left.progress > right.progress;
    });
    for (size_t rank = 0; rank < order.size(); ++rank) {
        racers_[order[rank]].position = static_cast<int>(rank) + 1;
    }

    // Race end: offline ends when the player finishes; a LAN host waits until
    // every car is home (or ends it manually).
    bool allDone = true;
    for (const Racer& r : racers_) allDone = allDone && r.finished;
    if ((netRole_ == NetRole::Host) ? allDone : LocalRacer().finished) {
        phase_ = RacePhase::Finished;
        if (netRole_ == NetRole::Host && netSession_ && !netEndSent_) {
            netEndSent_ = true;
            net::rc1::RaceEndPacket results;
            results.step = rc1LocalStep_;
            for (const Racer& r : racers_) {
                net::rc1::RaceEndEntry entry;
                entry.seat = static_cast<std::uint8_t>(r.seat);
                entry.position = static_cast<std::uint8_t>(std::clamp(r.position, 1, 255));
                entry.finished = r.finished ? 1 : 0;
                entry.raceTimeMs = static_cast<std::uint32_t>(std::max(0.f, r.raceTime) * 1000.f);
                entry.bestLapMs = static_cast<std::uint32_t>(std::max(0.f, r.bestLapTime) * 1000.f);
                results.entries.push_back(entry);
            }
            netSession_->SendRaceEnd(results);
        }
    }
}

void Game::UpdateCamera(float dt) {
    if (racers_.empty()) return;
    UpdateCameraFrom(LocalRacer().vehicle.State(), dt);
}

void Game::UpdateCameraFrom(const VehicleState& state, float dt) {
    const Vec3 forward = TransformDirection(state.transform, Vec3{0.f, 0.f, 1.f});
    const Vec3 up{0.f, 1.f, 0.f};

    Vec3 desiredPos;
    Vec3 desiredTarget;
    switch (cameraMode_) {
        case 0:  // chase — aim above the car so it sits below screen centre
            desiredPos = state.transform.position - forward * 7.65f + up * 2.10f;
            desiredTarget = state.transform.position + forward * 8.f + up * 0.72f;
            break;
        case 1:  // far chase
            desiredPos = state.transform.position - forward * 15.f + up * 6.5f;
            desiredTarget = state.transform.position + forward * 4.f + up * 2.6f;
            break;
        case 2:  // eye point just ahead of the visor
        case 3: { // camera on roll hoop
            renderer_.SetCamera(MountedCamera(state.transform,
                seasonDrs_ ? CarAppearance::F1_2025 : CarAppearance::F1_2026, cameraMode_==2));
            return;
        }
        case 4:  // hood
            desiredPos = state.transform.position + forward * 1.2f + up * 1.1f;
            desiredTarget = desiredPos + forward * 20.f;
            break;
        default:  // orbit
        {
            const float angle = static_cast<float>(renderer_.TimeSeconds()) * 0.35f;
            desiredPos = state.transform.position +
                         Vec3{std::cos(angle) * 12.f, 5.5f, std::sin(angle) * 12.f};
            desiredTarget = state.transform.position;
            break;
        }
    }

    // Tight follow on the look target (a lagged target drops the car toward
    // the top of the frame while accelerating), looser on the camera itself.
    const float blend = (cameraSmooth_ <= 0.f) ? 1.f : Clampf(dt * 6.f, 0.f, 1.f);
    const float targetBlend = (cameraSmooth_ <= 0.f) ? 1.f : Clampf(dt * 12.f, 0.f, 1.f);
    cameraSmooth_ = 1.f;
    cameraPos_ += (desiredPos - cameraPos_) * blend;
    cameraTarget_ += (desiredTarget - cameraTarget_) * targetBlend;

    CameraDesc cam;
    cam.position = cameraPos_;
    cam.target = cameraTarget_;
    cam.up = up;
    // Narrow vertical FOV: the old 62+speed*0.12 fisheyed to 72 deg at racing
    // speed, shrinking the road ahead into the distance. Keep it tight and let
    // speed widen it only slightly so the sense of speed survives.
    cam.fovYDeg = (cameraMode_ == 0 ? 44.f : 50.f) + Clampf(state.speed * 0.03f, 0.f, 2.f);
    renderer_.SetCamera(cam);
}

namespace {

// 引擎只认识 HUD 真的会画叠层的三个阶段；菜单/设置/赛前/大厅在 RenderHUD 的
// 开头就已经各自返回了，落在这里的一律是 Other（不画叠层）。
hud::Phase ToHudPhase(RacePhase phase) {
    switch (phase) {
        case RacePhase::Countdown:
            return hud::Phase::Countdown;
        case RacePhase::Racing:
            return hud::Phase::Racing;
        case RacePhase::Finished:
            return hud::Phase::Finished;
        default:
            return hud::Phase::Other;
    }
}

}  // namespace

void Game::RenderHUD() {
    if (!HasScene()) {
        const float w = static_cast<float>(renderer_.ScreenWidth());
        const float h = static_cast<float>(renderer_.ScreenHeight());
        // Fully opaque. No race render target, sky or simulation dependency.
        renderer_.DrawRect2D(0, 0, w, h, {0.025f, .052f, .093f, 1.f});
        for (int i = 0; i < 128; ++i) {
            const float t = static_cast<float>(i) / 128.f;
            renderer_.DrawRect2D(0, h * t, w, h / 128.f + 1.f,
                                 {.032f, .083f + t * .046f, .15f + t * .066f, 1.f});
        }
        for (int i = 0; i < 5; ++i) {
            renderer_.DrawRect2D(0, h * .09f + i * 7, w * (.18f - i * .018f), 3,
                                 {.15f, .69f, .93f, 1.f});
        }
    }
    if (phase_ == RacePhase::Menu) {
        RenderMenu();
        return;
    }
    if (phase_ == RacePhase::Settings) {
        RenderSettings();
        return;
    }
    if (phase_ == RacePhase::RaceSetup) {
        RenderRaceSetup();
        return;
    }
    if (phase_ == RacePhase::Lan) {
        RenderLan();
        return;
    }
    if (racers_.empty()) return;

    // Race HUD fields: while the sim worker owns racers_, every sim-written
    // field (position, lap times, clocks, status line) comes from this
    // frame's snapshot taken in Update(); inline mode reads the live
    // members on this same thread.
    const bool snapHud = threadedSim_ && simWorker_.Running() && frameSnap_ &&
                         frameSnap_->valid && !frameSnap_->cars.empty();
    const CarPose* own = snapHud ? &SnapshotLocalCar(*frameSnap_) : nullptr;
    const VehicleState& state = own ? own->state : LocalRacer().vehicle.State();
    const std::array<float, 4>& partHealth =
        own ? own->partHealth : LocalRacer().vehicle.Aero().StateRef().partHealth;
    // Fitted features come from the car, not from the season globals: a car
    // without a system shows no readout for it (see VehicleCapability).
    const std::uint8_t capabilities =
        own ? own->params.capabilities : LocalRacer().vehicle.Params().capabilities;
    const int position = (netRole_ == NetRole::Client && netReadout_.valid)
                             ? static_cast<int>(netReadout_.position)
                             : (own ? own->position : LocalRacer().position);
    const int lap = (netRole_ == NetRole::Client && netReadout_.valid)
                        ? static_cast<int>(netReadout_.lap)
                        : (own ? own->lap : LocalRacer().lap);
    const float lastLapTime = own ? own->lastLapTime : LocalRacer().lastLapTime;
    const float bestLapTime = own ? own->bestLapTime : LocalRacer().bestLapTime;
    const float raceTime = own ? own->raceTime : LocalRacer().raceTime;
    const float raceClock = snapHud ? frameSnap_->raceClock : raceClock_;
    const float phaseTimer = snapHud ? frameSnap_->phaseTimer : phaseTimer_;
    const float statusTimer = snapHud ? frameSnap_->statusTimer : statusTimer_;
    const std::string& statusText = snapHud ? frameSnap_->statusText : statusText_;
    const int carCount =
        snapHud ? static_cast<int>(frameSnap_->cars.size()) : static_cast<int>(racers_.size());

    const float w = static_cast<float>(renderer_.ScreenWidth());
    const float h = static_cast<float>(renderer_.ScreenHeight());

    // 绘制顺序：判罚告警先画，随后是四个边缘面板，最后是阶段叠层。
    // 面板贴在边缘，告警压在画面上部/中部，两者互不遮挡。
    char buffer[128];

    // ---- 判罚 HUD（docs/rules-v3.md P0「HUD」组）--------------------------------
    // 成绩类只显示规则层的结论（主机权威的东西不许 HUD 自己再算一遍）。
    // 视图在这里取一次：计时栏要用 lapDirty / penaltyMs，下面的告警叠层也要用，
    // 同一份判据不写两遍。
    rules::CarRuleState view = rules_.Car(LocalSeat());
    {
        if (snapHud && LocalSeat() >= 0 &&
            LocalSeat() < static_cast<int>(frameSnap_->rules.size())) {
            const RaceSnapshot::RuleView& rv = frameSnap_->rules[static_cast<size_t>(LocalSeat())];
            view.lapDirty = rv.lapInvalid;
            view.offTrackNow = rv.offTrack;
            view.penaltyMs = rv.penaltyMs;
            view.drive = static_cast<rules::DriveState>(rv.driveState);
            view.driveLapsLeft = rv.driveLapsLeft;
            view.disqualified = rv.disqualified;
            view.blueFlag = rv.blueFlag;
            view.inYellowSector = rv.inYellowSector;
            for (int i = 0; i < 4; ++i) {
                view.wheelOut[i] = (rv.wheelOut & (1u << i)) != 0;
            }
        }
        // R-10 的无效圈标记与 R-12 的罚时都并进了左上计时栏（LAST 行尾的 INV /
        // 底行的 PENALTY），不再各占一行、也不再和名次板抢位置。
        // R-01：四轮出界指示（哪个轮子在外就点亮哪个）
        if (view.offTrackNow) {
            renderer_.DrawText2D("OFF TRACK", w * 0.5f - 60.f, h * 0.5f + 90.f, 30, Color::Red());
            static const char* kWheelNames[4] = {"FL", "FR", "RL", "RR"};
            for (int i = 0; i < 4; ++i) {
                const float x = w * 0.5f - 60.f + static_cast<float>(i) * 34.f;
                renderer_.DrawText2D(kWheelNames[i], x, h * 0.5f + 126.f, 18,
                                     view.wheelOut[i] ? Color::Red() : Color::DarkGray());
            }
        }
        // R-04：维修区限速（判定读浮点 speedKmh，这里只做显示）
        if (own != nullptr && view.pitEpisodeOpen) {
            std::snprintf(buffer, sizeof(buffer), "PIT %.0f / %.0f", own->state.speedKmh,
                          static_cast<double>(ruleLimits_.pitSpeedKmh));
            renderer_.DrawText2D(buffer, w - 260.f, h - 160.f, 22,
                                 own->state.speedKmh > ruleLimits_.pitSpeedKmh ? Color::Red()
                                                                              : Color::White());
        }
        // R-13：drive-through 待服 / 服务中
        if (view.drive == rules::DriveState::Pending) {
            std::snprintf(buffer, sizeof(buffer), "DRIVE-THROUGH PENDING — %d LAPS",
                          std::max(view.driveLapsLeft, 0));
            renderer_.DrawText2D(buffer, w * 0.5f - 150.f, h * 0.5f + 60.f, 22, Color::Orange());
        } else if (view.drive == rules::DriveState::Serving) {
            renderer_.DrawText2D("DRIVE-THROUGH SERVING", w * 0.5f - 140.f, h * 0.5f + 60.f, 22,
                                 Color::Orange());
        }
        // R-14：DSQ
        if (view.disqualified) {
            renderer_.DrawText2D("DISQUALIFIED", w * 0.5f - 110.f, h * 0.5f + 30.f, 30,
                                 Color::Red());
        }
        // R-07 黄旗 / R-08 蓝旗
        const std::uint16_t yellow = snapHud ? frameSnap_->yellowMask : rules_.YellowMask();
        if (yellow != 0) {
            renderer_.DrawRect2D(w * 0.5f - 200.f, 8.f, 400.f, 26.f,
                                 Color{0.85f, 0.75f, 0.05f, 0.85f});
            renderer_.DrawText2D("YELLOW FLAG", w * 0.5f - 60.f, 12.f, 20, Color{0.f, 0.f, 0.f, 1.f});
        }
        if (view.blueFlag) {
            renderer_.DrawText2D("BLUE FLAG — LET THROUGH", w - 330.f, 96.f, 20, Color::Blue());
        }
    }

    // ---- 装配 HUD 模型 ---------------------------------------------------------
    // 从这里往下只画 hud，不再单独取数：面板与叠层看到的是同一帧的同一份值。
    hud::Model model;
    model.w = w;
    model.h = h;
    model.position = position;
    model.carCount = carCount;
    model.lap = std::min(lap + 1, totalLaps_);   // 显示"正在跑第几圈"
    model.totalLaps = totalLaps_;
    const float lapStart = own ? own->currentLapStart : LocalRacer().currentLapStart;
    model.lapClock = std::max(0.f, raceClock - lapStart);
    model.lastLapTime = lastLapTime;
    model.bestLapTime = bestLapTime;
    model.totalTime = raceTime > 0.f ? raceTime : raceClock;
    model.raceClock = raceClock;
    model.lastLapInvalid = view.lapDirty;
    model.penaltySeconds = view.penaltyMs / 1000.f;

    const VehicleParams& hudParams = own ? own->params : LocalRacer().vehicle.Params();
    model.speedKmh = state.speedKmh;
    model.rpm = state.rpm;
    model.gear = state.gear;
    // 转速刻度来自这台车的引擎参数：满量程 = 红线，琥珀起点 = 峰值扭矩转速，
    // 红区起点 = 升挡转速（不再写死 12500）。
    model.rpmScale = hudParams.engine.redlineRpm > 0.f ? hudParams.engine.redlineRpm : 12500.f;
    model.rpmAmber = hudParams.engine.peakRpm;
    model.rpmRed = hudParams.gearbox.shiftUpRpm;
    model.hasErs = HasCapability(capabilities, VehicleCapability::Ers);
    model.ersCharge = state.ersCharge;
    model.ersDeploying = state.ersDeploying;
    for (int i = 0; i < 4; ++i) {
        model.tireWear[static_cast<std::size_t>(i)] = state.wheels[i].wear;
        model.partHealth[static_cast<std::size_t>(i)] = partHealth[static_cast<std::size_t>(i)];
    }
    model.showDrs = seasonDrs_;
    model.drsActive = state.drsActive;
    model.drsAvailable = state.drsAvailable;
    model.showAero = seasonAero_;
    model.wingX = state.wingMode == WingMode::XMode;

    // 名次板：名次/车手名/进展都来自同一帧快照（inline 时来自活对象）。
    // 差距用的是"这场比赛已经过去多久"，不是 raceTime —— 后者只在过终点时
    // 才写一次，没完赛的车读到的会是 0。
    model.rivals.reserve(static_cast<std::size_t>(carCount));
    for (int i = 0; i < carCount; ++i) {
        hud::Rival rival;
        if (snapHud) {
            const CarPose& car = frameSnap_->cars[static_cast<std::size_t>(i)];
            rival.name = car.name;
            rival.worldPosition = car.state.transform.position;
            rival.lap = car.lap;
            rival.position = car.position;
            rival.progress = car.progress;
            rival.raceTime = car.raceTime > 0.f ? car.raceTime : raceClock;
            rival.bestLapTime = car.bestLapTime;
            rival.isPlayer = car.isPlayer;
        } else {
            const Racer& racer = racers_[static_cast<std::size_t>(i)];
            rival.name = racer.name;
            rival.worldPosition = racer.vehicle.State().transform.position;
            rival.lap = racer.lap;
            rival.position = racer.position;
            rival.progress = racer.progress;
            rival.raceTime = racer.raceTime > 0.f ? racer.raceTime : raceClock;
            rival.bestLapTime = racer.bestLapTime;
            rival.isPlayer = racer.isPlayer;
        }
        rival.arcFrac = Clampf(rival.progress - static_cast<float>(rival.lap), 0.f, 1.f);
        rival.grid = i;   // 车是按格位顺序生成的（seat == 格位）
        model.rivals.push_back(std::move(rival));
    }
    // stable_sort：发车前所有车的位置都还是 1，稳定排序会保持格位顺序，
    // 名次板于是显示"发车格位"而不是四行 P1。
    std::stable_sort(model.rivals.begin(), model.rivals.end(),
                     [](const hud::Rival& a, const hud::Rival& b) {
                         return a.position < b.position;
                     });
    for (const hud::Rival& rival : model.rivals) {
        if (rival.isPlayer) model.playerArcFrac = rival.arcFrac;
    }

    // 小地图轮廓：按弧长等距采中线（Track::PositionAt 是唯一真源，不引入
    // 新数据格式）。320 段在 214 px 的框里每段 ≲ 1.5 px。
    const float trackLength = track_.TotalLength();
    if (trackLength > 1.f) {
        constexpr int kMapSamples = 320;
        model.outline.resize(static_cast<std::size_t>(kMapSamples));
        for (int i = 0; i < kMapSamples; ++i) {
            model.outline[static_cast<std::size_t>(i)] = track_.PositionAt(
                track_.LapLine() + trackLength * static_cast<float>(i) / static_cast<float>(kMapSamples));
        }
    }

    const RacePhase hudPhase = snapHud ? frameSnap_->phase : phase_.load();
    model.phase = ToHudPhase(hudPhase);
    model.phaseTimer = snapHud ? frameSnap_->phaseTimer : phaseTimer_;
    // 名次只有在开赛后才是真的（UpdateRace 每帧重排）；发车前用格位。
    model.ranked = hudPhase == RacePhase::Racing || hudPhase == RacePhase::Finished;

    // 面板与阶段叠层由引擎画：顺序固定在 hud::Draw 里，这里只把这一帧的数据
    // 交出去。左下角（胎耗 / 部件健康 / ERS）与右上角（DRS / 尾翼）也在里头。
    hud::Draw(renderer_, model);

    if (statusTimer > 0.f && !statusText.empty()) {
        const float statusW = renderer_.MeasureText2D(statusText, 20).x;
        hud::TextOutlined(renderer_, statusText, w * 0.5f - statusW * 0.5f, h - 64.f, 20,
                          Color::Orange());
    }

    // Help line lists only the keys the car actually wires up. 放在底边正中：
    // 左下有车况面板、右下有转速条，正中是唯一空着的一条。
    std::string help = "W/S THROTTLE-BRAKE   A/D STEER";
    if (HasCapability(capabilities, VehicleCapability::Drs)) help += "   F DRS";
    if (HasCapability(capabilities, VehicleCapability::ActiveAero)) help += "   V WING";
    if (HasCapability(capabilities, VehicleCapability::Overtake)) help += "   SHIFT OVERTAKE";
    help += "   C CAMERA   ESC MENU";
    hud::TextCenter(renderer_, help, w * 0.5f, h - 23.f, 14, hud::kDim);
}

// ---------------------------------------------------------------- screens ---
//
// Every menu below is data for rush.engine.ui: the game names the rows and
// their ids, the engine owns focus, digit/text editing and drawing, and the
// dispatchers react to the UiAction that comes back (by id, never by row
// index — a dynamic list makes indices move).

namespace {

// The engine keeps cursor in range, but a discovered list can shrink under it.
const UiWidget* FocusedRow(const UiScreen& screen) {
    const int c = screen.cursor;
    if (c < 0 || c >= static_cast<int>(screen.widgets.size())) return nullptr;
    return &screen.widgets[static_cast<std::size_t>(c)];
}

}  // namespace

void Game::SyncUiPhase() {
    const RacePhase ph = phase_;
    if (ph == uiPhase_) return;
    uiPhase_ = ph;
    OpenPhaseScreen(ph);
}

void Game::OpenPhaseScreen(RacePhase phase) {
    switch (phase) {
        case RacePhase::Menu:
            BuildMenuScreen();
            UiController::ResetFocus(screens_.menu);
            break;
        case RacePhase::Settings:
            BuildSettingsScreen();
            UiController::ResetFocus(screens_.settings);
            break;
        case RacePhase::RaceSetup:
            BuildRaceSetupScreen();
            UiController::ResetFocus(screens_.raceSetup);
            break;
        case RacePhase::Lan:
            BuildLanScreens();
            lanScreensStale_ = true;
            break;
        default:
            break;   // race phases draw the HUD, not a control screen
    }
}

// ------------------------------------------------------------ main menu -----

void Game::BuildMenuScreen() {
    if (!screens_.menu.widgets.empty()) return;
    const float w = static_cast<float>(renderer_.ScreenWidth());
    const float h = static_cast<float>(renderer_.ScreenHeight());
    UiScreen& s = screens_.menu;
    s.title = "PACEBORNE";
    s.titleSize = 68;
    s.x = w * 0.5f - 165.f;
    s.y = h * 0.24f;
    s.rowStartY = h * 0.40f;
    s.rowHeight = 54.f;
    s.hint = "W/S SELECT    ENTER CONFIRM    CLICK SELECT";
    // Row order is asserted by --drive-test: 0 race, 1 settings, quit last.
    s.widgets = {
        {.kind = UiKind::Label, .label = "OPEN F1 SIM", .size = 20},
        {.kind = UiKind::Button, .id = "start", .label = "START RACE", .size = 28},
        {.kind = UiKind::Button, .id = "settings", .label = "SETTINGS", .size = 28},
        {.kind = UiKind::Button, .id = "lan", .label = "LAN RACE", .size = 28},
        {.kind = UiKind::Button, .id = "quit", .label = "QUIT", .size = 28},
    };
}

void Game::UpdateMenu() {
    if (audio_ && (rawInput_.menuUp || rawInput_.menuDown || rawInput_.menuSelect)) {
        audio_->PlayUIClick();
    }
    BuildMenuScreen();
    const UiAction action = ui_.Update(screens_.menu, rawInput_, &renderer_);
    if (action.kind != UiActionKind::Activate) return;
    if (action.id == "start") {
        // START RACE opens the pre-race setup, not the race itself.
        phase_ = RacePhase::RaceSetup;
    } else if (action.id == "settings") {
        phase_ = RacePhase::Settings;
    } else if (action.id == "lan") {
        EnterLan();
    } else if (action.id == "quit") {
        wantsQuit_ = true;
    }
    // ESC is inert here on purpose: quitting must go through the QUIT item
    // only. Acting on menuBack also ate the same keypress that just brought
    // the player back from a race ("ESC exits the app instead of the menu").
}

void Game::RenderMenu() {
    BuildMenuScreen();
    ui_.Draw(screens_.menu, renderer_);
    // 车模是 CC BY 4.0，授权要求游戏内有署名（长期链接放 CREDITS.txt，
    // 不在 HUD 上塞 URL）。
    const std::string credit = "CAR MODELS: GRANTY231, NIMAXO (CC BY 4.0) - SEE CREDITS.TXT";
    const float creditW = renderer_.MeasureText2D(credit, 13).x;
    renderer_.DrawText2D(credit, (static_cast<float>(renderer_.ScreenWidth()) - creditW) * 0.5f,
                         static_cast<float>(renderer_.ScreenHeight()) - 22.f, 13, hud::kDim);
}

// -------------------------------------------------------------- settings ----

void Game::BuildSettingsScreen() {
    if (!screens_.settings.widgets.empty()) return;
    const float w = static_cast<float>(renderer_.ScreenWidth());
    const float h = static_cast<float>(renderer_.ScreenHeight());
    UiScreen& s = screens_.settings;
    // The row height shrinks so the list fits 720p.
    const float top = h * 0.17f;
    const float rowH = std::clamp((h - top - 90.f) / kSettingsRowCount, 26.f, 46.f);
    const int fontSize = rowH > 38.f ? 22 : 17;
    s.title = "SETTINGS";
    s.titleSize = 42;
    s.x = w * 0.5f - 280.f;   // one column for the title and the rows
    s.y = h * 0.08f;
    s.rowStartY = top;
    s.rowHeight = rowH;
    s.valueColumnX = 560.f;
    s.hint = "A/D OR WHEEL CHANGE    RIGHT CLICK / ESC BACK";

    struct RowDef {
        const char* id;
        const char* label;
    };
    static constexpr RowDef kDefs[kSettingsRowCount] = {
        {"season", "SEASON"},
        {"drs", "DRS"},
        {"aero", "ACTIVE AERO"},
        {"overtake", "OVERTAKE"},
        {"abs", "ABS"},
        {"tc", "TRACTION CTRL"},
        {"esc", "STABILITY CTRL"},
        {"steer", "STEER ASSIST"},
        {"display", "DISPLAY MODE"},
        {"resolution", "RESOLUTION"},
        {"quality", "QUALITY"},
        {"fps", "FPS LIMIT"},
        {"physics_hz", "PHYSICS RATE"},

        {"volume", "SOUND VOLUME"},
        {"audio_backend", "AUDIO BACKEND"},
        {"back", "BACK"},
    };
    s.widgets.reserve(kSettingsRowCount);
    for (int i = 0; i < kSettingsRowCount; ++i) {
        UiWidget& row = s.widgets.emplace_back();
        row.size = fontSize;
        row.id = kDefs[i].id;
        row.label = kDefs[i].label;
        row.kind = (i == kSettingsRowCount - 1) ? UiKind::Button : UiKind::Value;
    }
}

void Game::RefreshSettingsValues() {
    const int physicsHz = static_cast<int>(1.f / fixedDt_ + 0.5f);
    char resBuffer[32];
    std::snprintf(resBuffer, sizeof(resBuffer), "%dx%d", video_.width, video_.height);
    // Season preset display: named presets, or CUSTOM once a feature gate was
    // flipped individually.
    const std::string preset = config_.GetString("season", "preset", "2025");
    const std::string seasonName = preset == "2026"   ? "2026"
                                   : preset == "2025" ? "2025"
                                                      : "CUSTOM";
    const std::string values[kSettingsRowCount] = {
        seasonName,
        seasonDrs_ ? "ON" : "OFF",
        seasonAero_ ? "ON" : "OFF",
        seasonOverride_ ? "ON" : "OFF",
        AssistLevelName(ParseAssistLevel(config_, "abs", DefaultAssistLevel("abs"))),
        AssistLevelName(ParseAssistLevel(config_, "tc", DefaultAssistLevel("tc"))),
        AssistLevelName(ParseAssistLevel(config_, "esc", DefaultAssistLevel("esc"))),
        AssistLevelName(ParseAssistLevel(config_, "steer", DefaultAssistLevel("steer"))),
        video_.borderlessFullscreen ? "BORDERLESS" : "WINDOWED",
        resBuffer,
        video_.shadows ? "HIGH" : "LOW",
        video_.fpsLimit > 0 ? std::to_string(video_.fpsLimit) : "UNCAPPED",
        std::to_string(physicsHz) + " HZ",
        std::to_string(config_.GetInt("audio", "volume", 80)),
        MapDisplayName(config_.GetString("audio", "backend", "auto")),
        "",
    };
    for (int i = 0; i < kSettingsRowCount; ++i) {
        screens_.settings.widgets[static_cast<std::size_t>(i)].value = values[i];
    }
}

void Game::UpdateSettings() {
    if (audio_ && (rawInput_.menuUp || rawInput_.menuDown || rawInput_.menuLeft ||
                   rawInput_.menuRight || rawInput_.menuSelect)) {
        audio_->PlayUIClick();
    }
    BuildSettingsScreen();
    const UiAction action = ui_.Update(screens_.settings, rawInput_, &renderer_);

    const auto backToMenu = [this]() {
        config_.Save(DataPath("config.rushconf"));
        phase_ = RacePhase::Menu;
    };
    if (action.kind == UiActionKind::Back) {
        backToMenu();
        return;
    }
    if (action.kind == UiActionKind::Activate) {
        if (action.id == "back") backToMenu();
        return;
    }

    std::string id = action.id;
    int step = 0;
    if (action.kind == UiActionKind::AdjustLeft) {
        step = -1;
    } else if (action.kind == UiActionKind::AdjustRight) {
        step = 1;
    } else if (action.kind == UiActionKind::None && rawInput_.menuSelect) {
        // Enter has always flipped the focused row in place. The engine only
        // reports Left/Right on Value rows, so an unused Enter is passed on as
        // a zero step, which the row handlers read as "toggle".
        const UiWidget* row = FocusedRow(screens_.settings);
        if (row == nullptr || row->kind != UiKind::Value) return;
        id = row->id;
    } else {
        return;
    }
    ApplySettingStep(id, step);
    RefreshSettingsValues();
}

void Game::ApplySettingStep(const std::string& id, int step) {
    if (id == "season") {
        // SEASON preset: classic (DRS) <-> 2026 (aero + override).
        // Writing a preset rewrites the three feature toggles with it.
        const std::string preset = config_.GetString("season", "preset", "2025");
        int idx = (preset == "2026") ? 1 : 0;  // custom -> classic
        idx = CyclePreset(idx, 2, step);
        const bool is2026 = (idx == 1);
        config_.SetString("season", "preset", is2026 ? "2026" : "2025");
        config_.SetString("season", "drs", is2026 ? "0" : "1");
        config_.SetString("season", "active_aero", is2026 ? "1" : "0");
        config_.SetString("season", "overtake", is2026 ? "1" : "0");
        seasonDrs_ = !is2026;
        seasonAero_ = is2026;
        seasonOverride_ = is2026;
        return;
    }
    if (id == "drs" || id == "aero" || id == "overtake") {
        // Per-feature toggles. Flipping one marks the preset CUSTOM — the
        // three systems may then mix, but only deliberately.
        static const char* kSeasonKeys[3] = {"drs", "active_aero", "overtake"};
        bool* gates[3] = {&seasonDrs_, &seasonAero_, &seasonOverride_};
        const int i = (id == "drs") ? 0 : (id == "aero" ? 1 : 2);
        const bool value = (step != 0) ? (step > 0) : !*gates[i];
        *gates[i] = value;
        config_.SetString("season", kSeasonKeys[i], value ? "1" : "0");
        config_.SetString("season", "preset", "custom");
        return;
    }
    if (id == "abs" || id == "tc" || id == "esc" || id == "steer") {
        const char* key = id.c_str();
        int level = static_cast<int>(ParseAssistLevel(config_, key, DefaultAssistLevel(key)));
        level = CyclePreset(level, 3, step);
        SaveAssistLevel(config_, key, static_cast<AssistLevel>(level));
        return;
    }
    if (id == "display") {
        video_.borderlessFullscreen = (step != 0) ? (step > 0) : !video_.borderlessFullscreen;
        config_.SetString("video", "mode", video_.borderlessFullscreen ? "borderless" : "windowed");
        renderer_.ApplyVideo(video_);
        return;
    }
    if (id == "resolution") {
        int idx = 0;
        for (int i = 0; i < kResPresetCount; ++i) {
            if (kResPresets[i].width == video_.width && kResPresets[i].height == video_.height) {
                idx = i;
            }
        }
        idx = CyclePreset(idx, kResPresetCount, step);
        video_.width = kResPresets[idx].width;
        video_.height = kResPresets[idx].height;
        config_.SetString("video", "width", std::to_string(video_.width));
        config_.SetString("video", "height", std::to_string(video_.height));
        renderer_.ApplyVideo(video_);
        return;
    }
    if (id == "quality") {
        video_.shadows = (step != 0) ? (step > 0) : !video_.shadows;
        config_.SetString("video", "quality", video_.shadows ? "high" : "low");
        renderer_.ApplyVideo(video_);
        return;
    }
    if (id == "fps") {
        int idx = 0;
        for (int i = 0; i < kFpsPresetCount; ++i) {
            if (kFpsPresets[i] == video_.fpsLimit) idx = i;
        }
        idx = CyclePreset(idx, kFpsPresetCount, step);
        video_.fpsLimit = kFpsPresets[idx];
        config_.SetString("video", "fps_limit", std::to_string(video_.fpsLimit));
        renderer_.ApplyVideo(video_);
        return;
    }
    if (id == "physics_hz") {
        const int hz = static_cast<int>(1.f / fixedDt_ + 0.5f);
        int idx = 1;
        for (int i = 0; i < kPhysicsPresetCount; ++i) {
            if (kPhysicsPresets[i] == hz) idx = i;
        }
        idx = CyclePreset(idx, kPhysicsPresetCount, step);
        fixedDt_ = 1.f / static_cast<float>(kPhysicsPresets[idx]);
        config_.SetString("physics", "hz", std::to_string(kPhysicsPresets[idx]));
        return;
    }
    if (id == "volume") {
        const int delta = (step != 0) ? (step > 0 ? 20 : -20) : 20;
        const int volume = std::clamp(config_.GetInt("audio", "volume", 80) + delta, 0, 100);
        config_.SetString("audio", "volume", std::to_string(volume));
        if (audio_) audio_->SetMasterVolume(volume / 100.f);
        return;
    }
    if (id == "audio_backend") {
        // Names must exist in MiniaudioAudio's ParseBackend table.
#if defined(_WIN32)
        static const char* kAudioBackends[] = {"auto", "wasapi", "directsound", "winmm"};
#else
        static const char* kAudioBackends[] = {"auto", "alsa", "pulse"};
#endif
        constexpr int kCount = static_cast<int>(sizeof(kAudioBackends) / sizeof(kAudioBackends[0]));
        const std::string current = config_.GetString("audio", "backend", "auto");
        int idx = 0;
        for (int i = 0; i < kCount; ++i) {
            if (current == kAudioBackends[i]) idx = i;
        }
        idx = CyclePreset(idx, kCount, step);
        config_.SetString("audio", "backend", kAudioBackends[idx]);
        if (audio_) audio_->SetBackend(kAudioBackends[idx]);
    }
}

void Game::RenderSettings() {
    BuildSettingsScreen();
    RefreshSettingsValues();
    ui_.Draw(screens_.settings, renderer_);
}

// ------------------------------------------------------------ race setup ----

void Game::BuildRaceSetupScreen() {
    if (!screens_.raceSetup.widgets.empty()) return;
    const float w = static_cast<float>(renderer_.ScreenWidth());
    const float h = static_cast<float>(renderer_.ScreenHeight());
    UiScreen& s = screens_.raceSetup;
    const float top = h * 0.32f;
    const float rowH = std::clamp((h - top - 110.f) / kRaceSetupRowCount, 34.f, 52.f);
    const int fontSize = rowH > 42.f ? 24 : 20;
    s.title = "RACE SETUP";
    s.titleSize = 42;
    s.x = w * 0.5f - 280.f;
    s.y = h * 0.18f;
    s.rowStartY = top;
    s.rowHeight = rowH;
    s.valueColumnX = 560.f;
    s.hint = "A/D OR WHEEL CHANGE    CLICK SELECT    ESC BACK";

    struct RowDef {
        const char* id;
        const char* label;
        UiKind kind;
    };
    static constexpr RowDef kDefs[kRaceSetupRowCount] = {
        {"circuit", "CIRCUIT", UiKind::Value},
        {"laps", "LAPS", UiKind::Value},
        {"cars", "CARS", UiKind::Value},
        {"damage", "DAMAGE", UiKind::Value},
        {"start", "START RACE", UiKind::Button},
        {"back", "BACK", UiKind::Button},
    };
    s.widgets.reserve(kRaceSetupRowCount);
    for (int i = 0; i < kRaceSetupRowCount; ++i) {
        UiWidget& row = s.widgets.emplace_back();
        row.size = fontSize;
        row.id = kDefs[i].id;
        row.label = kDefs[i].label;
        row.kind = kDefs[i].kind;
    }
}

void Game::RefreshRaceSetupValues() {
    if (screens_.raceSetup.widgets.empty()) return;
    std::vector<UiWidget>& rows = screens_.raceSetup.widgets;
    rows[0].value = MapDisplayName(mapName_);
    rows[1].value = std::to_string(totalLaps_);
    rows[2].value = std::to_string(config_.GetInt("race", "cars", 4));
    rows[3].value = config_.GetBool("race", "damage", true) ? "ON" : "OFF";
}

void Game::UpdateRaceSetup() {
    if (loadThread_.joinable()) return;

    if (audio_ && (rawInput_.menuUp || rawInput_.menuDown || rawInput_.menuLeft ||
                   rawInput_.menuRight || rawInput_.menuSelect)) {
        audio_->PlayUIClick();
    }
    BuildRaceSetupScreen();
    const UiAction action = ui_.Update(screens_.raceSetup, rawInput_, &renderer_);

    const auto backToMenu = [this]() {
        config_.Save(DataPath("config.rushconf"));
        phase_ = RacePhase::Menu;
    };
    if (action.kind == UiActionKind::Back) {
        backToMenu();
        return;
    }
    if (action.kind == UiActionKind::Activate) {
        if (action.id == "start") {
            config_.Save(DataPath("config.rushconf"));
            if (threadedSim_) {
                BeginRaceLoad();  // menu keeps rendering; PollRaceLoad swaps in
            } else {
                StartRace();  // inline / drive-test / WASM: deterministic
            }
        } else if (action.id == "back") {
            backToMenu();
        }
        return;
    }

    std::string id = action.id;
    int step = 0;
    if (action.kind == UiActionKind::AdjustLeft) {
        step = -1;
    } else if (action.kind == UiActionKind::AdjustRight) {
        step = 1;
    } else if (action.kind == UiActionKind::None && rawInput_.menuSelect) {
        // Enter on a value row steps it forward (the rows did this before the
        // engine owned the input); a zero step keeps that meaning.
        const UiWidget* row = FocusedRow(screens_.raceSetup);
        if (row == nullptr || row->kind != UiKind::Value) return;
        id = row->id;
    } else {
        return;
    }
    ApplyRaceSetupStep(id, step);
    RefreshRaceSetupValues();
}

void Game::ApplyRaceSetupStep(const std::string& id, int step) {
    if (id == "circuit") {
        const int count = static_cast<int>(mapList_.size());
        int idx = 0;
        for (int i = 0; i < count; ++i) {
            if (mapList_[static_cast<std::size_t>(i)] == mapName_) idx = i;
        }
        idx = CyclePreset(idx, count, step);
        mapName_ = mapList_[static_cast<std::size_t>(idx)];
        config_.SetString("race", "map", mapName_);
        return;
    }
    if (id == "laps") {
        totalLaps_ = std::clamp(totalLaps_ + (step != 0 ? step : 1), 1, 20);
        config_.SetString("race", "laps", std::to_string(totalLaps_));
        return;
    }
    if (id == "cars") {
        const int cars = std::clamp(config_.GetInt("race", "cars", 4) + (step != 0 ? step : 1), 1, 120);
        config_.SetString("race", "cars", std::to_string(cars));
        return;
    }
    if (id == "damage") {
        const bool value =
            (step != 0) ? (step > 0) : !config_.GetBool("race", "damage", true);
        config_.SetString("race", "damage", value ? "true" : "false");
    }
}

void Game::RenderRaceSetup() {
    const float w = static_cast<float>(renderer_.ScreenWidth());
    const float h = static_cast<float>(renderer_.ScreenHeight());
    if (loadThread_.joinable()) {
        const auto center = [&](const std::string& text, float y, int size, Color color) {
            const float width = renderer_.MeasureText2D(text, size).x;
            renderer_.DrawText2D(text, (w - width) * .5f, y, size, color);
        };
        const Color cyan{.26f, .83f, 1.f, 1.f};
        const float width = std::min(560.f, w * .78f);
        const float x = (w - width) * .5f;
        const float y = h * .56f;
        center("PACEBORNE    /    FORMULA", h * .23f, 19, cyan);
        center(MapDisplayName(mapName_), h * .35f, w < 900 ? 30 : 44, Color::White());
        const char* stage = "";
        switch (loadStage_.load()) {
            case LoadStage::Track: stage = "READING CIRCUIT"; break;
            case LoadStage::Physics: stage = "BUILDING TRACK SURFACE"; break;
            case LoadStage::Grid: stage = "PREPARING GRID"; break;
            case LoadStage::Geometry: stage = "LOADING SCENERY"; break;
            case LoadStage::Car: stage = "LOADING CAR"; break;
        }
        center(loadCancelled_ ? "CANCELLING" : stage, y - 34.f, 18, hud::kDim);
        renderer_.DrawRect2D(x, y, width, 5.f, {.12f, .22f, .32f, 1.f});
        // Indeterminate sweep tracks wall time, never an invented percentage.
        const float pulse = .5f - .5f * std::cos(5.0 * renderer_.TimeSeconds());
        renderer_.DrawRect2D(x + pulse * width * .82f, y, width * .18f, 5.f, cyan);
        center(std::to_string(totalLaps_) + (totalLaps_ == 1 ? " LAP" : " LAPS") +
               "    /    " + std::to_string(loadingCars_) + " CARS",
               y + 24.f, 18, Color::White());
        if (!loadCancelled_) center("ESC / RIGHT CLICK TO CANCEL", h * .87f, 16, hud::kDim);
        return;
    }

    BuildRaceSetupScreen();
    RefreshRaceSetupValues();
    ui_.Draw(screens_.raceSetup, renderer_);
    if (loadFailed_) {
        const std::string error = "CIRCUIT LOAD FAILED  /  SELECT ANOTHER CIRCUIT OR RETRY";
        renderer_.DrawText2D(error, (w - renderer_.MeasureText2D(error, 16).x) * .5f,
                             h * .075f, 16, Color::Orange());
    }
}
}  // namespace apex
