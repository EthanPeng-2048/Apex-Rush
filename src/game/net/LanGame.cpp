// LAN mode: room UI, session plumbing and the client/host race paths.
//
// Game.h declares these; keeping the definitions here stops Game.cpp from
// growing a second personality. See docs/online/architecture.md.

#include "game/Game.h"

#include "net/roster.h"
#include "net/rc1/scoring.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>

namespace apex {
namespace {

constexpr std::uint64_t kQueryIntervalMs = 1000;

std::uint64_t NowMs() {
    using clock = std::chrono::steady_clock;
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(clock::now().time_since_epoch())
            .count());
}

std::uint32_t Fnv1a(const void* data, std::size_t size, std::uint32_t seed = 2166136261u) {
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    std::uint32_t h = seed;
    for (std::size_t i = 0; i < size; ++i) {
        h ^= bytes[i];
        h *= 16777619u;
    }
    return h;
}

// Build signature: catches "same map, different physics constants" pairs.
// The digest is value-only (engine-side ParamsDigest); hashing the raw struct
// here also covered its uninitialised tail padding, which let two machines
// running the same exe disagree on the signature.
std::uint32_t BuildSignature() {
    return ParamsDigest(VehicleParams{}, Fnv1a("apex-rush-lan-v1", 16));
}

std::uint32_t HashMapFile(const std::string& mapName) {
    const std::string path = DataPath("assets/maps/" + mapName + ".rushmap");
    std::ifstream in(path, std::ios::binary);
    // No map on this machine = hash 0 (docs/online/protocol.md): the host
    // rejects it with MAP MISSING OR DIFFERENT instead of admitting a car onto
    // a track it cannot build.
    if (!in) return 0;
    std::uint32_t h = 2166136261u;
    char buf[4096];
    while (in.read(buf, sizeof(buf)) || in.gcount() > 0) {
        h = Fnv1a(buf, static_cast<std::size_t>(in.gcount()), h);
        if (!in) break;
    }
    return h;
}

const char* RejectText(net::RejectReason reason) {
    switch (reason) {
        case net::RejectReason::ProtocolMismatch:
            return "VERSION MISMATCH";
        case net::RejectReason::BuildMismatch:
            return "GAME BUILD MISMATCH";
        case net::RejectReason::MapMismatch:
            return "MAP MISSING OR DIFFERENT";
        case net::RejectReason::RoomFull:
            return "ROOM IS FULL";
        case net::RejectReason::RaceInProgress:
            return "RACE ALREADY RUNNING";
        case net::RejectReason::DuplicatePeer:
            return "ALREADY JOINED";
        default:
            return "JOIN FAILED";
    }
}

}  // namespace

// ---------------------------------------------------------------- helpers ---

std::unique_ptr<net::IRoomDiscovery> Game::MakeDiscovery() {
    net::DiscoveryOptions opts;
    opts.portSpan = static_cast<std::uint16_t>(
        std::clamp(config_.GetInt("net", "discovery_port_span", net::kDiscoveryPortSpan), 1, 64));
    opts.multicast = config_.GetBool("net", "discovery_multicast", true);
    const std::uint16_t port = static_cast<std::uint16_t>(
        std::clamp(config_.GetInt("net", "discovery_port", net::kDiscoveryPortDefault), 1, 65535));
    return net::MakeUdpDiscovery(port, opts);
}

void Game::EnterLan() {
    if (netRole_ != NetRole::Offline) return;
    // Identity comes first: the seat layout is derived from player ids, so a
    // player who has not said who they are cannot be put on a grid.
    if (ChosenPlayerName().empty()) {
        EnterLanNameEntry();
        return;
    }
    if (!netDiscovery_) netDiscovery_ = MakeDiscovery();
    (void)netDiscovery_->BeginSearch();
    lanUi_ = LanUi::Root;
    lanScreensStale_ = true;   // reopening LAN refocuses the room browser
    lanMessage_.clear();
    lanMessageTimer_ = 0.f;
    phase_ = RacePhase::Lan;
}

// Name resolution, highest priority first:
//   1. `--player <name>`: an explicit one-off override for automation and QA.
//   2. `[net] player_name`: the persisted choice (written by the login screen,
//      or edited in the config by hand).
//   3. the name typed on this session's login screen.
// Empty means nobody has chosen: the login screen asks, and unattended roles
// fall back to a default (see EffectivePlayerName).
std::string Game::ChosenPlayerName() const {
    if (!playerNameCli_.empty()) return TrimPlayerName(playerNameCli_);
    const std::string configured = config_.GetString("net", "player_name", "");
    if (!configured.empty()) return TrimPlayerName(configured);
    return TrimPlayerName(lanPlayerName_);
}

std::string Game::EffectivePlayerName(bool host) const {
    const std::string chosen = ChosenPlayerName();
    if (!chosen.empty()) return chosen;
    // --drive-test / --net-host / --net-join never open the login screen, so
    // they need a seatable name without asking. The role decides the default:
    // netRole_ is still Offline while the session is being created.
    if (host) return "HOST";
    return "PLAYER-" + std::to_string(std::max(1, lanJoinOrdinal_));
}

void Game::EnterLanNameEntry() {
    // The screen itself is built with the other LAN screens (BuildLanScreens);
    // this only routes to it. SyncLanScreen sees the sub-state change and
    // refocuses, exactly like every other LAN screen.
    lanUi_ = LanUi::NameEntry;
    lanMessage_.clear();
    lanMessageTimer_ = 0.f;
    phase_ = RacePhase::Lan;
}

void Game::UpdateLanNameEntry() {
    // Called from UpdateLan after the engine resolved the text field: the buffer
    // is already edited, this only decides what the action means.
    UiScreen& screen = screens_.lanName;
    const UiAction action = ui_.Update(screen, rawInput_, &renderer_);
    if (action.kind == UiActionKind::Back) {
        phase_ = RacePhase::Menu;
        return;
    }
    if (action.kind != UiActionKind::Activate) return;
    if (screen.widgets.empty()) return;
    const std::string typed = TrimPlayerName(screen.widgets.front().value);
    if (typed.empty()) {
        lanMessage_ = "NAME CANNOT BE EMPTY";
        lanMessageTimer_ = 2.f;
        return;
    }
    lanPlayerName_ = typed;
    // Persisted so the next launch starts from the same identity (the config is
    // only written on a clean exit, as everywhere else).
    config_.SetString("net", "player_name", typed);
    EnterLan();
}

bool Game::AutoHost(std::uint16_t roomCode) {
    if (netRole_ != NetRole::Offline) return false;
    LanStartHost(roomCode);
    return netRole_ == NetRole::Host;
}

bool Game::AutoJoin(std::uint16_t roomCode, const std::string& hostIp, std::uint16_t hostPort) {
    if (netRole_ != NetRole::Offline) return false;
    net::Endpoint ep;
    // Destination = the host's game port. Dual-instance on one machine needs
    // an explicit port: our bind port (client --game-port) is not the host's.
    if (hostPort != 0) {
        ep.port = hostPort;
    } else {
        ep.port = static_cast<std::uint16_t>(
            std::clamp(config_.GetInt("net", "game_port", net::kGamePortDefault), 1, 65535));
    }
    if (!hostIp.empty() && hostIp != "127.0.0.1") {
        unsigned a = 0, b = 0, c = 0, d = 0;
        if (std::sscanf(hostIp.c_str(), "%u.%u.%u.%u", &a, &b, &c, &d) == 4) {
            ep.ipv4 = (a << 24) | (b << 16) | (c << 8) | d;
        }
    } else {
        ep.ipv4 = 0x7F000001u;   // loopback
    }
    std::printf("[net/rc1] autojoin target %u.%u.%u.%u:%u room=%u\n",
                (ep.ipv4 >> 24) & 0xFF, (ep.ipv4 >> 16) & 0xFF, (ep.ipv4 >> 8) & 0xFF,
                ep.ipv4 & 0xFF, static_cast<unsigned>(ep.port),
                static_cast<unsigned>(roomCode));
    LanStartClient(roomCode, ep);
    return netRole_ == NetRole::Client;
}

void Game::LanStartHost(std::uint16_t roomCode) {
    const std::string name = EffectivePlayerName(true);
    localPlayerId_ = MakePlayerId(name);
    rc1Config_ = net::rc1::Rc1Config{};
    rc1Config_.playerName = name;
    rc1Config_.playerId = localPlayerId_;
    rc1Config_.roomCode = roomCode;
    rc1Config_.gamePort = static_cast<std::uint16_t>(
        std::clamp(config_.GetInt("net", "game_port", net::kGamePortDefault), 1, 65535));
    rc1Config_.discoveryPort = static_cast<std::uint16_t>(
        std::clamp(config_.GetInt("net", "discovery_port", net::kDiscoveryPortDefault), 1, 65535));
    rc1Config_.maxPlayers = std::clamp(config_.GetInt("net", "max_players", 8), 2, net::kMaxCars);
    rc1Config_.hz = static_cast<std::uint32_t>(
        std::clamp(config_.GetInt("physics", "hz", 240), 60, 480));
    rc1Config_.netHz = static_cast<std::uint32_t>(
        std::clamp(config_.GetInt("net", "net_hz", 120), 30, 240));
    rc1Config_.staleMs = static_cast<std::uint32_t>(
        std::clamp(config_.GetInt("net", "stale_ms", 300), 50, 5000));
    rc1Config_.corrTauMs = static_cast<float>(
        std::clamp(config_.GetInt("net", "corr_tau_ms", 120), 0, 1000));
    rc1Config_.buildSig = BuildSignature();
    rc1Config_.mapHash = HashMapFile(mapName_);
    rc1Config_.mapName = mapName_;
    // Fill rules from host config (laps/season/…); roster filled at freeze.
    net::RulesPacket rules;
    FillHostRules(rules);
    rules.carCount = 1;
    rc1Config_.rules = rules;
    // v4 NetConfig kept for map/ports parity in UI logs only.
    netConfig_ = net::NetConfig{};
    netConfig_.roomCode = roomCode;
    netConfig_.gamePort = rc1Config_.gamePort;
    netConfig_.discoveryPort = rc1Config_.discoveryPort;
    netConfig_.playerName = name;
    netConfig_.playerId = localPlayerId_;
    netConfig_.buildSig = rc1Config_.buildSig;
    netConfig_.mapHash = rc1Config_.mapHash;
    netConfig_.mapName = mapName_;
    netConfig_.rules = rules;

    netTransport_ = net::MakeEnetTransport();
    if (!netTransport_) {
        LanStop("NETWORK INIT FAILED");
        return;
    }
    if (!netDiscovery_) netDiscovery_ = MakeDiscovery();
    netSession_ = net::rc1::CreateHost(rc1Config_, *netTransport_, *netDiscovery_,
                                       /*initialStep=*/0);
    if (!netSession_ || netSession_->State() == net::rc1::SessionState::Closed) {
        // Every candidate port refused: better a visible error than a lobby
        // nobody can join.
        LanStop("COULD NOT OPEN A UDP PORT");
        return;
    }
    netRole_ = NetRole::Host;
    const net::DiscoveryStatus disco =
        netDiscovery_ ? netDiscovery_->Status() : net::DiscoveryStatus{};
    std::printf("[net/rc1] hosting room %04u on udp %u (discovery %u%s) as %s\n",
                static_cast<unsigned>(rc1Config_.roomCode),
                static_cast<unsigned>(netTransport_->BoundPort()),
                static_cast<unsigned>(disco.boundPort),
                disco.multicast ? "" : " broadcast-only", rc1Config_.playerName.c_str());
    netCarCount_ = 1;
    netLobbyCount_ = 0;
    netRoster_ = net::Roster{};
    netLocalSeat_.store(0, std::memory_order_relaxed);
    rc1LocalStep_ = 0;
    rc1InputSeq_ = 0;
    lanUi_ = LanUi::Lobby;
    phase_ = RacePhase::Lan;
}

void Game::LanStartClient(std::uint16_t roomCode, const net::Endpoint& host) {
    if (netRole_ != NetRole::Offline) return;
    ++lanJoinOrdinal_;
    const std::string name = EffectivePlayerName(false);
    localPlayerId_ = MakePlayerId(name);
    rc1Config_ = net::rc1::Rc1Config{};
    rc1Config_.playerName = name;
    rc1Config_.playerId = localPlayerId_;
    rc1Config_.roomCode = roomCode;
    rc1Config_.gamePort = static_cast<std::uint16_t>(
        std::clamp(config_.GetInt("net", "game_port", net::kGamePortDefault), 1, 65535));
    rc1Config_.discoveryPort = static_cast<std::uint16_t>(
        std::clamp(config_.GetInt("net", "discovery_port", net::kDiscoveryPortDefault), 1, 65535));
    rc1Config_.buildSig = BuildSignature();
    rc1Config_.mapHash = HashMapFile(mapName_);
    rc1Config_.mapName = mapName_;
    rc1Config_.staleMs = static_cast<std::uint32_t>(
        std::clamp(config_.GetInt("net", "stale_ms", 300), 50, 5000));
    rc1Config_.corrTauMs = static_cast<float>(
        std::clamp(config_.GetInt("net", "corr_tau_ms", 120), 0, 1000));
    netConfig_ = net::NetConfig{};
    netConfig_.playerName = name;
    netConfig_.playerId = localPlayerId_;
    netConfig_.roomCode = roomCode;
    netConfig_.gamePort = rc1Config_.gamePort;
    netConfig_.discoveryPort = rc1Config_.discoveryPort;
    netConfig_.buildSig = rc1Config_.buildSig;
    netConfig_.mapHash = rc1Config_.mapHash;
    netConfig_.mapName = mapName_;

    netTransport_ = net::MakeEnetTransport();
    if (!netTransport_) {
        LanStop("NETWORK INIT FAILED");
        return;
    }
    if (!netDiscovery_) netDiscovery_ = MakeDiscovery();
    netSession_ = net::rc1::CreateClient(rc1Config_, *netTransport_, *netDiscovery_, host);
    netRole_ = NetRole::Client;
    std::printf("[net/rc1] joining room %04u at %u.%u.%u.%u:%u as %s\n",
                static_cast<unsigned>(rc1Config_.roomCode), (host.ipv4 >> 24) & 0xFF,
                (host.ipv4 >> 16) & 0xFF, (host.ipv4 >> 8) & 0xFF, host.ipv4 & 0xFF,
                static_cast<unsigned>(host.port), rc1Config_.playerName.c_str());
    lanUi_ = LanUi::Lobby;
    lanJoinStartMs_ = NowMs();
    phase_ = RacePhase::Lan;
}

void Game::LanStop(const std::string& message) {
    StopSimWorker();
    CancelRaceLoad();
    if (rc1Fleet_ && world_) rc1Fleet_->Dispose(*world_);
    rc1Fleet_.reset();
    if (netProxies_ && world_) netProxies_->Dispose(*world_);
    netProxies_.reset();
    netPredict_.reset();
    netInterp_.reset();
    netSession_.reset();
    netSessionV4_.reset();
    if (netDiscovery_) netDiscovery_->StopAdvertising();
    netTransport_.reset();
    netRole_ = NetRole::Offline;
    netCarCount_ = 1;
    netRoster_ = net::Roster{};
    netRulesLocked_ = false;
    netLocalSeat_.store(0, std::memory_order_relaxed);
    netReadout_ = NetRaceReadout{};
    netAppliedSeq_.fill(0);
    clientCorrection_.Reset();
    rc1LocalStep_ = 0;
    rc1InputSeq_ = 0;
    rc1LastReportStep_ = 0;
    {
        std::lock_guard lock(netInputMutex_);
        netRemoteFresh_.fill(false);
    }
    lanMessage_ = message;
    lanMessageTimer_ = 3.f;
    lanUi_ = message.empty() ? LanUi::Root : LanUi::Message;
    phase_ = RacePhase::Lan;
    LoadSettings();
    if (loadThread_.joinable()) phase_ = RacePhase::RaceSetup;
}

// ------------------------------------------------------------------- tick ---

void Game::LanTick() {
    if (!netSession_) return;
    const std::uint64_t now = NowMs();
    netSession_->Tick(now);
    LanHandleEvents();
    if (!netSession_) return;   // events may have torn the session down

    // Advance local step axis with wall clock (§2.3 accumulator is in sim;
    // here we only mirror hostStep for logs / report gating).
    if (netRole_ == NetRole::Host) {
        // Host local sim: apply other seats' latest authority into the fleet
        // (collision with our car uses the same isomorphic bodies as clients).
        LanApplyHostLatestToRc1();
        if (now - netLogMs_ >= 1000 && config_.GetBool("net", "verbose", false)) {
            netLogMs_ = now;
            const net::PeerStats st = netSession_->LocalStats();
            std::printf("[net/rc1] host t=%.0fs phase=%d cars=%d session=%d step=%u lobby=%u\n",
                        static_cast<double>(now) / 1000.0,
                        static_cast<int>(static_cast<RacePhase>(phase_)),
                        static_cast<int>(netCarCount_), static_cast<int>(netSession_->State()),
                        static_cast<unsigned>(netSession_->HostStep()),
                        static_cast<unsigned>(netLobbyCount_));
            (void)st;
            std::fflush(stdout);
        }
        return;
    }

    // Client: adopt seat, sample input for report path, log.
    netLocalSeat_.store(netSession_->LocalSeat(), std::memory_order_relaxed);
    if (phase_ == RacePhase::Racing || phase_ == RacePhase::Countdown) {
        const net::InputSample sample = LanSampleLocalInput();
        {
            std::lock_guard lock(netInputMutex_);
            netLocalSample_ = sample;
        }
    }
    if (now - netLogMs_ >= 1000 && config_.GetBool("net", "verbose", false)) {
        netLogMs_ = now;
        const net::PeerStats st = netSession_->LocalStats();
        const VehicleState& own =
            racers_.empty() ? VehicleState{} : LocalRacer().vehicle.State();
        std::printf("[net/rc1] client t=%.0fs rtt=%ums step=%u seat=%d "
                    "pos3=(%.1f,%.1f,%.1f) speed=%.0fkm/h\n",
                    static_cast<double>(now) / 1000.0, st.rttMs,
                    static_cast<unsigned>(netSession_->HostStep()), LocalSeat(),
                    static_cast<double>(own.transform.position.x),
                    static_cast<double>(own.transform.position.y),
                    static_cast<double>(own.transform.position.z),
                    static_cast<double>(own.speedKmh));
        std::fflush(stdout);
    }
}

void Game::LanHandleEvents() {
    if (!netSession_) return;
    for (const net::rc1::SessionEvent& ev : netSession_->DrainEvents()) {
        using Ev = net::rc1::SessionEventKind;
        switch (ev.kind) {
            case Ev::PeerJoined: {
                std::printf("[net/rc1] peer joined seat %u\n",
                            static_cast<unsigned>(ev.seat));
                if (lanUi_ == LanUi::Lobby) lanMessage_.clear();
                break;
            }
            case Ev::LobbyChanged: {
                netLobbyCount_ = static_cast<std::uint8_t>(
                    std::min<std::size_t>(ev.lobby.size(), net::kMaxCars));
                for (std::size_t i = 0; i < netLobbyCount_; ++i) {
                    netLobby_[i].peerId = static_cast<std::uint8_t>(ev.lobby[i].seat);
                    netLobby_[i].slot = ev.lobby[i].seat;
                    netLobby_[i].name = ev.lobby[i].name;
                    netLobby_[i].color = ev.lobby[i].color;
                    netLobby_[i].ready = ev.lobby[i].ready;
                }
                // Welcome rides as LobbyChanged with rules populated.
                if (ev.rules.roster.count > 0) {
                    netConfig_.rules = ev.rules;
                    ApplyHostRules(ev.rules);
                }
                break;
            }
            case Ev::JoinRejected: {
                LanStop(std::string("JOIN REJECTED: ") + RejectText(ev.reason));
                return;
            }
            case Ev::RaceStarted: {
                std::printf("[net/rc1] race starting (laps=%u cars=%u startStep=%u)\n",
                            static_cast<unsigned>(ev.rules.laps),
                            static_cast<unsigned>(ev.rules.carCount),
                            static_cast<unsigned>(ev.startStep));
                if (netRole_ == NetRole::Client) {
                    netLocalSeat_.store(netSession_->LocalSeat(), std::memory_order_relaxed);
                    netConfig_.rules = ev.rules;
                    ApplyHostRules(ev.rules);
                    LanBeginClientRace();
                }
                break;
            }
            case Ev::Restart: {
                if (netRole_ == NetRole::Client) {
                    if (racers_.empty()) {
                        LanBeginClientRace();
                    } else {
                        ResetGridForStart();
                        localTick_ = 0;
                        rc1LocalStep_ = 0;
                        if (netPredict_) netPredict_->Reset(0);
                        clientCorrection_.Reset();
                        if (rc1Fleet_ && world_) {
                            // Drop remote anchors; fleet rebuilds from next Full.
                            for (std::uint8_t s = 0; s < net::kMaxCars; ++s) {
                                if (auto* rc = rc1Fleet_->Find(s)) rc->SetAbsent(true);
                            }
                        }
                        phase_ = RacePhase::Countdown;
                        const float dt = fixedDt_ > 0.f ? fixedDt_ : (1.f / 240.f);
                        phaseTimer_ = static_cast<float>(
                            net::rc1::StepDelta(ev.startStep, netSession_->HostStep())) * dt;
                        if (phaseTimer_ < 0.f) phaseTimer_ = 0.f;
                        raceClock_ = 0.f;
                    }
                }
                break;
            }
            case Ev::LapComplete: {
                if (ev.seat != LocalSeat()) break;
                netReadout_.valid = true;
                netReadout_.lap = ev.value;
                break;
            }
            case Ev::PlayerFinished:
                if (ev.seat != LocalSeat()) break;
                [[fallthrough]];
            case Ev::RaceEnded: {
                if (loadThread_.joinable()) {
                    LanStop("RACE ENDED");
                    return;
                }
                if (netRole_ == NetRole::Client) {
                    netReadout_.valid = true;
                    if (ev.value > 0) netReadout_.position = ev.value;
                    phase_ = RacePhase::Finished;
                }
                break;
            }
            case Ev::HostGone: {
                LanStop("HOST DISCONNECTED");
                return;
            }
            case Ev::SessionEnded: {
                LanStop("SESSION ENDED");
                return;
            }
            case Ev::PeerLeft: {
                break;
            }
            case Ev::WorldUpdated: {
                // Client (and host remote seats): apply authority cars as anchors.
                if (!world_ || racers_.empty()) break;
                if (const net::rc1::WorldFull* full = netSession_->ClientWorld()) {
                    const std::uint32_t localStep = rc1LocalStep_;
                    const float dt = fixedDt_ > 0.f ? fixedDt_ : (1.f / 240.f);
                    for (std::uint8_t i = 0; i < full->count; ++i) {
                        const auto& car = full->cars[i];
                        if (car.seat == netLocalSeat_.load(std::memory_order_relaxed)) continue;
                        ApplyRc1WorldCar(car, localStep, dt);
                    }
                }
                break;
            }
            case Ev::CarAccepted:
            case Ev::CarDropped:
            default:
                break;
        }
    }
}

UiScreen& Game::ActiveLanScreen() {
    switch (lanUi_) {
        case LanUi::RoomCode:
            return screens_.lanCode;
        case LanUi::RoomList:
            return screens_.lanRooms;
        case LanUi::Lobby:
            return screens_.lanLobby;
        case LanUi::Message:
            return screens_.lanMessage;
        case LanUi::NameEntry:
            return screens_.lanName;
        case LanUi::Root:
        default:
            return screens_.lanRoot;
    }
}

void Game::BuildLanScreens() {
    const auto skeleton = [](UiScreen& s, const char* hint, float rowStartY) {
        s.title = "LAN RACE";
        s.titleSize = 42;
        s.x = 96.f;
        s.y = 70.f;
        s.rowStartY = rowStartY;
        s.rowHeight = 44.f;
        s.dimBackground = false;   // RenderLan paints the opaque LAN backdrop
        s.hint = hint;
    };

    if (screens_.lanRoot.widgets.empty()) {
        UiScreen& s = screens_.lanRoot;
        skeleton(s, "W/S SELECT    ENTER CONFIRM    ESC BACK", 170.f);
        s.widgets = {
            {.kind = UiKind::Button, .id = "host", .label = "HOST RACE", .size = 26},
            {.kind = UiKind::Button, .id = "join", .label = "JOIN RACE", .size = 26},
            {.kind = UiKind::Button, .id = "back", .label = "BACK", .size = 26},
        };
    }
    if (screens_.lanCode.widgets.empty()) {
        // The room code is one shared parameter: HOST and JOIN both edit this
        // wheel, and the role only decides what a confirmed code does.
        UiScreen& s = screens_.lanCode;
        skeleton(s, "LEFT/RIGHT PICK DIGIT   UP/DOWN CHANGE   ENTER CONFIRM   ESC BACK", 150.f);
        s.widgets = {{.kind = UiKind::Digits, .id = "code", .label = "ROOM CODE",
                      .value = "0000", .size = 26, .digits = 4}};
    }
    if (screens_.lanRooms.widgets.empty()) {
        skeleton(screens_.lanRooms, "ENTER JOIN    ESC BACK", 170.f);
    }
    if (screens_.lanName.widgets.empty()) {
        // Login: one text field, nothing else. The field swallows the
        // navigation keys while focused, so a second row would be unreachable.
        UiScreen& s = screens_.lanName;
        skeleton(s, "A-Z 0-9   ENTER CONFIRM   ESC BACK", 260.f);
        s.y = 170.f;   // below the "LAN RACE" heading RenderLan already drew
        s.widgets = {{.kind = UiKind::TextField, .id = "player_name", .label = "NAME",
                      .value = "", .size = 26, .digits = 15}};
    }
    if (screens_.lanMessage.widgets.empty()) {
        UiScreen& s = screens_.lanMessage;
        skeleton(s, "", 180.f);
        s.rowHeight = 60.f;
        s.widgets = {
            {.kind = UiKind::Label, .label = "", .size = 26},
            {.kind = UiKind::Button, .id = "continue", .label = "ENTER TO CONTINUE", .size = 20},
        };
    }
    // Only the host can start the race, so the lobby skeleton is per role.
    UiScreen& lobby = screens_.lanLobby;
    if (lobby.widgets.empty() || lanLobbyRole_ != netRole_) {
        lanLobbyRole_ = netRole_;
        skeleton(lobby, "W/S SELECT    ENTER CONFIRM    ESC BACK", 150.f);
        lobby.widgets.clear();
        lobby.widgets.push_back({.kind = UiKind::Header, .label = "LOBBY", .size = 24});
        if (netRole_ == NetRole::Host) {
            lobby.widgets.push_back(
                {.kind = UiKind::Button, .id = "start", .label = "START RACE", .size = 26});
        } else {
            lobby.widgets.push_back(
                {.kind = UiKind::Label, .label = "WAITING FOR HOST...", .size = 26});
        }
        lobby.widgets.push_back({.kind = UiKind::Button, .id = "leave", .label = "LEAVE", .size = 26});
    }
}

void Game::SyncLanScreen() {
    BuildLanScreens();
    const bool reopened = lanScreensStale_ || lanUi_ != lanScreenState_;
    lanScreensStale_ = false;
    lanScreenState_ = lanUi_;

    // Dynamic text is refreshed in place: rebuilding the screen would drop the
    // focus index, the digit sub-cursor and the row focus flags.
    if (lanUi_ == LanUi::Root) {
        char hint[96];
        std::snprintf(hint, sizeof(hint),
                      "ROOM CODE %04u    W/S SELECT    ENTER CONFIRM    ESC BACK",
                      static_cast<unsigned>(LanRoomCode()));
        screens_.lanRoot.hint = hint;
    } else if (lanUi_ == LanUi::RoomList) {
        UiScreen& s = screens_.lanRooms;
        const int keep = s.cursor;
        s.widgets.clear();
        for (const net::RoomInfo& room : lanRooms_) {
            char entry[128];
            std::snprintf(entry, sizeof(entry), "%04u  %s  %s  %u/%u", room.announce.roomCode,
                          room.announce.hostName.c_str(), room.announce.mapName.c_str(),
                          static_cast<unsigned>(room.announce.players),
                          static_cast<unsigned>(room.announce.maxPlayers));
            s.widgets.push_back({.kind = UiKind::Button, .id = "room", .label = entry, .size = 26});
        }
        if (s.widgets.empty()) {
            // "No rooms" has three different causes; show which one it is, so
            // the player is not sent after a firewall that was never at fault.
            const net::DiscoveryStatus status =
                netDiscovery_ ? netDiscovery_->Status() : net::DiscoveryStatus{};
            char entry[128];
            if (status.boundPort == 0) {
                std::snprintf(entry, sizeof(entry), "NO ROOMS - DISCOVERY SOCKET FAILED");
            } else {
                std::snprintf(entry, sizeof(entry), "NO ROOMS FOUND  UDP %u %s  TX %u RX %u",
                              static_cast<unsigned>(status.boundPort),
                              status.multicast ? "MCAST" : "BCAST",
                              static_cast<unsigned>(status.sent),
                              static_cast<unsigned>(status.received));
            }
            s.widgets.push_back({.kind = UiKind::Label, .label = entry, .size = 22});
        }
        // The list is discovered, so its length moves under the focus: keep the
        // cursor inside it instead of trusting last frame's index.
        s.cursor = std::clamp(keep, 0, static_cast<int>(s.widgets.size()) - 1);
    } else if (lanUi_ == LanUi::Lobby) {
        UiScreen& s = screens_.lanLobby;
        // Player rows go after the buttons (the first rows never move), so a
        // player joining or leaving cannot shift a focusable index.
        s.widgets.resize(2);
        for (int i = 0; i < netLobbyCount_; ++i) {
            const net::LobbyPlayer& player = netLobby_[static_cast<std::size_t>(i)];
            char entry[96];
            std::snprintf(entry, sizeof(entry), "P%d  %s", player.slot + 1, player.name.c_str());
            s.widgets.push_back({.kind = UiKind::Label, .label = entry, .size = 22});
        }
    } else if (lanUi_ == LanUi::Message) {
        screens_.lanMessage.widgets[0].label = lanMessage_;
    }

    if (reopened) UiController::ResetFocus(ActiveLanScreen());
}

std::uint16_t Game::LanRoomCode() {
    BuildLanScreens();
    const std::string& digits = screens_.lanCode.widgets[0].value;
    std::uint16_t code = 0;
    for (int i = 0; i < 4; ++i) {
        const char d = i < static_cast<int>(digits.size()) ? digits[static_cast<std::size_t>(i)] : '0';
        code = static_cast<std::uint16_t>(code * 10 + ((d >= '0' && d <= '9') ? d - '0' : 0));
    }
    return code;
}

void Game::LanOpenRoomCode(LanRole role) {
    BuildLanScreens();
    lanPendingRole_ = role;
    lanUi_ = LanUi::RoomCode;
    lanScreenState_ = LanUi::RoomCode;
    UiController::ResetFocus(screens_.lanCode);
}

void Game::LanConfirmRoomCode() {
    const std::uint16_t code = LanRoomCode();
    if (lanPendingRole_ == LanRole::Host) {
        LanStartHost(code);
        return;
    }
    lanRooms_.clear();
    lanQueryNextMs_ = 0;   // UpdateLan sends the first query on the next frame
    lanUi_ = LanUi::RoomList;
}

void Game::LanLeaveToMenu() {
    if (netDiscovery_) netDiscovery_->StopAdvertising();
    LanStop("");
    lanUi_ = LanUi::Root;
    phase_ = RacePhase::Menu;
}

void Game::UpdateLan() {
    if (lanMessageTimer_ > 0.f) lanMessageTimer_ -= renderer_.FrameTime();

    // Discovery is pumped in every LAN screen, not just the room browser: the
    // host announces from the lobby and a client keeps answering while it types
    // a room code, and `Advertise()` only arms a timer that `Poll` fires.
    const std::uint64_t now = NowMs();
    if (netDiscovery_) netDiscovery_->Poll(now);

    // Room filtering is screen work.
    if (lanUi_ == LanUi::RoomList) {
        const std::uint16_t code = LanRoomCode();
        // One query is one point of failure: a dropped datagram - or a host
        // whose reply crosses a filtered link - leaves the browser empty
        // forever. While the player is looking, ask once a second.
        if (netDiscovery_ && now >= lanQueryNextMs_) {
            lanQueryNextMs_ = now + kQueryIntervalMs;
            netDiscovery_->SendQuery(code);
        }
        const std::span<const net::RoomInfo> rooms =
            netDiscovery_ ? netDiscovery_->Rooms() : std::span<const net::RoomInfo>{};
        lanRooms_.clear();
        for (const net::RoomInfo& room : rooms) {
            // Accept RC1 (0x11) and legacy v4 (2) so either stack can browse.
            const auto pv = room.announce.protocolVersion;
            if (pv != net::rc1::kProtoVer && pv != net::kProtocolVersion) continue;
            if (code != 0 && room.announce.roomCode != code) continue;
            lanRooms_.push_back(room);
        }
    }
    // Automation: --net-auto starts as soon as a second player is in.
    if (lanUi_ == LanUi::Lobby && netRole_ == NetRole::Host &&
        config_.GetBool("net", "autostart_race", false) && netLobbyCount_ >= 2) {
        LanRequestRaceLoad();
        return;
    }

    SyncLanScreen();
    if (lanUi_ == LanUi::NameEntry) {
        UpdateLanNameEntry();
        return;
    }
    UiScreen& screen = ActiveLanScreen();
    const UiAction action = ui_.Update(screen, rawInput_, &renderer_);

    switch (lanUi_) {
        case LanUi::NameEntry:
            break;   // handled above: the text field runs on its own screen
        case LanUi::Root: {
            // ESC on the root screen has always left the LAN mode entirely.
            if (action.kind == UiActionKind::Back) {
                LanLeaveToMenu();
                return;
            }
            if (action.kind != UiActionKind::Activate) break;
            if (action.id == "host") {
                LanOpenRoomCode(LanRole::Host);
            } else if (action.id == "join") {
                LanOpenRoomCode(LanRole::Join);
            } else {
                LanLeaveToMenu();
            }
            break;
        }
        case LanUi::RoomCode: {
            if (action.kind == UiActionKind::Back) {
                lanUi_ = LanUi::Root;
                break;
            }
            // Enter confirms the code: HOST opens the room with it, JOIN
            // searches for it. The wheel itself was edited by the engine.
            if (action.kind == UiActionKind::Activate) LanConfirmRoomCode();
            break;
        }
        case LanUi::RoomList: {
            if (action.kind == UiActionKind::Back) {
                lanUi_ = LanUi::RoomCode;
                break;
            }
            if (action.kind != UiActionKind::Activate) break;
            const int row = screen.cursor;
            if (row < 0 || row >= static_cast<int>(lanRooms_.size())) break;  // "no rooms" row
            LanStartClient(LanRoomCode(), lanRooms_[static_cast<std::size_t>(row)].host);
            break;
        }
        case LanUi::Lobby: {
            if (action.kind == UiActionKind::Back) {
                LanStop("LEFT ROOM");
                return;
            }
            if (action.kind != UiActionKind::Activate) break;
            if (action.id == "start") {
                if (netLobbyCount_ < 2) {
                    lanMessage_ = "WAITING FOR PLAYERS";
                    lanMessageTimer_ = 2.f;
                } else {
                    LanRequestRaceLoad();
                }
            } else {
                LanStop("LEFT ROOM");
                return;
            }
            break;
        }
        case LanUi::Message: {
            if (action.kind == UiActionKind::Activate || action.kind == UiActionKind::Back) {
                if (netRole_ != NetRole::Offline) LanStop("");
                lanUi_ = LanUi::Root;
            }
            break;
        }
    }

    // A handler may have switched sub-state: rebuild now so this frame draws
    // the screen the player is actually on.
    if (lanUi_ != lanScreenState_) SyncLanScreen();
}

void Game::RenderLan() {
    const float w = static_cast<float>(renderer_.ScreenWidth());
    const float h = static_cast<float>(renderer_.ScreenHeight());
    renderer_.DrawRect2D(0.f, 0.f, w, h, Color{0.05f, 0.06f, 0.08f, 1.f});
    ui_.Draw(ActiveLanScreen(), renderer_);

    if (lanUi_ == LanUi::Lobby && netSession_) {
        const net::PeerStats stats = netSession_->LocalStats();
        char info[96];
        std::snprintf(info, sizeof(info), "RTT %ums", stats.rttMs);
        renderer_.DrawText2D(info, w - 220.f, h - 60.f, 18, Color::Gray());
    }
    if (lanMessageTimer_ > 0.f && !lanMessage_.empty() && lanUi_ != LanUi::Message) {
        renderer_.DrawText2D(lanMessage_, 96.f, h - 100.f, 22, Color{0.95f, 0.7f, 0.5f, 1.f});
    }
}

// ------------------------------------------------------------- race start ---

void Game::LanRequestRaceLoad() {
    // Host: freeze the seat layout first (rank of playerId), then build the
    // grid from it. RC1: startStep = hostStep + countdown (§8.2).
    netEndSent_ = false;
    FillHostRules(netConfig_.rules);
    netSession_->SetRules(netConfig_.rules);
    netSession_->FreezeRoster();
    netConfig_.rules = netSession_->Rules();
    rc1Config_.rules = netConfig_.rules;
    netRoster_ = netConfig_.rules.roster;
    netCarCount_ = static_cast<std::uint8_t>(std::clamp<int>(netRoster_.count, 1, net::kMaxCars));
    if (const auto seat = net::SeatOf(netRoster_, localPlayerId_)) {
        netLocalSeat_.store(*seat, std::memory_order_relaxed);
    }
    netSession_->BroadcastLobby();
    {
        std::lock_guard lock(hostWorldMutex_);
        hostWorldFresh_ = false;
    }
    if (threadedSim_) {
        BeginRaceLoad();
        return;
    }
    StartRace();
    LanStartHostGrid();
}

void Game::LanStartHostGrid() {
    if (netRole_ == NetRole::Host) {
        // 3.5 s countdown in physics steps (hz default 240 → 840 steps).
        const std::uint32_t hz = rc1Config_.hz ? rc1Config_.hz : 240;
        const std::uint32_t countdown = static_cast<std::uint32_t>(3.5f * static_cast<float>(hz));
        netSession_->StartRace(countdown);
        // Host also builds its remote fleet for other seats' isomorphic bodies.
        LanBuildRc1Fleet();
        // Push a Full so every client (and late joiners of the race start)
        // has authority poses before the first Delta arrives.
        if (netSession_) netSession_->PublishFull(netSession_->BuildFull());
    }
    std::printf("[net/rc1] grid:");
    for (const Racer& racer : racers_) {
        std::printf(" seat=%d:%s", racer.seat, racer.name.c_str());
    }
    std::printf(" (local seat %d)\n", LocalSeat());
    std::fflush(stdout);
}

void Game::ApplyHostRules(const net::RulesPacket& rules) {
    // The host's rules are the simulation: season gates and assist levels decide
    // what the car has and how it handles, so a client on a different local
    // config would be driving a different car on the same grid.
    netRules_ = rules;
    netRulesLocked_ = true;
    seasonDrs_ = (rules.seasonBits & net::kSeasonDrs) != 0;
    seasonAero_ = (rules.seasonBits & net::kSeasonActiveAero) != 0;
    seasonOverride_ = (rules.seasonBits & net::kSeasonOvertake) != 0;
    seasonErs_ = (rules.seasonBits & net::kSeasonErs) != 0;
    netRoster_ = rules.roster;
    if (const auto seat = net::SeatOf(netRoster_, localPlayerId_)) {
        netLocalSeat_.store(*seat, std::memory_order_relaxed);
    }
}

void Game::LanBeginClientRace() {
    if (loadThread_.joinable()) return;
    // RC1: client spawns the FULL roster as isomorphic dynamics (§6.1).
    // Local seat is isPlayer; every other seat is driven by Rc1RemoteFleet.
    const std::string mapName = netConfig_.mapName.empty() ? mapName_ : netConfig_.mapName;
    mapName_ = mapName;
    totalLaps_ = std::clamp<int>(netConfig_.rules.laps, 1, 99);
    netCarCount_ = std::max<std::uint8_t>(1, netConfig_.rules.roster.count);
    netRulesLocked_ = true;
    netRemoteFresh_.fill(false);
    if (threadedSim_) {
        BeginRaceLoad();
        return;
    }
    StartRace();
    LanStartClientGrid();
}

void Game::LanStartClientGrid() {
    // Legacy predictor/proxies unused on the RC1 path; keep null.
    netInterp_.reset();
    netPredict_.reset();
    netProxies_.reset();
    localTick_ = 0;
    localInputSeq_ = 0;
    rc1LocalStep_ = netSession_->HostStep();  // reports use the host epoch after loading
    rc1InputSeq_ = 0;
    rc1LastReportStep_ = 0;
    clientCorrection_.SetTauMs(
        static_cast<float>(config_.GetInt("net", "corr_tau_ms", 120)));
    clientCorrection_.Reset();
    LanBuildRc1Fleet();
    // Lobby packets continue to arrive during the local build. Resume at
    // the host's remaining countdown and seed the fleet from the latest full.
    const auto remaining = net::rc1::StepDelta(netSession_->StartStep(), rc1LocalStep_);
    phaseTimer_ = std::max(0.f, static_cast<float>(remaining) * fixedDt_);
    if (const auto* full = netSession_->ClientWorld()) {
        for (std::uint8_t i = 0; i < full->count; ++i) {
            const auto& car = full->cars[i];
            if (car.seat != LocalSeat()) ApplyRc1WorldCar(car, rc1LocalStep_, fixedDt_);
        }
    }
}

void Game::LanBuildRc1Fleet() {
    if (racers_.empty()) return;
    if (rc1Fleet_ && world_) rc1Fleet_->Dispose(*world_);
    rc1Fleet_ = std::make_unique<Rc1RemoteFleet>();
    const auto localSeat = static_cast<std::uint8_t>(
        std::clamp<int>(netLocalSeat_.load(std::memory_order_relaxed), 0, net::kMaxCars - 1));
    for (Racer& r : racers_) {
        if (r.seat < 0 || r.seat >= net::kMaxCars) continue;
        const auto seat = static_cast<std::uint8_t>(r.seat);
        if (seat == localSeat) continue;
        rc1Fleet_->Bind(seat, &r.vehicle);
    }
    std::printf("[net/rc1] fleet: %zu remote cars bound (local seat %u)\n",
                rc1Fleet_->ActiveCount(), static_cast<unsigned>(localSeat));
}

void Game::ApplyRc1WorldCar(const net::rc1::WorldCar& car, std::uint32_t localStep, float dt) {
    if (!rc1Fleet_) return;
    rc1Fleet_->ApplyWorldCar(netSession_ ? netSession_->HostStep() : 0, rc1LocalStep_, car,
                             fixedDt_ > 0.f ? fixedDt_ : (1.f / 240.f));
    (void)localStep;
    (void)dt;
}

void Game::LanApplyHostLatestToRc1() {
    if (!netSession_ || !rc1Fleet_) return;
    const auto localSeat = netLocalSeat_.load(std::memory_order_relaxed);
    const float dt = fixedDt_ > 0.f ? fixedDt_ : (1.f / 240.f);
    for (std::uint8_t s = 0; s < net::kMaxCars; ++s) {
        if (s == localSeat) continue;
        const net::rc1::WorldCar* car = netSession_->LatestCar(s);
        if (!car || car->step == 0) continue;
        auto* rc = rc1Fleet_->Find(s);
        if (!rc) continue;
        const auto last = rc->LastAnchorStep();
        if (last != 0 && !net::rc1::Newer(car->step, last)) continue;
        rc1Fleet_->ApplyWorldCar(netSession_->HostStep(), rc1LocalStep_, *car, dt);
    }
}

// ------------------------------------------------------------- host world ---

void Game::LanBuildHostWorld(net::INetSession::HostWorld& out) {
    out.packet = net::SnapshotPacket{};
    out.packet.phase = static_cast<std::uint8_t>(
        phase_ == RacePhase::Countdown
            ? net::NetPhase::Countdown
            : (phase_ == RacePhase::Racing
                   ? net::NetPhase::Racing
                   : (phase_ == RacePhase::Finished ? net::NetPhase::Finished
                                                    : net::NetPhase::Lobby)));
    out.packet.phaseTimerCs = static_cast<std::uint16_t>(
        std::clamp(phaseTimer_, 0.f, 600.f) * 100.f);
    out.packet.raceClockMs =
        static_cast<std::uint32_t>(std::clamp(raceClock_, 0.f, 4.0e6f) * 1000.f);
    out.packet.carCount = static_cast<std::uint8_t>(std::min<int>(racers_.size(), net::kMaxCars));
    out.packet.hostTick = hostTick_;
    // Anchor at our own car so int16 offsets stay small.
    if (!racers_.empty()) {
        const Transform t = LocalRacer().vehicle.State().transform;
        out.packet.anchor[0] = t.position.x;
        out.packet.anchor[1] = t.position.y;
        out.packet.anchor[2] = t.position.z;
    }
    for (int i = 0; i < out.packet.carCount; ++i) {
        Racer& racer = racers_[static_cast<std::size_t>(i)];
        const VehicleState& state = racer.vehicle.State();
        Transform chassis = state.transform;
        if (world_) {
            if (const auto t = world_->GetTransform(racer.vehicle.Chassis())) chassis = *t;
        }
        // The wire carries the seat, not the local array index: that is what a
        // client matches against its own seat and what the host's input mailbox
        // is keyed by.
        ToCarNetState(static_cast<std::uint8_t>(racer.seat), chassis, state,
                      static_cast<std::uint8_t>(racer.lap),
                      static_cast<std::uint8_t>(std::clamp(racer.position, 0, 255)),
                      racer.finished, false, out.packet.cars[static_cast<std::size_t>(i)]);
        // The self block is addressed to the recipient, whose session slot is
        // its seat.
        const VehicleSnapshotState snap = racer.vehicle.SaveState();
        const auto seat = static_cast<std::size_t>(racer.seat);
        if (seat < static_cast<std::size_t>(net::kMaxCars)) {
            ToSelfState(snap, out.self[seat]);
            out.selfValid[seat] = 1;
            // Which input this car's state was just built from: the recipient
            // replays everything after it.
            out.appliedSeq[seat] = netAppliedSeq_[seat];
        }
    }
}

// ------------------------------------------------------------ host inputs ---

void Game::LanApplyRemoteInputs() {
    std::array<net::InputSample, net::kMaxCars> inputs;
    std::array<std::uint16_t, net::kMaxCars> seqs;
    std::array<bool, net::kMaxCars> fresh;
    {
        std::lock_guard lock(netInputMutex_);
        inputs = netRemoteInput_;
        seqs = netRemoteInputSeq_;
        fresh = netRemoteFresh_;
    }
    const std::uint8_t localSeat = netLocalSeat_.load(std::memory_order_relaxed);
    // One pass over the roster: the car for a peer is the car on its seat, so a
    // roster hole leaves a seat cold instead of feeding a neighbour's input to
    // the wrong car.
    for (int s = 0; s < netRoster_.count; ++s) {
        const std::uint8_t seat = netRoster_.entries[static_cast<std::size_t>(s)].seat;
        if (seat == localSeat) continue;   // our own car is driven by the mailbox
        Racer* racerPtr = RacerBySlot(seat);
        if (!racerPtr) continue;
        Racer& racer = *racerPtr;
        CarInput& in = racer.input;
        if (phase_ != RacePhase::Racing) {
            in = CarInput{};
            continue;
        }
        const auto slot = static_cast<std::size_t>(seat);
        if (!fresh[slot]) {
            // No packets for this peer: coast instead of running away.
            in.throttle = 0.f;
            in.brake = 0.6f;
            in.steer = 0.f;
            in.handbrake = false;
            in.reverse = false;
            in.drsZone = false;
            in.drsRequest = false;
            in.wingToggle = false;
            in.overtake = false;
            continue;
        }
        const net::InputSample& sample = inputs[slot];
        const float d = track_.ProjectDistance(racer.vehicle.State().transform.position,
                                              racer.lapDistance);
        const bool inZone = track_.InDrsZone(d);
        bool& latch = netDrsLatch_[slot];
        if (!inZone) {
            latch = false;
        } else if (sample.drsPress != lastDrsPress_[slot] && seasonDrs_) {
            latch = !latch;
        }
        lastDrsPress_[slot] = sample.drsPress;
        in.throttle = sample.throttle;
        in.brake = sample.brake;
        in.steer = sample.steer;
        in.handbrake = sample.handbrake;
        in.reverse = sample.reverse;
        in.drsZone = inZone;
        in.drsRequest = latch;
        in.wingToggle = seasonAero_ && sample.wingPress != lastWingPress_[slot];
        lastWingPress_[slot] = sample.wingPress;
        in.overtake = seasonOverride_ && sample.overtakePress != 0;
        // This is the input the tick about to run will step, so it is the rollback
        // landmark the client must replay from. Stale peers keep the previous
        // value: their car was driven by the coast input, not by a new sample.
        netAppliedSeq_[slot] = seqs[slot];
    }
}

// ------------------------------------------------------------ client path ---

double Game::LanRenderTimeMs() const {
    const double now = static_cast<double>(NowMs());
    return now - (netInterp_ ? netInterp_->DelayMs() : 40.0);
}

net::InputSample Game::LanSampleLocalInput() {
    net::InputSample s;
    s.throttle = rawInput_.throttle;
    s.brake = rawInput_.brake;
    s.steer = rawInput_.steer;
    s.handbrake = rawInput_.handbrake;
    s.reverse = rawInput_.reverse;
    if (rawInput_.drsToggle) ++netPressDrs_;
    if (rawInput_.wingModeToggle) ++netPressWing_;
    if (rawInput_.overtake) ++netPressOvertake_;
    s.drsPress = netPressDrs_;
    s.wingPress = netPressWing_;
    s.overtakePress = netPressOvertake_;
    return s;
}

void Game::LanClientSimTick(float frameDt) {
    if (racers_.empty() || !netSession_) return;
    Racer& player = LocalRacer();

    accumulator_ += frameDt;
    int guard = 0;
    while (accumulator_ >= fixedDt_ && guard++ < 8) {
        accumulator_ -= fixedDt_;
        ++localTick_;
        ++rc1LocalStep_;

        const bool racing = phase_ == RacePhase::Racing;
        CarInput in{};
        if (racing) {
            net::InputSample s;{std::lock_guard lock(netInputMutex_); s = netLocalSample_;}
            const float d = track_.ProjectDistance(player.vehicle.State().transform.position,
                                                   player.lapDistance);
            const bool inZone = track_.InDrsZone(d);
            if (!inZone) {
                clientDrsLatch_ = false;
            } else if (s.drsPress != netPressDrsSeen_ && seasonDrs_) {
                clientDrsLatch_ = !clientDrsLatch_;
            }
            netPressDrsSeen_ = s.drsPress;
            in.throttle = s.throttle;
            in.brake = s.brake;
            in.steer = s.steer;
            in.handbrake = s.handbrake;
            in.reverse = s.reverse;
            in.drsZone = inZone;
            in.drsRequest = clientDrsLatch_;
            in.wingToggle = seasonAero_ && s.wingPress != netPressWingSeen_;
            netPressWingSeen_ = s.wingPress;
            in.overtake = seasonOverride_ && s.overtakePress != 0;
        }
        player.input = in;
        player.vehicle.Update(in, fixedDt_);
        // §5.2 remote isomorphic bodies integrate with heldInput.
        if (rc1Fleet_) rc1Fleet_->PhysicsStep(fixedDt_);
        (*world_).Step(fixedDt_);
        // Client mirrors the host step axis from WorldFull/Delta (§8.3);
        // local integration counter still advances for report grid.

        const auto spr = net::rc1::SamplesPerReport(rc1Config_.hz ? rc1Config_.hz : 240,
                                                    rc1Config_.netHz ? rc1Config_.netHz : 120);
        if (net::rc1::IsReportStep(rc1LocalStep_, spr) &&
            rc1LocalStep_ != rc1LastReportStep_) {
            rc1LastReportStep_ = rc1LocalStep_;
            LanPublishOwnCarReport();
        }

        // Local race bookkeeping (HUD only - results stay authoritative).
        if (racing) {
            const float d = track_.ProjectDistance(player.vehicle.State().transform.position,
                                                   player.lapDistance);
            if (player.AdvanceTiming(track_, d)) player.currentLapStart = raceClock_;
        }
    }
    clientCorrection_.Decay(frameDt);
    if (phase_ == RacePhase::Countdown) {
        phaseTimer_ -= frameDt;
        if (phaseTimer_ <= 0.f) {
            phase_ = RacePhase::Racing;
            raceClock_ = 0.f;
        }
    } else if (phase_ == RacePhase::Racing) {
        raceClock_ += frameDt;
    }
    PublishSnapshot();
}

void Game::LanPublishOwnCarReport() {
    if (!netSession_ || racers_.empty() || !world_) return;
    Racer& self = LocalRacer();
    Transform chassis = self.vehicle.State().transform;
    if (const auto t = world_->GetTransform(self.vehicle.Chassis())) chassis = *t;

    net::rc1::CarReport rep;
    rep.seat = static_cast<std::uint8_t>(
        std::clamp(self.seat, 0, net::kMaxCars - 1));
    rep.step = rc1LocalStep_;
    rep.phase = static_cast<std::uint8_t>(
        phase_ == RacePhase::Racing ? net::rc1::Phase::Racing
        : phase_ == RacePhase::Countdown ? net::rc1::Phase::Countdown
        : net::rc1::Phase::Lobby);
    PackNetCarState(self.vehicle.SaveState(), rep.state);
    // Overlay transform from world body (SaveState already has it; keep both).
    rep.state.xMm = static_cast<std::int32_t>(std::lround(chassis.position.x * 1000.f));
    rep.state.yMm = static_cast<std::int32_t>(std::lround(chassis.position.y * 1000.f));
    rep.state.zMm = static_cast<std::int32_t>(std::lround(chassis.position.z * 1000.f));
    rep.input = FromCarInput(self.input);
    ++rc1InputSeq_;
    rep.inputSeq = rc1InputSeq_;
    rep.lapHint = static_cast<std::uint8_t>(std::clamp(self.lap, 0, 255));
    rep.contact = 0;

    if (netRole_ == NetRole::Host) {
        netSession_->PublishCar(rep);
    } else {
        netSession_->SendCarReport(rep);
    }
}

}  // namespace apex
