// --rc1-selftest: RC1-patch2 pure protocol + step checks. No sockets, no window.

#include <array>
#include <cstdio>
#include <cstring>
#include <vector>

#include "net/rc1/rc1_selftest.h"
#include "net/rc1/absent.h"
#include "net/rc1/remote_car.h"
#include "net/rc1/scoring.h"
#include "net/rc1/session.h"
#include "net/rc1/step.h"
#include "net/rc1/verify.h"
#include "net/rc1/wire.h"
#include "net/discovery.h"
#include "net/transport.h"

namespace {

int g_failures = 0;

void Check(bool ok, const char* what) {
    if (!ok) {
        std::printf("  FAIL %s\n", what);
        ++g_failures;
    }
}

std::vector<std::byte> ToBytes(std::span<const std::byte> s) { return {s.begin(), s.end()}; }

void TestStepAxis() {
    using namespace apex::net::rc1;
    std::printf("[step]\n");

    Check(Newer(1, 0), "Newer(1,0)");
    Check(!Newer(0, 1), "!Newer(0,1)");
    Check(!Newer(5, 5), "!Newer(same)");
    // Wrap: 0 is newer than 0xFFFFFFFF by 1.
    Check(Newer(0, 0xFFFFFFFFu), "Newer wrap 0 > max");
    Check(!Newer(0xFFFFFFFFu, 0), "!Newer wrap max > 0");
    Check(StepDelta(10, 4) == 6, "StepDelta positive");
    Check(StepDelta(4, 10) == -6, "StepDelta negative");

    StepClock clock(1.0 / 240.0);
    int total = 0;
    for (int i = 0; i < 240; ++i) total += clock.Advance(1.0 / 240.0);
    Check(total == 240, "StepClock 240 advances of dt → 240 steps");

    Check(SamplesPerReport(240, 120) == 2, "spr 240/120 = 2");
    Check(SamplesPerReport(240, 60) == 4, "spr 240/60 = 4");
    Check(IsReportStep(0, 2) && !IsReportStep(1, 2) && IsReportStep(2, 2), "report grid % spr");
}

void TestCarReportRoundTrip() {
    using namespace apex::net::rc1;
    std::printf("[codec/carreport]\n");
    std::array<std::byte, 512> buf{};

    CarReport in;
    in.seat = 3;
    in.step = 0x01020304u;
    in.phase = static_cast<std::uint8_t>(Phase::Racing);
    in.state.xMm = 1'234'567;
    in.state.yMm = -42;
    in.state.zMm = 99;
    in.state.qx = 100;
    in.state.qy = -200;
    in.state.qz = 300;
    in.state.wSign = 1;
    in.state.vx = 5000;
    in.state.rpm = 8421;
    in.state.gear = 5;
    in.state.flags = 0x07;
    in.state.grounded = 0b0011;
    in.state.travel[0] = 128;
    in.state.slipRatio[2] = -17;
    in.state.omega[3] = -1234;
    in.state.wear[1] = 200;
    in.state.tempC[0] = 40;
    in.input.throttle = 200;
    in.input.brake = 0;
    in.input.steer = -64;
    in.input.buttons = 1;
    in.input.drsPress = 9;
    in.input.wingPress = 2;
    in.input.overtakePress = 1;
    in.inputSeq = 77;
    in.lapHint = 2;
    in.contact = 1;

    const auto n = EncodeCarReport(in, buf);
    Check(n.has_value(), "CarReport encodes");
    if (!n) return;
    Check(*n == kMsgHeaderBytes + kCarReportBodyBytes, "CarReport size pinned");
    Check(*n <= 200, "CarReport ≤ 200 B");

    const auto back = DecodeCarReport(std::span<const std::byte>(buf.data(), *n));
    Check(back.has_value(), "CarReport decodes");
    if (!back) return;
    Check(back->seat == in.seat && back->step == in.step, "CarReport seat/step");
    Check(back->state.xMm == in.state.xMm && back->state.yMm == in.state.yMm, "CarReport pos");
    Check(back->state.rpm == in.state.rpm && back->state.gear == in.state.gear, "CarReport rpm/gear");
    Check(back->state.grounded == in.state.grounded, "CarReport grounded");
    Check(back->state.omega[3] == in.state.omega[3], "CarReport omega");
    Check(back->input.throttle == in.input.throttle && back->input.steer == in.input.steer,
          "CarReport input");
    Check(back->inputSeq == in.inputSeq && back->contact == in.contact, "CarReport seq/contact");

    // Truncation / trailing garbage / wrong version.
    Check(!DecodeCarReport(std::span<const std::byte>(buf.data(), 8)).has_value(),
          "CarReport truncation rejected");
    buf[*n] = std::byte{0};
    Check(!DecodeCarReport(std::span<const std::byte>(buf.data(), *n + 1)).has_value(),
          "CarReport trailing rejected");
    buf[0] = std::byte{0x10};  // wrong protoVer (v4)
    Check(!DecodeCarReport(std::span<const std::byte>(buf.data(), *n)).has_value(),
          "CarReport wrong protoVer rejected");
}

void TestWorldFullRoundTrip() {
    using namespace apex::net::rc1;
    std::printf("[codec/worldfull]\n");
    std::array<std::byte, kMaxDatagram> buf{};

    WorldFull in;
    in.hostStep = 1000;
    in.phase = static_cast<std::uint8_t>(Phase::Countdown);
    in.startStep = 1240;
    in.count = 3;
    for (std::uint8_t i = 0; i < 3; ++i) {
        auto& c = in.cars[i];
        c.seat = i;
        c.step = 900 + i;
        c.state.xMm = 1000 * (i + 1);
        c.state.rpm = 7000 + i;
        c.input.throttle = static_cast<std::uint8_t>(50 + i);
        c.inputSeq = static_cast<std::uint16_t>(10 + i);
        c.absent = (i == 2) ? 1 : 0;
    }

    const auto n = EncodeWorldFull(in, buf);
    Check(n.has_value(), "WorldFull encodes");
    if (!n) return;
    const std::size_t expect3 = kMsgHeaderBytes + 4 + 1 + 4 + 1 + 3 * kWorldCarBytes;
    Check(*n == expect3, "WorldFull size for 3 cars");
    Check(*n <= kMaxDatagram, "WorldFull ≤ 1200");

    const auto back = DecodeWorldFull(std::span<const std::byte>(buf.data(), *n));
    Check(back.has_value(), "WorldFull decodes");
    if (!back) return;
    Check(back->hostStep == in.hostStep && back->count == 3, "WorldFull header");
    Check(back->cars[2].absent == 1 && back->cars[0].absent == 0, "WorldFull absent");
    Check(back->cars[1].state.xMm == in.cars[1].state.xMm, "WorldFull state");

    // Full 8-car budget still fits.
    in.count = kMaxCars;
    const auto n8 = EncodeWorldFull(in, buf);
    Check(n8.has_value() && *n8 <= kMaxDatagram, "WorldFull 8 cars fits MTU");
}

void TestHelloWelcome() {
    using namespace apex::net::rc1;
    std::printf("[codec/hello-welcome]\n");
    std::array<std::byte, 512> buf{};

    HelloPacket hi;
    hi.buildSig = 0xAABBCCDDu;
    hi.mapHash = 42;
    hi.name = "Alice";
    hi.colorPref = 2;
    hi.playerId = 0x1122334455667788ull;
    auto n = EncodeHello(hi, buf);
    Check(n.has_value(), "Hello encodes");
    if (n) {
        auto back = DecodeHello(std::span<const std::byte>(buf.data(), *n));
        Check(back.has_value() && back->name == "Alice" && back->playerId == hi.playerId,
              "Hello round-trip");
        Check(!DecodeHello(std::span<const std::byte>(buf.data(), 4)).has_value(),
              "Hello truncation rejected");
    }

    WelcomePacket wel;
    wel.seat = 5;
    wel.sessionId = 77;
    wel.hostStep = 0x00ABCDEFu;
    wel.rules.laps = 5;
    wel.rules.carCount = 6;
    wel.rules.roster.count = 2;
    wel.rules.roster.entries[0] = {hi.playerId, 0, "Alice"};
    wel.rules.roster.entries[1] = {0x99u, 5, "Bob"};
    wel.mapHash = 42;
    wel.mapName = "island";
    wel.gridPos[0] = 1.5f;
    wel.gridPos[1] = -2.25f;
    wel.gridPos[2] = 0.f;
    wel.gridYaw = 90;
    wel.playerId = hi.playerId;
    n = EncodeWelcome(wel, buf);
    Check(n.has_value(), "Welcome encodes");
    if (n) {
        auto back = DecodeWelcome(std::span<const std::byte>(buf.data(), *n));
        Check(back.has_value(), "Welcome decodes");
        if (back) {
            Check(back->seat == 5 && back->hostStep == wel.hostStep, "Welcome seat/hostStep");
            Check(back->rules.laps == 5 && back->rules.roster.count == 2, "Welcome rules");
            Check(back->mapName == "island", "Welcome map");
            Check(back->gridPos[1] == wel.gridPos[1], "Welcome grid");
            Check(back->playerId == hi.playerId, "Welcome playerId");
        }
    }
}

void TestPeekAndIsolation() {
    using namespace apex::net::rc1;
    std::printf("[peek/isolation]\n");
    std::array<std::byte, 64> buf{};

    const auto n = EncodeBye(buf);
    Check(n.has_value() && *n == 2, "Bye is 2-byte header");
    auto msg = PeekMsg(std::span<const std::byte>(buf.data(), n ? *n : 0));
    Check(msg.has_value() && *msg == Msg::Bye, "Peek Bye");

    // v4 Input starts with the live v4 protoVer; RC1 must reject it.
    buf[0] = std::byte{apex::net::kProtocolVersion};
    buf[1] = std::byte{0x10};
    msg = PeekMsg(std::span<const std::byte>(buf.data(), 2));
    Check(!msg.has_value(), "v4 bytes not accepted as RC1");

    // RC1 must not decode as v4 either (v4 requires kProtocolVersion exactly).
    Check(kProtoVer != apex::net::kProtocolVersion, "RC1 protoVer distinct from v4");
}

void TestHandshakeAndEpoch() {
    using namespace apex::net;
    using namespace apex::net::rc1;
    std::printf("[session/hello-welcome-epoch]\n");

    LoopbackNet net;
    auto hostT = MakeLoopbackTransport(net, true);
    auto clientT = MakeLoopbackTransport(net, false);
    auto hostDisco = MakeNullDiscovery();
    auto clientDisco = MakeNullDiscovery();

    Rc1Config hostCfg;
    hostCfg.playerName = "Host";
    hostCfg.playerId = apex::MakePlayerId("Host");
    hostCfg.buildSig = 0xC0FFEEu;
    hostCfg.mapHash = 7;
    hostCfg.mapName = "island";
    hostCfg.roomCode = 0;  // no advertise in this test
    hostCfg.rules.laps = 3;

    Rc1Config clientCfg;
    clientCfg.playerName = "Guest";
    clientCfg.playerId = apex::MakePlayerId("Guest");
    clientCfg.buildSig = 0xC0FFEEu;
    clientCfg.mapHash = 7;
    clientCfg.mapName = "island";

    Endpoint hostEp;
    hostEp.ipv4 = 0x7F000001;
    hostEp.port = 51230;

    auto host = CreateHost(hostCfg, *hostT, *hostDisco, /*initialStep=*/1000);
    auto client = CreateClient(clientCfg, *clientT, *clientDisco, hostEp);

    // Pump until both reach Lobby (or timeout).
    bool clientLobby = false;
    bool hostSawJoin = false;
    std::uint32_t welcomeStep = 0;
    for (int frame = 0; frame < 120 && !(clientLobby && hostSawJoin); ++frame) {
        const std::uint64_t now = 16ull * static_cast<std::uint64_t>(frame + 1);
        host->Tick(now);
        client->Tick(now);
        for (const auto& ev : host->DrainEvents()) {
            if (ev.kind == SessionEventKind::PeerJoined) hostSawJoin = true;
        }
        for (const auto& ev : client->DrainEvents()) {
            if (ev.kind == SessionEventKind::LobbyChanged && client->State() == SessionState::Lobby) {
                clientLobby = true;
                welcomeStep = client->HostStep();
            }
            if (ev.kind == SessionEventKind::JoinRejected) {
                std::printf("  FAIL client rejected (reason=%u)\n",
                            static_cast<unsigned>(ev.reason));
                ++g_failures;
            }
        }
    }

    Check(host->State() == SessionState::Lobby || host->State() == SessionState::Advertising,
          "host accepts join");
    Check(clientLobby, "client reaches Lobby after Welcome");
    Check(hostSawJoin, "host sees PeerJoined");
    Check(welcomeStep == 1000, "client step epoch = Welcome.hostStep (1000)");
    Check(client->HostStep() == 1000, "client HostStep adopted once");
    Check(client->LocalSeat() == 1, "client seat from Welcome (host=0, guest=1)");

    // Step advance is independent per side until game syncs (§2.3: each side
    // integrates its own localStep; hostStep travels on packets).
    host->StepAdvance(5);
    Check(host->HostStep() == 1005, "host StepAdvance");
    Check(client->HostStep() == 1000, "client counter not bumped by host alone");

    // RaceStart: client adopts startStep, must not reset epoch below host's.
    host->FreezeRoster();
    host->StartRace(/*countdownSteps=*/240);
    bool sawStart = false;
    for (int frame = 0; frame < 60 && !sawStart; ++frame) {
        const std::uint64_t now = 1000ull + 16ull * static_cast<std::uint64_t>(frame + 1);
        host->Tick(now);
        client->Tick(now);
        for (const auto& ev : client->DrainEvents()) {
            if (ev.kind == SessionEventKind::RaceStarted) {
                sawStart = true;
                Check(client->StartStep() == host->StartStep(), "startStep matches");
                Check(client->HostStep() >= 1000, "epoch not reset by RaceStart");
            }
        }
        for (const auto& ev : host->DrainEvents()) {
            (void)ev;
        }
    }
    Check(sawStart, "client receives RaceStart");
    Check(host->StartStep() == 1005 + 240, "host startStep = hostStep + countdown");

    // Reject path: bad buildSig.
    {
        LoopbackNet net2;
        auto hT = MakeLoopbackTransport(net2, true);
        auto cT = MakeLoopbackTransport(net2, false);
        auto hD = MakeNullDiscovery();
        auto cD = MakeNullDiscovery();
        Rc1Config h2 = hostCfg;
        Rc1Config c2 = clientCfg;
        c2.buildSig = 0xDEADu;
        auto hS = CreateHost(h2, *hT, *hD, 0);
        auto cS = CreateClient(c2, *cT, *cD, hostEp);
        bool rejected = false;
        for (int frame = 0; frame < 60 && !rejected; ++frame) {
            const std::uint64_t now = 16ull * static_cast<std::uint64_t>(frame + 1);
            hS->Tick(now);
            cS->Tick(now);
            for (const auto& ev : cS->DrainEvents()) {
                if (ev.kind == SessionEventKind::JoinRejected) {
                    rejected = true;
                    Check(ev.reason == RejectReason::BuildMismatch, "reject BuildMismatch");
                }
            }
            for (const auto& ev : hS->DrainEvents()) {
                (void)ev;
            }
        }
        Check(rejected, "mismatched buildSig rejected");
    }
}

void TestDataPlane() {
    using namespace apex::net;
    using namespace apex::net::rc1;
    std::printf("[session/carreport-full-delta]\n");

    LoopbackNet net;
    auto hostT = MakeLoopbackTransport(net, true);
    auto clientT = MakeLoopbackTransport(net, false);
    auto hostDisco = MakeNullDiscovery();
    auto clientDisco = MakeNullDiscovery();

    Rc1Config hostCfg;
    hostCfg.playerName = "Host";
    hostCfg.playerId = apex::MakePlayerId("Host");
    hostCfg.buildSig = 42;
    hostCfg.mapHash = 1;
    hostCfg.mapName = "t";
    hostCfg.roomCode = 0;

    Rc1Config clientCfg = hostCfg;
    clientCfg.playerName = "Guest";
    clientCfg.playerId = apex::MakePlayerId("Guest");

    Endpoint hostEp;
    hostEp.ipv4 = 0x7F000001;
    hostEp.port = 51230;

    auto host = CreateHost(hostCfg, *hostT, *hostDisco, 500);
    auto client = CreateClient(clientCfg, *clientT, *clientDisco, hostEp);

    // Handshake.
    for (int frame = 0; frame < 60 && client->State() != SessionState::Lobby; ++frame) {
        const auto now = 16ull * static_cast<std::uint64_t>(frame + 1);
        host->Tick(now);
        client->Tick(now);
        for (const auto& ev : host->DrainEvents()) (void)ev;
        for (const auto& ev : client->DrainEvents()) (void)ev;
    }
    Check(client->State() == SessionState::Lobby, "handshake for data plane");

    // Host publishes its own car (seat 0) via PublishCar → Delta.
    CarReport self;
    self.seat = 0;
    self.step = 10;
    self.state.xMm = 1000;
    self.state.rpm = 5000;
    self.input.throttle = 128;
    self.inputSeq = 1;
    host->PublishCar(self);

    // Guest sends CarReport for seat 1 over the wire.
    CarReport guestRep;
    guestRep.seat = 1;
    guestRep.step = 11;
    guestRep.state.xMm = -2000;
    guestRep.state.rpm = 6000;
    guestRep.input.steer = 40;
    guestRep.inputSeq = 2;
    {
        std::array<std::byte, 512> buf{};
        const auto n = EncodeCarReport(guestRep, buf);
        Check(n.has_value(), "guest CarReport encodes");
        // Send as if from client peer — loopback routes client→host on State ch.
        // Host expects CarReport on any channel; use Control for reliability in test.
        const auto peers = clientT->Peers();
        Check(!peers.empty(), "client has host peer");
        if (n && !peers.empty()) {
            (void)clientT->Send(peers[0], Channel::State, Delivery::UnreliableSequenced,
                                std::span<const std::byte>(buf.data(), *n));
        }
    }

    // Stale report must drop.
    CarReport stale = guestRep;
    stale.step = 5;
    stale.state.xMm = 999999;
    {
        std::array<std::byte, 512> buf{};
        const auto n = EncodeCarReport(stale, buf);
        const auto peers = clientT->Peers();
        if (n && !peers.empty()) {
            (void)clientT->Send(peers[0], Channel::State, Delivery::UnreliableSequenced,
                                std::span<const std::byte>(buf.data(), *n));
        }
    }

    // Unknown seat must drop.
    CarReport badSeat = guestRep;
    badSeat.seat = 7;
    badSeat.step = 99;
    {
        std::array<std::byte, 512> buf{};
        const auto n = EncodeCarReport(badSeat, buf);
        const auto peers = clientT->Peers();
        if (n && !peers.empty()) {
            (void)clientT->Send(peers[0], Channel::State, Delivery::UnreliableSequenced,
                                std::span<const std::byte>(buf.data(), *n));
        }
    }

    bool acceptedSelf = false;
    bool acceptedGuest = false;
    int droppedStale = 0;
    int droppedSeat = 0;
    bool clientGotWorld = false;
    std::uint32_t guestStepOnClient = 0;
    std::uint32_t selfStepOnClient = 0;

    for (int frame = 0; frame < 40; ++frame) {
        const auto now = 1000ull + 16ull * static_cast<std::uint64_t>(frame + 1);
        host->Tick(now);
        client->Tick(now);
        for (const auto& ev : host->DrainEvents()) {
            if (ev.kind == SessionEventKind::CarAccepted && ev.seat == 0 && ev.step == 10)
                acceptedSelf = true;
            if (ev.kind == SessionEventKind::CarAccepted && ev.seat == 1 && ev.step == 11)
                acceptedGuest = true;
            if (ev.kind == SessionEventKind::CarDropped && ev.step == 5) ++droppedStale;
            if (ev.kind == SessionEventKind::CarDropped && ev.seat == 7) ++droppedSeat;
        }
        for (const auto& ev : client->DrainEvents()) {
            if (ev.kind == SessionEventKind::WorldUpdated) clientGotWorld = true;
        }
        if (client->ClientWorld()) {
            if (const auto* c = client->LatestCar(1)) guestStepOnClient = c->step;
            if (const auto* c = client->LatestCar(0)) selfStepOnClient = c->step;
        }
        if (acceptedSelf && acceptedGuest && clientGotWorld && guestStepOnClient == 11 &&
            selfStepOnClient == 10) {
            break;
        }
    }

    Check(acceptedSelf, "host PublishCar accepted seat 0");
    Check(acceptedGuest, "guest CarReport accepted seat 1");
    Check(droppedStale >= 1, "stale step dropped");
    Check(droppedSeat >= 1, "unknown seat dropped");
    Check(clientGotWorld, "client received WorldUpdated");
    Check(guestStepOnClient == 11, "client LatestCar(1).step == 11");
    Check(selfStepOnClient == 10, "client LatestCar(0).step == 10");

    // Host BuildFull reflects latest.
    const auto full = host->BuildFull();
    Check(full.count >= 2, "BuildFull has both cars");
    bool foundGuest = false;
    for (std::uint8_t i = 0; i < full.count; ++i) {
        if (full.cars[i].seat == 1 && full.cars[i].step == 11) foundGuest = true;
    }
    Check(foundGuest, "BuildFull contains guest step 11");

    // Owner mismatch: seat 0 report from remote peer must drop.
    CarReport spoof;
    spoof.seat = 0;
    spoof.step = 50;
    spoof.state.xMm = 777;
    {
        std::array<std::byte, 512> buf{};
        const auto n = EncodeCarReport(spoof, buf);
        const auto peers = clientT->Peers();
        if (n && !peers.empty()) {
            (void)clientT->Send(peers[0], Channel::State, Delivery::UnreliableSequenced,
                                std::span<const std::byte>(buf.data(), *n));
        }
    }
    int spoofDrops = 0;
    for (int frame = 0; frame < 20; ++frame) {
        const auto now = 2000ull + 16ull * static_cast<std::uint64_t>(frame + 1);
        host->Tick(now);
        client->Tick(now);
        for (const auto& ev : host->DrainEvents()) {
            if (ev.kind == SessionEventKind::CarDropped && ev.text == "host-seat") ++spoofDrops;
        }
        for (const auto& ev : client->DrainEvents()) (void)ev;
    }
    Check(spoofDrops >= 1, "remote cannot publish host seat");
}

void TestRemoteCar() {
    using namespace apex::net::rc1;
    std::printf("[remote-car/snap-viewoff]\n");

    // Toy state: position + velocity; input is throttle 0..255 → accel.
    struct S {
        float x = 0, y = 0, z = 0;
        float vx = 0, vy = 0, vz = 0;
    };
    struct I {
        std::uint8_t throttle = 0;
    };

    RemoteCarParams p;
    p.dt = 1.f / 240.f;
    p.tauSec = 0.12f;
    p.catchupMax = 24;
    p.clearEpsM = 0.05f;

    auto stepFn = [](S& s, const I& in, float dt) {
        const float a = in.throttle * 0.1f;
        s.vx += a * dt;
        s.x += s.vx * dt;
    };
    auto poseFn = [](const S& s) {
        PoseSample p;
        p.x = s.x;
        p.y = s.y;
        p.z = s.z;
        p.vx = s.vx;
        return p;
    };

    RemoteCar<S, I> car;
    car.Configure(p, stepFn, poseFn);

    // First anchor adopts state, no offset.
    S s0;
    s0.x = 10.f;
    I in{200};
    Check(car.OnAnchor(0, 0, s0, in), "first anchor adopts");
    Check(car.HasState(), "has state after first anchor");
    Check(car.Offset().PosMagnitude() == 0.f, "first anchor viewOff=0");

    // Continuous integration advances with heldInput.
    for (int i = 0; i < 240; ++i) car.PhysicsStep();
    const float after1s = car.State().x;
    Check(after1s > 10.f, "PhysicsStep integrates heldInput");
    Check(car.HeldInput().throttle == 200, "heldInput retained");

    // Divergent authority: anchor far ahead in state space → hard snap + viewOff.
    // Drawn stays near old drawn; R becomes T.
    const PoseSample drawnBefore = car.DrawnPose();
    S wrong;  // authority says car is elsewhere
    wrong.x = 50.f;
    wrong.vx = 0.f;
    // localStep == k → stepsBehind=0 → T = S_k = wrong
    Check(car.OnAnchor(240, 240, wrong, in), "anchor at same step snaps R");
    Check(std::abs(car.State().x - 50.f) < 1e-4f, "R hard-snapped to authority");
    const PoseSample drawnAfter = car.DrawnPose();
    // viewOff should keep drawn near drawnBefore (within snap clamp).
    const float drawJump =
        std::abs(drawnAfter.x - drawnBefore.x);
    Check(drawJump < 0.01f || car.Offset().PosMagnitude() > 0.f,
          "viewOff absorbs jump or draw unchanged");
    // Drawn ≈ old drawn (offset = old - T, clamped).
    Check(std::abs((car.State().x + car.Offset().posX) - drawnBefore.x) < 0.01f ||
              car.Offset().PosMagnitude() >= p.snapPosM - 1e-3f,
          "drawn ≈ previous drawn after snap");

    // Small error clears viewOff (§5.3 anti double-count).
    RemoteCar<S, I> car2;
    car2.Configure(p, stepFn, poseFn);
    S a;
    a.x = 0.f;
    I in0{0};
    car2.OnAnchor(0, 0, a, in0);
    // Step once so R moves slightly, then anchor almost the same.
    car2.PhysicsStep();
    S a2 = a;
    a2.x = car2.State().x + 0.01f;  // 1 cm off
    car2.OnAnchor(1, 1, a2, in0);
    Check(car2.Offset().PosMagnitude() == 0.f, "small error clears viewOff");

    // Catch-up max: huge gap → snap without building offset from zero R history.
    RemoteCar<S, I> car3;
    car3.Configure(p, stepFn, poseFn);
    S base;
    base.x = 0.f;
    car3.OnAnchor(0, 0, base, in0);
    for (int i = 0; i < 10; ++i) car3.PhysicsStep();
    S far;
    far.x = 100.f;
    // gap = 1000 - 0 = 1000 > catchupMax 24
    Check(car3.OnAnchor(0, 1000, far, in0), "far catch-up snaps");
    Check(std::abs(car3.State().x - 100.f) < 1e-4f, "far snap R=S_k");
    Check(car3.Offset().PosMagnitude() == 0.f, "far snap viewOff=0 (jump accepted)");

    // viewOff decays toward zero over time.
    Check(CatchupMaxFromHz(240) == 24, "catchupMax = hz/10");
    Check(CatchupMaxFromHz(60) == 6, "catchupMax 60Hz");
}

void TestScoring() {
    using namespace apex::net::rc1;
    std::printf("[scoring/lap-cross]\n");

    // Wrap detection with step interpolation.
    ScoreSample a;
    a.step = 100;
    a.progressM = 990.f;
    ScoreSample b;
    b.step = 104;
    b.progressM = 10.f;
    const auto cross = DetectWrap(a, b, 1000.f);
    Check(cross.has_value(), "wrap detected");
    if (cross) {
        Check(cross->step >= 100 && cross->step <= 104, "cross step in interval");
        Check(cross->fraction > 0.f && cross->fraction < 1.f, "fraction in (0,1)");
        // span = (1000-990)+10 = 20; frac = 10/20 = 0.5; step = 100 + 4*0.5 = 102
        Check(cross->step == 102, "interpolated mid-gap step");
        Check(std::abs(cross->fraction - 0.5f) < 0.01f, "fraction ≈ 0.5");
    }

    // No wrap mid-lap.
    ScoreSample c = a;
    c.progressM = 500.f;
    Check(!DetectWrap(a, c, 1000.f).has_value(), "no wrap mid-lap");

    // Ring rejects non-newer steps.
    ScoreRing ring;
    ScoreSample s1;
    s1.step = 10;
    s1.progressM = 100.f;
    Check(ring.Push(s1), "ring accepts first");
    Check(!ring.Push(s1), "ring rejects same step");
    s1.step = 9;
    Check(!ring.Push(s1), "ring rejects older step");
    s1.step = 11;
    Check(ring.Push(s1), "ring accepts newer");

    // Full lap → Lap event; three laps → Finish.
    HostScorer scorer;
    scorer.Configure(/*lapM=*/1000.f, /*dt=*/1.f / 240.f, /*totalLaps=*/2,
                     /*startStep=*/0);
    scorer.SetActiveSeats(1);

    int laps = 0;
    int finishes = 0;
    std::uint8_t finishPos = 0;
    // Drive two laps: progress 0→990, wrap, 0→990, wrap.
    float prog = 0.f;
    std::uint32_t step = 1;
    auto push = [&](float p) {
        ScoreSample s;
        s.step = step++;
        s.progressM = p;
        for (const auto& ev : scorer.OnSample(0, s)) {
            if (ev.kind == HostScorer::OutEvent::Lap) ++laps;
            if (ev.kind == HostScorer::OutEvent::Finish) {
                ++finishes;
                finishPos = ev.position;
            }
        }
    };
    // Lap 1
    for (int i = 0; i < 20; ++i) {
        prog = static_cast<float>(i) * 50.f;  // 0..950
        push(prog);
    }
    push(995.f);
    push(5.f);  // wrap → lap 1
    Check(laps == 1, "first lap counted");
    // Lap 2
    for (int i = 0; i < 20; ++i) {
        prog = static_cast<float>(i) * 50.f;
        push(prog);
    }
    push(995.f);
    push(5.f);  // wrap → lap 2 → finish
    Check(laps == 2, "second lap counted");
    Check(finishes == 1, "finish after totalLaps");
    Check(finishPos == 1, "finish position 1");
    Check(scorer.Seat(0).finished, "seat marked finished");
    Check(scorer.Seat(0).bestLapMs > 0, "best lap recorded");

    // Live order: finished car ranks first.
    HostScorer sc2;
    sc2.Configure(1000.f, 1.f / 240.f, 5, 0);
    sc2.SetActiveSeats(2);
    {
        ScoreSample s0;
        s0.step = 10;
        s0.progressM = 100.f;
        sc2.OnSample(0, s0);
        ScoreSample s1;
        s1.step = 11;
        s1.progressM = 800.f;
        sc2.OnSample(1, s1);
        const auto order = sc2.LiveOrder();
        Check(order.size() == 2, "two cars ranked");
        if (order.size() == 2) {
            Check(order[0].seat == 1, "higher progress ranks first");
            Check(order[1].seat == 0, "lower progress second");
        }
    }

    // Monotone step labels: wrap uses sample steps not wall clock.
    Check(StepsToMs(240, 1.f / 240.f) == 1000, "240 steps @240Hz = 1000ms");
}

void TestVerifyAndAbsent() {
    using namespace apex::net::rc1;
    std::printf("[verify/absent]\n");

    // Position-only delta.
    NetCarState a{};
    a.xMm = 0;
    NetCarState b{};
    b.xMm = 50;  // 5 cm
    Check(std::abs(PoseDeltaMm(a, b) - 0.05f) < 1e-4f, "PoseDeltaMm 50mm = 0.05m");

    // Speed-band eps.
    Check(VerifyEps(10.f) == 0.02f, "eps <20 m/s");
    Check(VerifyEps(30.f) == 0.05f, "eps 20–50");
    Check(VerifyEps(80.f) == 0.10f, "eps >50");
    Check(VerifyEps(80.f, 0.03f) == 0.03f, "fixed eps override");

    // Clean-air: prediction matches report → not suspect.
    VerifyParams vp;
    vp.spr = 2;
    vp.dt = 1.f / 240.f;
    vp.fixedEpsM = 0.05f;

    // stepFn: advance x by 1000 mm per step (1 m/step) along +x.
    auto stepFn = [](NetCarState& s, const NetInputFrame&, float) {
        s.xMm += 1000;
    };
    auto poseDelta = [](const NetCarState& p, const NetCarState& r) {
        return PoseDeltaMm(p, r);
    };

    VerifySeat seat;
    CarReport r1;
    r1.step = 10;
    r1.state.xMm = 0;
    r1.contact = 0;
    auto v1 = VerifyReport(seat, r1, vp, stepFn, poseDelta);
    Check(!v1.checked, "first sample not checked");

    // Next: prev stepped 2 times (spr gap from 10→12): x=2000mm. Report matches.
    CarReport r2 = r1;
    r2.step = 12;
    r2.state.xMm = 2000;
    r2.contact = 0;
    auto v2 = VerifyReport(seat, r2, vp, stepFn, poseDelta);
    Check(v2.checked, "second sample checked");
    Check(!v2.suspect, "matching clean-air not suspect");
    Check(v2.errM < 0.001f, "err ≈ 0");

    // Teleport: report jumps 50 m in clean air → suspect.
    CarReport r3 = r2;
    r3.step = 14;
    r3.state.xMm = r2.state.xMm + 50'000;  // +50 m
    r3.contact = 0;
    auto v3 = VerifyReport(seat, r3, vp, stepFn, poseDelta);
    Check(v3.checked && v3.suspect, "teleport marked SUSPECT");
    Check(seat.suspectCount == 1, "suspectCount=1");
    // SUSPECT must not be authority: seat.prev follows the report (latest).
    Check(seat.prev.xMm == r3.state.xMm, "prev follows report (no override)");

    // Contact run forces check after max.
    VerifySeat seat2;
    CarReport c0;
    c0.step = 0;
    c0.contact = 1;
    VerifyReport(seat2, c0, vp, stepFn, poseDelta);
    bool forced = false;
    for (int i = 1; i <= 6; ++i) {
        CarReport c;
        c.step = static_cast<std::uint32_t>(i * 2);
        c.state.xMm = c0.state.xMm;  // no movement while "in contact" — err grows
        c.contact = 1;
        const auto v = VerifyReport(seat2, c, vp, stepFn, poseDelta);
        if (v.forcedByContactRun) forced = true;
    }
    Check(forced, "contactRun > max forces check");
    Check(seat2.contactRun >= 1, "contactRun tracked");

    // Absent / coast.
    Check(IsStale(1000, 0), "no report is stale");
    Check(!IsStale(1000, 900), "fresh not stale");
    Check(IsStale(1000, 500), "500ms silent > 300ms stale");
    Check(CoastThrottle(255, 900, 900) == 255, "coast holds when fresh");
    Check(CoastThrottle(255, 1300, 900) == 0, "coast zero after staleMs");
    const auto mid = CoastThrottle(255, 1000, 900);
    Check(mid > 0 && mid < 255, "coast decays mid-window");
    Check(ShouldMarkAbsent(false, 0, 0), "no report → absent");
    Check(!ShouldMarkAbsent(true, 1000, 999), "fresh → not absent");
    Check(ShouldMarkAbsent(true, 1000, 500), "stale → absent");

    // Config defaults match §12.
    Rc1Config cfg;
    Check(cfg.hz == 240 && cfg.netHz == 120, "hz/netHz defaults");
    Check(cfg.staleMs == 300, "stale_ms default");
    Check(cfg.corrTauMs == 120.f, "corr_tau default");
    Check(cfg.enableTransferVerify, "verify on by default");
    Check(SamplesPerReport(cfg.hz, cfg.netHz) == 2, "spr derived 240/120");
}

}  // namespace

namespace apex {

int RunRc1SelfTest() {
    std::printf("rc1-selftest:\n");
    TestStepAxis();
    TestCarReportRoundTrip();
    TestWorldFullRoundTrip();
    TestHelloWelcome();
    TestPeekAndIsolation();
    TestHandshakeAndEpoch();
    TestDataPlane();
    TestRemoteCar();
    TestScoring();
    TestVerifyAndAbsent();
    if (g_failures == 0) {
        std::printf("rc1-selftest: OK\n");
        return 0;
    }
    std::printf("rc1-selftest: FAILED (%d)\n", g_failures);
    return 1;
}

}  // namespace apex
