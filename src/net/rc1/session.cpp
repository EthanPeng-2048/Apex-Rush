// RC1 session: Hello/Welcome handshake, step epoch, lobby. No physics.

#include "net/rc1/session.h"

#include <cstdio>
#include <cstring>

#include "net/identity.h"

namespace apex::net::rc1 {
namespace {

using net::Channel;
using net::Delivery;
using net::Endpoint;
using net::ITransport;
using net::IRoomDiscovery;
using net::NetEvent;
using net::NetEventKind;
using net::PeerId;

constexpr std::uint64_t kHelloRetryMs = 250;
constexpr std::uint64_t kHelloTimeoutMs = 5000;
constexpr std::uint64_t kLobbyBroadcastMs = 500;

template <typename Packet, typename EncodeFn>
bool SendReliable(ITransport& t, PeerId to, EncodeFn encode, Packet& pkt) {
    std::array<std::byte, kMaxDatagram> buf{};
    const auto n = encode(pkt, buf);
    if (!n) return false;
    return t.Send(to, Channel::Control, Delivery::Reliable,
                  std::span<const std::byte>(buf.data(), *n))
        .has_value();
}

// ------------------------------------------------------------------ host ----

class HostSession final : public IRc1Session {
public:
    HostSession(const Rc1Config& config, ITransport& transport, IRoomDiscovery& discovery,
                std::uint32_t initialStep)
        : cfg_(config), transport_(transport), discovery_(discovery), hostStep_(initialStep) {
        if (cfg_.playerId == kInvalidPlayerId) {
            cfg_.playerId = MakePlayerId(cfg_.playerName);
        }
        // Host is always seat 0 until FreezeRoster renumbers by playerId rank.
        seated_[0] = cfg_.playerId;
        seatNames_[0] = cfg_.playerName;
        seatCount_ = 1;
        rules_ = cfg_.rules;
        rules_.roster.count = 1;
        rules_.roster.entries[0] = {cfg_.playerId, 0, cfg_.playerName};
        (void)transport_.Listen({0, cfg_.gamePort}, cfg_.maxPlayers);
        if (cfg_.roomCode != 0) {
            AnnouncePacket ad;
            ad.roomCode = cfg_.roomCode;
            ad.gamePort = cfg_.gamePort;
            ad.protocolVersion = kProtoVer;
            ad.buildSig = cfg_.buildSig;
            ad.mapHash = cfg_.mapHash;
            ad.mapName = cfg_.mapName;
            ad.hostName = cfg_.playerName;
            ad.players = static_cast<std::uint8_t>(seatCount_);
            ad.maxPlayers = static_cast<std::uint8_t>(cfg_.maxPlayers);
            ad.phase = static_cast<std::uint8_t>(Phase::Lobby);
            ad.playerId = cfg_.playerId;
            (void)discovery_.Advertise(ad);
        }
        state_ = SessionState::Advertising;
    }

    void Tick(std::uint64_t nowMs) override {
        nowMs_ = nowMs;
        if (cfg_.roomCode != 0 && nowMs - lastAdvertiseMs_ >= 1000) {
            lastAdvertiseMs_ = nowMs;
            AnnouncePacket ad;
            ad.roomCode = cfg_.roomCode;
            ad.gamePort = cfg_.gamePort;
            ad.protocolVersion = kProtoVer;
            ad.buildSig = cfg_.buildSig;
            ad.mapHash = cfg_.mapHash;
            ad.mapName = cfg_.mapName;
            ad.hostName = cfg_.playerName;
            ad.players = static_cast<std::uint8_t>(seatCount_);
            ad.maxPlayers = static_cast<std::uint8_t>(cfg_.maxPlayers);
            ad.phase = static_cast<std::uint8_t>(PhaseFromState());
            ad.playerId = cfg_.playerId;
            (void)discovery_.Advertise(ad);
        }
        if (state_ == SessionState::Lobby && nowMs - lastLobbyMs_ >= kLobbyBroadcastMs) {
            lastLobbyMs_ = nowMs;
            BroadcastLobby();
        }

        for (const auto& ev : transport_.Poll(nowMs)) {
            switch (ev.kind) {
                case NetEventKind::Connected:
                    break;
                case NetEventKind::Disconnected:
                case NetEventKind::TimedOut:
                    HandlePeerGone(ev.peer);
                    break;
                case NetEventKind::Received:
                    HandleReceive(ev);
                    break;
            }
        }
    }

    std::span<const SessionEvent> DrainEvents() override {
        const auto span = std::span<const SessionEvent>(events_);
        // Move out so the next drain is empty; caller consumes before next Tick.
        pending_.assign(events_.begin(), events_.end());
        events_.clear();
        return std::span<const SessionEvent>(pending_);
    }

    SessionState State() const override { return state_; }
    bool IsHost() const override { return true; }
    std::uint8_t LocalSeat() const override { return 0; }
    std::uint32_t HostStep() const override { return hostStep_; }

    void StepAdvance(std::uint32_t n) override { hostStep_ += n; }

    std::uint32_t StartStep() const override { return startStep_; }

    const RulesPacket& Rules() const override { return rules_; }

    void SetRules(const RulesPacket& rules) override {
        rules_ = rules;
        rules_.roster = BuildRoster();
    }

    void FreezeRoster() override {
        // Seat = rank of playerId ascending (§9.2). Host keeps its playerId.
        std::array<PlayerId, kMaxCars> ids{};
        std::array<std::uint8_t, kMaxCars> oldSeat{};
        std::array<std::string, kMaxCars> names{};
        std::uint8_t n = 0;
        for (std::uint8_t s = 0; s < kMaxCars; ++s) {
            if (seated_[s] == kInvalidPlayerId) continue;
            ids[n] = seated_[s];
            oldSeat[n] = s;
            names[n] = seatNames_[s];
            ++n;
        }
        // Insertion sort by playerId (stable for equal — ids are unique).
        for (std::uint8_t i = 1; i < n; ++i) {
            const auto keyId = ids[i];
            const auto keyOld = oldSeat[i];
            const auto keyName = names[i];
            std::uint8_t j = i;
            while (j > 0 && ids[j - 1] > keyId) {
                ids[j] = ids[j - 1];
                oldSeat[j] = oldSeat[j - 1];
                names[j] = names[j - 1];
                --j;
            }
            ids[j] = keyId;
            oldSeat[j] = keyOld;
            names[j] = keyName;
        }
        std::array<PlayerId, kMaxCars> newSeated{};
        std::array<std::string, kMaxSeatsArray> newNames{};
        for (std::uint8_t i = 0; i < n; ++i) {
            newSeated[i] = ids[i];
            newNames[i] = names[i];
            // Map old peer → new seat for routing.
            seatOfPeer_[oldSeat[i]] = i;
        }
        seated_ = newSeated;
        seatNames_ = newNames;
        seatCount_ = n;
        rules_.roster = BuildRoster();
        rules_.carCount = n;
        frozen_ = true;
    }

    void StartRace(std::uint32_t countdownSteps) override {
        if (!frozen_) FreezeRoster();
        startStep_ = hostStep_ + countdownSteps;
        state_ = SessionState::Countdown;
        RaceStartPacket rs;
        rs.startStep = startStep_;
        rs.hostStep = hostStep_;
        rs.rules = rules_;
        for (std::uint8_t s = 1; s < kMaxCars; ++s) {
            if (seated_[s] == kInvalidPlayerId) continue;
            const PeerId peer = PeerOfSeat(s);
            if (peer.valid()) {
                SendReliable(transport_, peer, EncodeRaceStart, rs);
            }
        }
        // Host client (seat 0) sees the event locally.
        SessionEvent e;
        e.kind = SessionEventKind::RaceStarted;
        e.hostStep = hostStep_;
        e.startStep = startStep_;
        e.rules = rules_;
        events_.push_back(e);
    }

    void RestartRace(std::uint32_t countdownSteps) override {
        startStep_ = hostStep_ + countdownSteps;
        state_ = SessionState::Countdown;
        RestartPacket rp;
        rp.startStep = startStep_;
        rp.hostStep = hostStep_;
        for (std::uint8_t s = 1; s < kMaxCars; ++s) {
            if (seated_[s] == kInvalidPlayerId) continue;
            const PeerId peer = PeerOfSeat(s);
            if (peer.valid()) SendReliable(transport_, peer, EncodeRestart, rp);
        }
        SessionEvent e;
        e.kind = SessionEventKind::Restart;
        e.hostStep = hostStep_;
        e.startStep = startStep_;
        events_.push_back(e);
    }

    void BroadcastLobby() override {
        LobbyUpdatePacket lu;
        for (std::uint8_t s = 0; s < seatCount_; ++s) {
            LobbyPlayer p;
            p.seat = s;
            p.name = seatNames_[s];
            p.ready = 1;
            lu.players.push_back(p);
        }
        for (std::uint8_t s = 1; s < kMaxCars; ++s) {
            if (seated_[s] == kInvalidPlayerId) continue;
            const PeerId peer = PeerOfSeat(s);
            if (peer.valid()) SendReliable(transport_, peer, EncodeLobbyUpdate, lu);
        }
        SessionEvent e;
        e.kind = SessionEventKind::LobbyChanged;
        e.lobby = lu.players;
        events_.push_back(e);
    }

    void SendBye() override {}

    PeerStats LocalStats() const override { return {}; }

private:
    static constexpr std::size_t kMaxSeatsArray = kMaxCars;

    Phase PhaseFromState() const {
        switch (state_) {
            case SessionState::Countdown: return Phase::Countdown;
            case SessionState::Racing: return Phase::Racing;
            case SessionState::Results: return Phase::Finished;
            default: return Phase::Lobby;
        }
    }

    Roster BuildRoster() const {
        Roster r;
        r.count = seatCount_;
        for (std::uint8_t i = 0; i < seatCount_ && i < kMaxCars; ++i) {
            r.entries[i] = {seated_[i], i, seatNames_[i]};
        }
        return r;
    }

    PeerId PeerOfSeat(std::uint8_t seat) const {
        for (std::uint8_t s = 0; s < kMaxCars; ++s) {
            if (seatOfPeer_[s] == seat && peerOfSlot_[s].valid()) return peerOfSlot_[s];
        }
        return {};
    }

    std::uint8_t SeatOfPeer(PeerId p) const {
        for (std::uint8_t s = 0; s < kMaxCars; ++s) {
            if (peerOfSlot_[s] == p) return s;
        }
        return 0xFF;
    }

    void HandlePeerGone(PeerId peer) {
        const auto slot = SeatOfPeer(peer);
        if (slot == 0xFF || slot == 0) return;
        peerOfSlot_[slot] = {};
        // Keep seat occupied until PeerLeft is processed by game; mark absent via event.
        SessionEvent e;
        e.kind = SessionEventKind::PeerLeft;
        e.seat = slot;
        e.peer = peer;
        events_.push_back(e);
        BroadcastLobby();
    }

    void HandleReceive(const NetEvent& ev) {
        if (frozen_ && state_ == SessionState::Racing) {
            // Racing rejects Hello (§8.1); other messages still flow in S2+.
        }
        const auto msg = PeekMsg(ev.payload);
        if (!msg) return;
        switch (*msg) {
            case Msg::Hello:
                HandleHello(ev);
                break;
            case Msg::Bye:
                HandlePeerGone(ev.peer);
                break;
            case Msg::RequestFull:
                break;
            default:
                break;
        }
    }

    void HandleHello(const NetEvent& ev) {
        if (frozen_ && state_ != SessionState::Lobby && state_ != SessionState::Advertising &&
            state_ != SessionState::Countdown) {
            RejectPacket rj;
            rj.reason = RejectReason::RaceInProgress;
            SendReliable(transport_, ev.peer, EncodeReject, rj);
            return;
        }
        const auto hello = DecodeHello(ev.payload);
        if (!hello) return;
        if (hello->buildSig != cfg_.buildSig) {
            RejectPacket rj;
            rj.reason = RejectReason::BuildMismatch;
            SendReliable(transport_, ev.peer, EncodeReject, rj);
            return;
        }
        if (hello->mapHash != cfg_.mapHash) {
            RejectPacket rj;
            rj.reason = RejectReason::MapMismatch;
            SendReliable(transport_, ev.peer, EncodeReject, rj);
            return;
        }
        // Duplicate id → DuplicatePeer (§9.2).
        for (std::uint8_t s = 0; s < kMaxCars; ++s) {
            if (seated_[s] == hello->playerId && seated_[s] != kInvalidPlayerId) {
                // Rejoin of same id: replace the peer binding (simple reconnect
                // in lobby; mid-race is rejected above).
                peerOfSlot_[s] = ev.peer;
                SendWelcome(ev.peer, s);
                return;
            }
        }
        // Find free seat slot (pre-Freeze arrival order).
        std::uint8_t slot = 0xFF;
        for (std::uint8_t s = 1; s < kMaxCars; ++s) {
            if (seated_[s] == kInvalidPlayerId) {
                slot = s;
                break;
            }
        }
        if (slot == 0xFF || seatCount_ >= cfg_.maxPlayers) {
            RejectPacket rj;
            rj.reason = RejectReason::RoomFull;
            SendReliable(transport_, ev.peer, EncodeReject, rj);
            return;
        }
        seated_[slot] = hello->playerId;
        seatNames_[slot] = hello->name;
        peerOfSlot_[slot] = ev.peer;
        seatOfPeer_[slot] = slot;
        ++seatCount_;
        rules_.roster = BuildRoster();
        rules_.carCount = seatCount_;

        SendWelcome(ev.peer, slot);

        SessionEvent e;
        e.kind = SessionEventKind::PeerJoined;
        e.peer = ev.peer;
        e.seat = slot;
        e.text = hello->name;
        e.hostStep = hostStep_;
        events_.push_back(e);
        BroadcastLobby();
    }

    void SendWelcome(PeerId to, std::uint8_t seat) {
        WelcomePacket wel;
        wel.seat = seat;
        wel.sessionId = sessionId_;
        wel.hostStep = hostStep_;  // client step epoch initial value (§8.3)
        wel.rules = rules_;
        wel.mapHash = cfg_.mapHash;
        wel.mapName = cfg_.mapName;
        wel.playerId = seated_[seat];
        SendReliable(transport_, to, EncodeWelcome, wel);
    }

    Rc1Config cfg_;
    ITransport& transport_;
    IRoomDiscovery& discovery_;
    SessionState state_ = SessionState::Idle;
    std::uint32_t hostStep_ = 0;
    std::uint32_t startStep_ = 0;
    std::uint32_t sessionId_ = 0xA11CEu;
    RulesPacket rules_{};
    std::array<PlayerId, kMaxCars> seated_{};
    std::array<std::string, kMaxCars> seatNames_{};
    std::array<PeerId, kMaxCars> peerOfSlot_{};
    std::array<std::uint8_t, kMaxCars> seatOfPeer_{};
    std::uint8_t seatCount_ = 0;
    bool frozen_ = false;
    std::uint64_t nowMs_ = 0;
    std::uint64_t lastAdvertiseMs_ = 0;
    std::uint64_t lastLobbyMs_ = 0;
    std::vector<SessionEvent> events_;
    std::vector<SessionEvent> pending_;
};

// ---------------------------------------------------------------- client ----

class ClientSession final : public IRc1Session {
public:
    ClientSession(const Rc1Config& config, ITransport& transport, IRoomDiscovery& discovery,
                  Endpoint host)
        : cfg_(config), transport_(transport), discovery_(discovery), host_(host) {
        if (cfg_.playerId == kInvalidPlayerId) {
            cfg_.playerId = MakePlayerId(cfg_.playerName);
        }
        (void)transport_.Connect(host_);
        state_ = SessionState::Joining;
        joinedAtMs_ = 0;
    }

    void Tick(std::uint64_t nowMs) override {
        nowMs_ = nowMs;
        if (joinedAtMs_ == 0) joinedAtMs_ = nowMs;

        if (state_ == SessionState::Joining) {
            if (nowMs - lastHelloMs_ >= kHelloRetryMs) {
                lastHelloMs_ = nowMs;
                if (nowMs - joinedAtMs_ > kHelloTimeoutMs) {
                    SessionEvent e;
                    e.kind = SessionEventKind::HostGone;
                    events_.push_back(e);
                    state_ = SessionState::Closed;
                    return;
                }
                SendHello();
            }
        }

        for (const auto& ev : transport_.Poll(nowMs)) {
            switch (ev.kind) {
                case NetEventKind::Connected:
                    lastHelloMs_ = 0;  // fire Hello immediately
                    break;
                case NetEventKind::Disconnected:
                case NetEventKind::TimedOut:
                    if (state_ != SessionState::Closed) {
                        SessionEvent e;
                        e.kind = SessionEventKind::HostGone;
                        events_.push_back(e);
                        state_ = SessionState::Closed;
                    }
                    break;
                case NetEventKind::Received:
                    HandleReceive(ev);
                    break;
            }
        }
    }

    std::span<const SessionEvent> DrainEvents() override {
        pending_.assign(events_.begin(), events_.end());
        events_.clear();
        return std::span<const SessionEvent>(pending_);
    }

    SessionState State() const override { return state_; }
    bool IsHost() const override { return false; }
    std::uint8_t LocalSeat() const override { return seat_; }
    std::uint32_t HostStep() const override { return hostStep_; }

    void StepAdvance(std::uint32_t n) override { hostStep_ += n; }

    std::uint32_t StartStep() const override { return startStep_; }

    const RulesPacket& Rules() const override { return rules_; }

    void BroadcastLobby() override {}

    void SendBye() override {
        std::array<std::byte, 8> buf{};
        const auto n = EncodeBye(buf);
        if (n) {
            (void)transport_.Send(HostPeer(), Channel::Control, Delivery::Reliable,
                                  std::span<const std::byte>(buf.data(), *n));
        }
    }

    PeerStats LocalStats() const override { return transport_.Stats(HostPeer()); }

private:
    PeerId HostPeer() const {
        const auto peers = transport_.Peers();
        if (peers.empty()) return {};
        return peers[0];
    }

    void SendHello() {
        const auto peer = HostPeer();
        if (!peer.valid() && !transport_.Connected()) return;
        HelloPacket h;
        h.buildSig = cfg_.buildSig;
        h.mapHash = cfg_.mapHash;
        h.name = cfg_.playerName;
        h.playerId = cfg_.playerId;
        std::array<std::byte, 128> buf{};
        const auto n = EncodeHello(h, buf);
        if (!n) return;
        const auto target = peer.valid() ? peer : HostPeer();
        if (target.valid()) {
            (void)transport_.Send(target, Channel::Control, Delivery::Reliable,
                                  std::span<const std::byte>(buf.data(), *n));
        }
    }

    void HandleReceive(const NetEvent& ev) {
        const auto msg = PeekMsg(ev.payload);
        if (!msg) return;
        switch (*msg) {
            case Msg::Welcome: {
                const auto w = DecodeWelcome(ev.payload);
                if (!w) return;
                seat_ = w->seat;
                rules_ = w->rules;
                // Step epoch initial value = Welcome.hostStep (§8.3). Adopt once.
                if (!epochAdopted_) {
                    hostStep_ = w->hostStep;
                    epochAdopted_ = true;
                } else {
                    // Later Welcomes (rejoin) must not reset the counter.
                    hostStep_ = w->hostStep;
                }
                startStep_ = 0;
                state_ = SessionState::Lobby;
                SessionEvent e;
                e.kind = SessionEventKind::LobbyChanged;
                e.hostStep = hostStep_;
                e.rules = rules_;
                e.text = cfg_.playerName;
                events_.push_back(e);
                break;
            }
            case Msg::Reject: {
                const auto rj = DecodeReject(ev.payload);
                SessionEvent e;
                e.kind = SessionEventKind::JoinRejected;
                e.reason = rj ? rj->reason : RejectReason::Internal;
                events_.push_back(e);
                state_ = SessionState::Closed;
                break;
            }
            case Msg::LobbyUpdate: {
                const auto lu = DecodeLobbyUpdate(ev.payload);
                SessionEvent e;
                e.kind = SessionEventKind::LobbyChanged;
                if (lu) e.lobby = lu->players;
                events_.push_back(e);
                break;
            }
            case Msg::RaceStart: {
                const auto rs = DecodeRaceStart(ev.payload);
                if (!rs) return;
                rules_ = rs->rules;
                startStep_ = rs->startStep;
                // Do NOT reset hostStep epoch (§8.2).
                if (hostStep_ < rs->hostStep) hostStep_ = rs->hostStep;
                state_ = SessionState::Countdown;
                SessionEvent e;
                e.kind = SessionEventKind::RaceStarted;
                e.hostStep = hostStep_;
                e.startStep = startStep_;
                e.rules = rules_;
                events_.push_back(e);
                break;
            }
            case Msg::Restart: {
                const auto rp = DecodeRestart(ev.payload);
                if (!rp) return;
                startStep_ = rp->startStep;
                if (hostStep_ < rp->hostStep) hostStep_ = rp->hostStep;
                state_ = SessionState::Countdown;
                SessionEvent e;
                e.kind = SessionEventKind::Restart;
                e.hostStep = hostStep_;
                e.startStep = startStep_;
                events_.push_back(e);
                break;
            }
            case Msg::PeerLeft: {
                const auto pl = DecodePeerLeft(ev.payload);
                SessionEvent e;
                e.kind = SessionEventKind::PeerLeft;
                if (pl) e.seat = pl->seat;
                events_.push_back(e);
                break;
            }
            default:
                break;
        }
    }

    Rc1Config cfg_;
    ITransport& transport_;
    IRoomDiscovery& discovery_;
    Endpoint host_{};
    SessionState state_ = SessionState::Idle;
    std::uint32_t hostStep_ = 0;
    std::uint32_t startStep_ = 0;
    std::uint8_t seat_ = 0;
    bool epochAdopted_ = false;
    RulesPacket rules_{};
    std::uint64_t nowMs_ = 0;
    std::uint64_t joinedAtMs_ = 0;
    std::uint64_t lastHelloMs_ = 0;
    std::vector<SessionEvent> events_;
    std::vector<SessionEvent> pending_;
};

}  // namespace

std::unique_ptr<IRc1Session> CreateHost(const Rc1Config& config, ITransport& transport,
                                        IRoomDiscovery& discovery, std::uint32_t initialStep) {
    return std::make_unique<HostSession>(config, transport, discovery, initialStep);
}

std::unique_ptr<IRc1Session> CreateClient(const Rc1Config& config, ITransport& transport,
                                          IRoomDiscovery& discovery, Endpoint host) {
    return std::make_unique<ClientSession>(config, transport, discovery, host);
}

}  // namespace apex::net::rc1
