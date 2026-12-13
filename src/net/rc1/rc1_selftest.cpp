// --rc1-selftest: RC1-patch2 pure protocol + step checks. No sockets, no window.

#include <array>
#include <cstdio>
#include <cstring>
#include <vector>

#include "net/rc1/rc1_selftest.h"
#include "net/rc1/step.h"
#include "net/rc1/wire.h"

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

    // v4 Input starts with protoVer=2; RC1 must reject it.
    buf[0] = std::byte{2};
    buf[1] = std::byte{0x10};
    msg = PeekMsg(std::span<const std::byte>(buf.data(), 2));
    Check(!msg.has_value(), "v4 bytes not accepted as RC1");

    // RC1 must not decode as v4 either (v4 checks kProtocolVersion==2).
    Check(kProtoVer != 2, "RC1 protoVer distinct from v4");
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
    if (g_failures == 0) {
        std::printf("rc1-selftest: OK\n");
        return 0;
    }
    std::printf("rc1-selftest: FAILED (%d)\n", g_failures);
    return 1;
}

}  // namespace apex
