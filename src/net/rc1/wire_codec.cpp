// RC1 wire codec: pure encode/decode, no IO. See docs/online/system-rc1.md §9.

#include "net/rc1/wire.h"

#include <cmath>
#include <cstring>

namespace apex::net::rc1 {
namespace {

using apex::kPlayerNameBytes;

class Writer {
public:
    explicit Writer(std::span<std::byte> out) : out_(out) {}

    bool ok() const { return ok_; }
    std::size_t size() const { return n_; }

    void u8(std::uint8_t v) {
        if (!ok_) return;
        if (n_ >= out_.size()) {
            ok_ = false;
            return;
        }
        out_[n_++] = static_cast<std::byte>(v);
    }
    void i8(std::int8_t v) { u8(static_cast<std::uint8_t>(v)); }
    void u16(std::uint16_t v) {
        u8(static_cast<std::uint8_t>(v));
        u8(static_cast<std::uint8_t>(v >> 8));
    }
    void i16(std::int16_t v) { u16(static_cast<std::uint16_t>(v)); }
    void u32(std::uint32_t v) {
        u16(static_cast<std::uint16_t>(v));
        u16(static_cast<std::uint16_t>(v >> 16));
    }
    void i32(std::int32_t v) { u32(static_cast<std::uint32_t>(v)); }
    void u64(std::uint64_t v) {
        u32(static_cast<std::uint32_t>(v));
        u32(static_cast<std::uint32_t>(v >> 32));
    }
    void f32(float f) {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &f, sizeof(bits));
        u32(bits);
    }
    void fixedStr(const std::string& s, std::size_t n) {
        const std::size_t copy = std::min(n > 0 ? n - 1 : 0, s.size());
        for (std::size_t i = 0; i < copy; ++i) u8(static_cast<std::uint8_t>(s[i]));
        for (std::size_t i = copy; i < n; ++i) u8(0);
    }

private:
    std::span<std::byte> out_;
    std::size_t n_ = 0;
    bool ok_ = true;
};

class Reader {
public:
    explicit Reader(std::span<const std::byte> in) : in_(in) {}

    bool ok() const { return ok_; }
    bool done() const { return ok_ && i_ == in_.size(); }
    std::size_t remaining() const { return i_ <= in_.size() ? in_.size() - i_ : 0; }

    std::uint8_t u8() {
        if (!ok_ || i_ >= in_.size()) {
            ok_ = false;
            return 0;
        }
        return static_cast<std::uint8_t>(in_[i_++]);
    }
    std::int8_t i8() { return static_cast<std::int8_t>(u8()); }
    std::uint16_t u16() {
        const std::uint16_t lo = u8();
        const std::uint16_t hi = u8();
        return static_cast<std::uint16_t>(lo | (hi << 8));
    }
    std::int16_t i16() { return static_cast<std::int16_t>(u16()); }
    std::uint32_t u32() {
        const std::uint32_t lo = u16();
        const std::uint32_t hi = u16();
        return lo | (hi << 16);
    }
    std::int32_t i32() { return static_cast<std::int32_t>(u32()); }
    std::uint64_t u64() {
        const std::uint64_t lo = u32();
        const std::uint64_t hi = u32();
        return lo | (hi << 32);
    }
    float f32() {
        const std::uint32_t bits = u32();
        float f = 0.f;
        std::memcpy(&f, &bits, sizeof(f));
        if (!std::isfinite(f)) ok_ = false;
        return f;
    }
    std::string fixedStr(std::size_t n) {
        std::string s;
        s.reserve(n);
        for (std::size_t i = 0; i < n; ++i) {
            const char c = static_cast<char>(u8());
            if (c != '\0' && s.size() == i) s.push_back(c);
        }
        return s;
    }

private:
    std::span<const std::byte> in_;
    std::size_t i_ = 0;
    bool ok_ = true;
};

void PutHeader(Writer& w, Msg msg) {
    w.u8(kProtoVer);
    w.u8(static_cast<std::uint8_t>(msg));
}

// Returns false if version/msg mismatch or body truncated.
bool TakeHeader(Reader& r, Msg expect) {
    const auto ver = r.u8();
    const auto msg = r.u8();
    if (ver != kProtoVer || msg != static_cast<std::uint8_t>(expect)) {
        return false;
    }
    return r.ok();
}

void PutNetCarState(Writer& w, const NetCarState& s) {
    w.i32(s.xMm);
    w.i32(s.yMm);
    w.i32(s.zMm);
    w.i16(s.qx);
    w.i16(s.qy);
    w.i16(s.qz);
    w.u8(s.wSign);
    w.i16(s.vx);
    w.i16(s.vy);
    w.i16(s.vz);
    w.i16(s.wx);
    w.i16(s.wy);
    w.i16(s.wz);
    w.u8(s.grounded);
    for (int i = 0; i < 4; ++i) w.u8(s.travel[i]);
    for (int i = 0; i < 4; ++i) w.i8(s.slipRatio[i]);
    for (int i = 0; i < 4; ++i) w.i8(s.slipAngle[i]);
    for (int i = 0; i < 4; ++i) w.i16(s.omega[i]);
    for (int i = 0; i < 4; ++i) w.u8(s.wear[i]);
    for (int i = 0; i < 4; ++i) w.i8(s.tempC[i]);
    w.u16(s.rpm);
    w.u8(s.gear);
    w.u8(s.ersCharge);
    w.u8(s.flags);
    w.u8(s.wingMode);
    w.u8(s.shiftTimer);
    w.u8(s.drsDelay);
    w.u16(s.ersDeploy);
}

NetCarState GetNetCarState(Reader& r) {
    NetCarState s;
    s.xMm = r.i32();
    s.yMm = r.i32();
    s.zMm = r.i32();
    s.qx = r.i16();
    s.qy = r.i16();
    s.qz = r.i16();
    s.wSign = r.u8();
    s.vx = r.i16();
    s.vy = r.i16();
    s.vz = r.i16();
    s.wx = r.i16();
    s.wy = r.i16();
    s.wz = r.i16();
    s.grounded = r.u8();
    for (int i = 0; i < 4; ++i) s.travel[i] = r.u8();
    for (int i = 0; i < 4; ++i) s.slipRatio[i] = r.i8();
    for (int i = 0; i < 4; ++i) s.slipAngle[i] = r.i8();
    for (int i = 0; i < 4; ++i) s.omega[i] = r.i16();
    for (int i = 0; i < 4; ++i) s.wear[i] = r.u8();
    for (int i = 0; i < 4; ++i) s.tempC[i] = r.i8();
    s.rpm = r.u16();
    s.gear = r.u8();
    s.ersCharge = r.u8();
    s.flags = r.u8();
    s.wingMode = r.u8();
    s.shiftTimer = r.u8();
    s.drsDelay = r.u8();
    s.ersDeploy = r.u16();
    return s;
}

void PutInput(Writer& w, const NetInputFrame& f) {
    w.u8(f.throttle);
    w.u8(f.brake);
    w.i8(f.steer);
    w.u8(f.buttons);
    w.u16(f.drsPress);
    w.u16(f.wingPress);
    w.u16(f.overtakePress);
}

NetInputFrame GetInput(Reader& r) {
    NetInputFrame f;
    f.throttle = r.u8();
    f.brake = r.u8();
    f.steer = r.i8();
    f.buttons = r.u8();
    f.drsPress = r.u16();
    f.wingPress = r.u16();
    f.overtakePress = r.u16();
    return f;
}

void PutWorldCar(Writer& w, const WorldCar& c) {
    w.u8(c.seat);
    w.u32(c.step);
    PutNetCarState(w, c.state);
    PutInput(w, c.input);
    w.u16(c.inputSeq);
    w.u8(c.absent);
}

WorldCar GetWorldCar(Reader& r) {
    WorldCar c;
    c.seat = r.u8();
    c.step = r.u32();
    c.state = GetNetCarState(r);
    c.input = GetInput(r);
    c.inputSeq = r.u16();
    c.absent = r.u8();
    return c;
}

template <typename P, typename F>
std::expected<std::size_t, NetError> EncodeBody(const P& p, std::span<std::byte> out, Msg msg,
                                                F&& putBody) {
    Writer w(out);
    PutHeader(w, msg);
    putBody(w, p);
    if (!w.ok()) return std::unexpected(NetError::PayloadTooLarge);
    return w.size();
}

template <typename P, typename F>
std::expected<P, NetError> DecodeBody(std::span<const std::byte> in, Msg msg, F&& getBody) {
    Reader r(in);
    if (!TakeHeader(r, msg)) return std::unexpected(NetError::Malformed);
    P p = getBody(r);
    if (!r.ok() || !r.done()) return std::unexpected(NetError::Malformed);
    return p;
}

void PutRules(Writer& w, const RulesPacket& r) {
    w.u8(r.laps);
    w.u8(r.carCount);
    w.u8(r.damage);
    w.u8(r.seasonBits);
    w.u8(r.absLevel);
    w.u8(r.tcLevel);
    w.u8(r.escLevel);
    w.u8(r.steerLevel);
    w.u8(r.snapshotHz);
    w.u8(r.roster.count);
    for (std::uint8_t i = 0; i < r.roster.count && i < kMaxCars; ++i) {
        const auto& e = r.roster.entries[static_cast<std::size_t>(i)];
        w.u64(e.playerId);
        w.u8(e.seat);
        w.fixedStr(e.name, kPlayerNameBytes);
    }
}

RulesPacket GetRules(Reader& r) {
    RulesPacket out;
    out.laps = r.u8();
    out.carCount = r.u8();
    out.damage = r.u8();
    out.seasonBits = r.u8();
    out.absLevel = r.u8();
    out.tcLevel = r.u8();
    out.escLevel = r.u8();
    out.steerLevel = r.u8();
    out.snapshotHz = r.u8();
    out.roster.count = r.u8();
    if (out.roster.count > kMaxCars) return out;
    for (std::uint8_t i = 0; i < out.roster.count; ++i) {
        auto& e = out.roster.entries[static_cast<std::size_t>(i)];
        e.playerId = r.u64();
        e.seat = r.u8();
        e.name = r.fixedStr(kPlayerNameBytes);
    }
    return out;
}

}  // namespace

// --------------------------------------------------------------- codecs ----

std::expected<std::size_t, NetError> EncodeCarReport(const CarReport& p, std::span<std::byte> out) {
    return EncodeBody(p, out, Msg::CarReport, [](Writer& w, const CarReport& c) {
        w.u8(c.seat);
        w.u32(c.step);
        w.u8(c.phase);
        PutNetCarState(w, c.state);
        PutInput(w, c.input);
        w.u16(c.inputSeq);
        w.u8(c.lapHint);
        w.u8(c.contact);
    });
}

std::expected<CarReport, NetError> DecodeCarReport(std::span<const std::byte> in) {
    return DecodeBody<CarReport>(in, Msg::CarReport, [](Reader& r) {
        CarReport c;
        c.seat = r.u8();
        c.step = r.u32();
        c.phase = r.u8();
        c.state = GetNetCarState(r);
        c.input = GetInput(r);
        c.inputSeq = r.u16();
        c.lapHint = r.u8();
        c.contact = r.u8();
        return c;
    });
}

std::expected<std::size_t, NetError> EncodeWorldFull(const WorldFull& p,
                                                     std::span<std::byte> out) {
    return EncodeBody(p, out, Msg::WorldFull, [](Writer& w, const WorldFull& f) {
        w.u32(f.hostStep);
        w.u8(f.phase);
        w.u32(f.startStep);
        w.u8(f.count);
        const std::uint8_t n = f.count > kMaxCars ? static_cast<std::uint8_t>(kMaxCars) : f.count;
        for (std::uint8_t i = 0; i < n; ++i) PutWorldCar(w, f.cars[i]);
    });
}

std::expected<WorldFull, NetError> DecodeWorldFull(std::span<const std::byte> in) {
    return DecodeBody<WorldFull>(in, Msg::WorldFull, [](Reader& r) {
        WorldFull f;
        f.hostStep = r.u32();
        f.phase = r.u8();
        f.startStep = r.u32();
        f.count = r.u8();
        if (f.count > kMaxCars) {
            // Force Malformed: consume past end / leave trailing bytes.
            (void)r.u8();
            return f;
        }
        for (std::uint8_t i = 0; i < f.count; ++i) f.cars[i] = GetWorldCar(r);
        return f;
    });
}

std::expected<std::size_t, NetError> EncodeWorldDelta(const WorldDelta& p,
                                                      std::span<std::byte> out) {
    return EncodeBody(p, out, Msg::WorldDelta, [](Writer& w, const WorldDelta& d) {
        w.u32(d.hostStep);
        PutWorldCar(w, d.car);
    });
}

std::expected<WorldDelta, NetError> DecodeWorldDelta(std::span<const std::byte> in) {
    return DecodeBody<WorldDelta>(in, Msg::WorldDelta, [](Reader& r) {
        WorldDelta d;
        d.hostStep = r.u32();
        d.car = GetWorldCar(r);
        return d;
    });
}

std::expected<std::size_t, NetError> EncodeHello(const HelloPacket& p,
                                                 std::span<std::byte> out) {
    return EncodeBody(p, out, Msg::Hello, [](Writer& w, const HelloPacket& h) {
        w.u32(h.buildSig);
        w.u32(h.mapHash);
        w.fixedStr(h.name, kPlayerNameBytes);
        w.u8(h.colorPref);
        w.u64(h.playerId);
    });
}

std::expected<HelloPacket, NetError> DecodeHello(std::span<const std::byte> in) {
    return DecodeBody<HelloPacket>(in, Msg::Hello, [](Reader& r) {
        HelloPacket h;
        h.buildSig = r.u32();
        h.mapHash = r.u32();
        h.name = r.fixedStr(kPlayerNameBytes);
        h.colorPref = r.u8();
        h.playerId = r.u64();
        return h;
    });
}

std::expected<std::size_t, NetError> EncodeWelcome(const WelcomePacket& p,
                                                   std::span<std::byte> out) {
    return EncodeBody(p, out, Msg::Welcome, [](Writer& w, const WelcomePacket& wel) {
        w.u8(wel.seat);
        w.u32(wel.sessionId);
        w.u32(wel.hostStep);
        PutRules(w, wel.rules);
        w.u32(wel.mapHash);
        w.fixedStr(wel.mapName, kMapNameBytes);
        w.f32(wel.gridPos[0]);
        w.f32(wel.gridPos[1]);
        w.f32(wel.gridPos[2]);
        w.u16(wel.gridYaw);
        w.u64(wel.playerId);
    });
}

std::expected<WelcomePacket, NetError> DecodeWelcome(std::span<const std::byte> in) {
    return DecodeBody<WelcomePacket>(in, Msg::Welcome, [](Reader& r) {
        WelcomePacket wel;
        wel.seat = r.u8();
        wel.sessionId = r.u32();
        wel.hostStep = r.u32();
        wel.rules = GetRules(r);
        wel.mapHash = r.u32();
        wel.mapName = r.fixedStr(kMapNameBytes);
        wel.gridPos[0] = r.f32();
        wel.gridPos[1] = r.f32();
        wel.gridPos[2] = r.f32();
        wel.gridYaw = r.u16();
        wel.playerId = r.u64();
        return wel;
    });
}

std::expected<std::size_t, NetError> EncodeReject(const RejectPacket& p,
                                                  std::span<std::byte> out) {
    return EncodeBody(p, out, Msg::Reject, [](Writer& w, const RejectPacket& rj) {
        w.u8(static_cast<std::uint8_t>(rj.reason));
        w.u8(rj.detail);
    });
}

std::expected<RejectPacket, NetError> DecodeReject(std::span<const std::byte> in) {
    return DecodeBody<RejectPacket>(in, Msg::Reject, [](Reader& r) {
        RejectPacket rj;
        rj.reason = static_cast<RejectReason>(r.u8());
        rj.detail = r.u8();
        return rj;
    });
}

std::expected<std::size_t, NetError> EncodeLobbyUpdate(const LobbyUpdatePacket& p,
                                                       std::span<std::byte> out) {
    return EncodeBody(p, out, Msg::LobbyUpdate, [](Writer& w, const LobbyUpdatePacket& lu) {
        const std::uint8_t n =
            lu.players.size() > kMaxCars ? static_cast<std::uint8_t>(kMaxCars)
                                         : static_cast<std::uint8_t>(lu.players.size());
        w.u8(n);
        for (std::uint8_t i = 0; i < n; ++i) {
            const auto& pl = lu.players[i];
            w.u8(pl.seat);
            w.fixedStr(pl.name, kPlayerNameBytes);
            w.u8(pl.color);
            w.u8(pl.ready);
        }
    });
}

std::expected<LobbyUpdatePacket, NetError> DecodeLobbyUpdate(std::span<const std::byte> in) {
    return DecodeBody<LobbyUpdatePacket>(in, Msg::LobbyUpdate, [](Reader& r) {
        LobbyUpdatePacket lu;
        const auto n = r.u8();
        if (n > kMaxCars) return lu;
        for (std::uint8_t i = 0; i < n; ++i) {
            LobbyPlayer pl;
            pl.seat = r.u8();
            pl.name = r.fixedStr(kPlayerNameBytes);
            pl.color = r.u8();
            pl.ready = r.u8();
            lu.players.push_back(pl);
        }
        return lu;
    });
}

std::expected<std::size_t, NetError> EncodeRaceStart(const RaceStartPacket& p,
                                                     std::span<std::byte> out) {
    return EncodeBody(p, out, Msg::RaceStart, [](Writer& w, const RaceStartPacket& rs) {
        w.u32(rs.startStep);
        w.u32(rs.hostStep);
        PutRules(w, rs.rules);
    });
}

std::expected<RaceStartPacket, NetError> DecodeRaceStart(std::span<const std::byte> in) {
    return DecodeBody<RaceStartPacket>(in, Msg::RaceStart, [](Reader& r) {
        RaceStartPacket rs;
        rs.startStep = r.u32();
        rs.hostStep = r.u32();
        rs.rules = GetRules(r);
        return rs;
    });
}

std::expected<std::size_t, NetError> EncodeLapComplete(const LapCompletePacket& p,
                                                       std::span<std::byte> out) {
    return EncodeBody(p, out, Msg::LapComplete, [](Writer& w, const LapCompletePacket& lc) {
        w.u8(lc.seat);
        w.u8(lc.lap);
        w.u32(lc.lapTimeMs);
        w.u32(lc.bestLapMs);
        w.u32(lc.step);
        w.u8(lc.invalid);
    });
}

std::expected<LapCompletePacket, NetError> DecodeLapComplete(std::span<const std::byte> in) {
    return DecodeBody<LapCompletePacket>(in, Msg::LapComplete, [](Reader& r) {
        LapCompletePacket lc;
        lc.seat = r.u8();
        lc.lap = r.u8();
        lc.lapTimeMs = r.u32();
        lc.bestLapMs = r.u32();
        lc.step = r.u32();
        lc.invalid = r.u8();
        return lc;
    });
}

std::expected<std::size_t, NetError> EncodePlayerFinished(const PlayerFinishedPacket& p,
                                                          std::span<std::byte> out) {
    return EncodeBody(p, out, Msg::PlayerFinished,
                      [](Writer& w, const PlayerFinishedPacket& pf) {
                          w.u8(pf.seat);
                          w.u8(pf.position);
                          w.u32(pf.raceTimeMs);
                          w.u32(pf.bestLapMs);
                          w.u32(pf.step);
                      });
}

std::expected<PlayerFinishedPacket, NetError> DecodePlayerFinished(
    std::span<const std::byte> in) {
    return DecodeBody<PlayerFinishedPacket>(in, Msg::PlayerFinished, [](Reader& r) {
        PlayerFinishedPacket pf;
        pf.seat = r.u8();
        pf.position = r.u8();
        pf.raceTimeMs = r.u32();
        pf.bestLapMs = r.u32();
        pf.step = r.u32();
        return pf;
    });
}

std::expected<std::size_t, NetError> EncodeRaceEnd(const RaceEndPacket& p,
                                                   std::span<std::byte> out) {
    return EncodeBody(p, out, Msg::RaceEnd, [](Writer& w, const RaceEndPacket& re) {
        w.u32(re.step);
        const std::uint8_t n =
            re.entries.size() > kMaxCars ? static_cast<std::uint8_t>(kMaxCars)
                                         : static_cast<std::uint8_t>(re.entries.size());
        w.u8(n);
        for (std::uint8_t i = 0; i < n; ++i) {
            const auto& e = re.entries[i];
            w.u8(e.seat);
            w.u8(e.position);
            w.u8(e.finished);
            w.u32(e.raceTimeMs);
            w.u32(e.bestLapMs);
        }
    });
}

std::expected<RaceEndPacket, NetError> DecodeRaceEnd(std::span<const std::byte> in) {
    return DecodeBody<RaceEndPacket>(in, Msg::RaceEnd, [](Reader& r) {
        RaceEndPacket re;
        re.step = r.u32();
        const auto n = r.u8();
        if (n > kMaxCars) return re;
        for (std::uint8_t i = 0; i < n; ++i) {
            RaceEndEntry e;
            e.seat = r.u8();
            e.position = r.u8();
            e.finished = r.u8();
            e.raceTimeMs = r.u32();
            e.bestLapMs = r.u32();
            re.entries.push_back(e);
        }
        return re;
    });
}

std::expected<std::size_t, NetError> EncodePeerLeft(const PeerLeftPacket& p,
                                                    std::span<std::byte> out) {
    return EncodeBody(p, out, Msg::PeerLeft, [](Writer& w, const PeerLeftPacket& pl) {
        w.u8(pl.seat);
        w.u8(pl.reason);
    });
}

std::expected<PeerLeftPacket, NetError> DecodePeerLeft(std::span<const std::byte> in) {
    return DecodeBody<PeerLeftPacket>(in, Msg::PeerLeft, [](Reader& r) {
        PeerLeftPacket pl;
        pl.seat = r.u8();
        pl.reason = r.u8();
        return pl;
    });
}

std::expected<std::size_t, NetError> EncodeRestart(const RestartPacket& p,
                                                   std::span<std::byte> out) {
    return EncodeBody(p, out, Msg::Restart, [](Writer& w, const RestartPacket& rs) {
        w.u32(rs.startStep);
        w.u32(rs.hostStep);
    });
}

std::expected<RestartPacket, NetError> DecodeRestart(std::span<const std::byte> in) {
    return DecodeBody<RestartPacket>(in, Msg::Restart, [](Reader& r) {
        RestartPacket rs;
        rs.startStep = r.u32();
        rs.hostStep = r.u32();
        return rs;
    });
}

std::expected<std::size_t, NetError> EncodeSessionEnd(const SessionEndPacket& p,
                                                      std::span<std::byte> out) {
    return EncodeBody(p, out, Msg::SessionEnd, [](Writer& w, const SessionEndPacket& se) {
        w.u8(se.reason);
    });
}

std::expected<SessionEndPacket, NetError> DecodeSessionEnd(std::span<const std::byte> in) {
    return DecodeBody<SessionEndPacket>(in, Msg::SessionEnd, [](Reader& r) {
        SessionEndPacket se;
        se.reason = r.u8();
        return se;
    });
}

std::expected<std::size_t, NetError> EncodeTimeSync(const TimeSyncPacket& p,
                                                    std::span<std::byte> out) {
    return EncodeBody(p, out, Msg::TimeSync, [](Writer& w, const TimeSyncPacket& ts) {
        w.u32(ts.hostStep);
    });
}

std::expected<TimeSyncPacket, NetError> DecodeTimeSync(std::span<const std::byte> in) {
    return DecodeBody<TimeSyncPacket>(in, Msg::TimeSync, [](Reader& r) {
        TimeSyncPacket ts;
        ts.hostStep = r.u32();
        return ts;
    });
}

std::expected<std::size_t, NetError> EncodeRequestFull(const RequestFullPacket& p,
                                                       std::span<std::byte> out) {
    return EncodeBody(p, out, Msg::RequestFull, [](Writer& w, const RequestFullPacket& rf) {
        w.u8(rf.reason);
    });
}

std::expected<RequestFullPacket, NetError> DecodeRequestFull(std::span<const std::byte> in) {
    return DecodeBody<RequestFullPacket>(in, Msg::RequestFull, [](Reader& r) {
        RequestFullPacket rf;
        rf.reason = r.u8();
        return rf;
    });
}

std::expected<std::size_t, NetError> EncodeBye(std::span<std::byte> out) {
    if (out.size() < kMsgHeaderBytes) return std::unexpected(NetError::PayloadTooLarge);
    Writer w(out);
    PutHeader(w, Msg::Bye);
    if (!w.ok()) return std::unexpected(NetError::PayloadTooLarge);
    return w.size();
}

// ---- 判罚报文（docs/rules-v3.md §5.2）--------------------------------------

std::expected<std::size_t, NetError> EncodePenalty(const PenaltyPacket& p,
                                                   std::span<std::byte> out) {
    return EncodeBody(p, out, Msg::Penalty, [](Writer& w, const PenaltyPacket& pen) {
        w.u8(pen.seat);
        w.u8(pen.kind);
        w.u8(pen.penalty);
        w.u8(pen.lap);
        w.u16(pen.value);
        w.u32(pen.step);
    });
}

std::expected<PenaltyPacket, NetError> DecodePenalty(std::span<const std::byte> in) {
    return DecodeBody<PenaltyPacket>(in, Msg::Penalty, [](Reader& r) {
        PenaltyPacket pen;
        pen.seat = r.u8();
        pen.kind = r.u8();
        pen.penalty = r.u8();
        pen.lap = r.u8();
        pen.value = r.u16();
        pen.step = r.u32();
        return pen;
    });
}

std::expected<std::size_t, NetError> EncodeFlagState(const FlagStatePacket& p,
                                                     std::span<std::byte> out) {
    return EncodeBody(p, out, Msg::FlagState, [](Writer& w, const FlagStatePacket& f) {
        w.u16(f.sectorMask);
        w.u8(f.kind);
        w.u8(f.reserved);
        w.u32(f.hostStep);
    });
}

std::expected<FlagStatePacket, NetError> DecodeFlagState(std::span<const std::byte> in) {
    return DecodeBody<FlagStatePacket>(in, Msg::FlagState, [](Reader& r) {
        FlagStatePacket f;
        f.sectorMask = r.u16();
        f.kind = r.u8();
        f.reserved = r.u8();
        f.hostStep = r.u32();
        return f;
    });
}

std::expected<std::size_t, NetError> EncodePenaltyBoard(const PenaltyBoardPacket& p,
                                                        std::span<std::byte> out) {
    return EncodeBody(p, out, Msg::PenaltyBoard, [](Writer& w, const PenaltyBoardPacket& b) {
        const std::uint8_t count =
            std::min<std::uint8_t>(b.count, static_cast<std::uint8_t>(kMaxCars));
        w.u8(count);
        for (std::uint8_t i = 0; i < count; ++i) {
            const PenaltyBoardEntry& e = b.entries[i];
            w.u8(e.seat);
            w.u8(e.position);
            w.u32(e.totalMs);
            w.u8(e.status);
        }
    });
}

std::expected<PenaltyBoardPacket, NetError> DecodePenaltyBoard(std::span<const std::byte> in) {
    return DecodeBody<PenaltyBoardPacket>(in, Msg::PenaltyBoard, [](Reader& r) {
        PenaltyBoardPacket b;
        b.count = r.u8();
        // count 超出 8 时不再读条目：DecodeBody 的 done() 检查会把剩下的字节判成
        // Malformed（结尾残余 = 拒绝），所以这一条不会静默通过。
        if (b.count > kMaxCars) {
            b.count = 0;
            return b;
        }
        for (std::uint8_t i = 0; i < b.count; ++i) {
            PenaltyBoardEntry& e = b.entries[i];
            e.seat = r.u8();
            e.position = r.u8();
            e.totalMs = r.u32();
            e.status = r.u8();
        }
        return b;
    });
}

std::expected<Msg, NetError> PeekMsg(std::span<const std::byte> in) {
    if (in.size() < kMsgHeaderBytes) return std::unexpected(NetError::Malformed);
    if (static_cast<std::uint8_t>(in[0]) != kProtoVer) {
        return std::unexpected(NetError::UnsupportedVersion);
    }
    return static_cast<Msg>(static_cast<std::uint8_t>(in[1]));
}

}  // namespace apex::net::rc1
