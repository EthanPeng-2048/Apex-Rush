#pragma once

// RC1 session layer (system-rc1.md §8): host/client FSM around Hello/Welcome
// with the step epoch. Isolated from v4 net/session.h — different wire, different
// authority model (owner physics + host state authority).

#include <array>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "net/discovery.h"
#include "net/rc1/step.h"
#include "net/rc1/wire.h"
#include "net/transport.h"

namespace apex::net::rc1 {

enum class SessionState : std::uint8_t {
    Idle = 0,
    Advertising,  // host: room open
    Searching,    // client: not connected
    Joining,      // client: Hello in flight
    Lobby,
    Loading,
    Countdown,
    Racing,
    Results,
    Closed,
};

enum class SessionEventKind : std::uint8_t {
    None = 0,
    PeerJoined,
    PeerLeft,
    JoinRejected,
    LobbyChanged,
    RaceStarted,
    LapComplete,
    PlayerFinished,
    RaceEnded,
    Restart,
    HostGone,
    SessionEnded,
    // 判罚（docs/rules-v3.md §5.2）
    Penalty,
    FlagChanged,
    // S2 data plane
    CarAccepted,     // host: a CarReport was stored into latest
    CarDropped,      // host: seat unknown or step not newer
    WorldUpdated,    // client: Full or Delta applied
};

struct SessionEvent {
    SessionEventKind kind = SessionEventKind::None;
    PeerId peer{};
    std::uint8_t seat = 0;
    std::uint8_t value = 0;
    std::uint32_t ms = 0;
    std::uint32_t bestMs = 0;
    std::uint32_t hostStep = 0;
    std::uint32_t startStep = 0;
    std::uint32_t step = 0;  // CarReport/World step for data-plane events
    std::string text;
    RejectReason reason = RejectReason::Internal;
    RulesPacket rules{};
    std::vector<LobbyPlayer> lobby;
    std::vector<RaceEndEntry> results;
};

struct Rc1Config {
    std::string playerName = "PLAYER";
    PlayerId playerId = kInvalidPlayerId;
    std::uint16_t roomCode = 0;
    std::uint16_t gamePort = net::kGamePortDefault;
    std::uint16_t discoveryPort = net::kDiscoveryPortDefault;
    int maxPlayers = kMaxCars;
    std::uint32_t buildSig = 0;
    std::uint32_t mapHash = 0;
    std::string mapName;
    RulesPacket rules{};
    // Physics rates for the race rules (system-rc1.md §2.6, §12).
    std::uint32_t hz = 240;
    std::uint32_t netHz = 120;
    // §12 local [net] keys (not in buildSig unless noted).
    std::uint32_t staleMs = 300;
    float corrTauMs = 120.f;
    float verifyEps = 0.05f;       // 0 = speed bands (§4.4)
    std::uint8_t contactRunMax = 5;
    std::uint32_t fullHz = 1;
    bool enableTransferVerify = true;  // N3: switch separates verify cost
};

// Host + client sessions share this surface (tick / events / step epoch).
class IRc1Session {
public:
    virtual ~IRc1Session() = default;

    virtual void Tick(std::uint64_t nowMs) = 0;
    virtual std::span<const SessionEvent> DrainEvents() = 0;
    virtual SessionState State() const = 0;
    virtual bool IsHost() const = 0;
    virtual std::uint8_t LocalSeat() const = 0;

    // Step epoch: host owns hostStep; client adopts Welcome.hostStep once, then
    // both advance only via StepAdvance (§2.3). No wall-clock formula.
    virtual std::uint32_t HostStep() const = 0;
    virtual void StepAdvance(std::uint32_t n = 1) = 0;
    virtual std::uint32_t StartStep() const = 0;

    virtual const RulesPacket& Rules() const = 0;
    virtual void SetRules(const RulesPacket& rules) { (void)rules; }
    virtual void FreezeRoster() {}
    virtual void StartRace(std::uint32_t countdownSteps) { (void)countdownSteps; }
    virtual void RestartRace(std::uint32_t countdownSteps) { (void)countdownSteps; }
    virtual void BroadcastLobby() {}
    virtual void SendBye() {}
    // Reliable race events (§7): host → clients.
    virtual void SendLapComplete(const LapCompletePacket&) {}
    virtual void SendPlayerFinished(const PlayerFinishedPacket&) {}
    virtual void SendRaceEnd(const RaceEndPacket&) {}
    // 判罚（docs/rules-v3.md §5.2）：可靠有序，一次事件一个包。
    virtual void SendPenalty(const PenaltyPacket&) {}
    virtual void SendFlagState(const FlagStatePacket&) {}
    virtual void SendPenaltyBoard(const PenaltyBoardPacket&) {}

    // Host: push one seat's authority sample (inbound CarReport → latest → Delta).
    virtual void PublishCar(const CarReport& report) { (void)report; }
    // Client: send own CarReport to host (ch0 seq). Host seat uses PublishCar.
    virtual void SendCarReport(const CarReport& report) { (void)report; }
    // Host: periodic / on-demand full view (join, race start, 1 Hz, RequestFull).
    virtual void PublishFull(const WorldFull& full) { (void)full; }

    // --- data plane (S2) ----------------------------------------------------
    // Host: latest authority sample per seat (empty step=0 means none yet).
    virtual const WorldCar* LatestCar(std::uint8_t seat) const { (void)seat; return nullptr; }
    // Host: build a WorldFull from latest (caller may also PublishFull a custom one).
    virtual WorldFull BuildFull() const { return {}; }
    // Client: last Full/Delta view (nullptr before first packet).
    virtual const WorldFull* ClientWorld() const { return nullptr; }

    virtual PeerStats LocalStats() const = 0;
};

// Host: Listen + advertise `config.roomCode`. hostStep starts at `initialStep`.
std::unique_ptr<IRc1Session> CreateHost(const Rc1Config& config, ITransport& transport,
                                        IRoomDiscovery& discovery,
                                        std::uint32_t initialStep = 0);

// Client: connect to `host`; step epoch adopted from Welcome.
std::unique_ptr<IRc1Session> CreateClient(const Rc1Config& config, ITransport& transport,
                                          IRoomDiscovery& discovery, Endpoint host);

// Advance host/client step counters in lockstep for tests and the sim pump.
// Returns the new step value.
inline std::uint32_t AdvanceSteps(IRc1Session& s, std::uint32_t n = 1) {
    s.StepAdvance(n);
    return s.HostStep();
}

}  // namespace apex::net::rc1
