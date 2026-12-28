#pragma once

// RC1-patch2 wire format (docs/online/system-rc1.md §3, §9).
// Isolated from v4 (net/protocol/wire.h): different MsgType space, different
// payload shapes, no shared encode entry points. Same pure-function style.

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

#include "net/identity.h"
#include "net/protocol/wire.h"  // NetError, RejectReason, Roster, RulesPacket, kMapNameBytes

namespace apex::net::rc1 {

using net::kMapNameBytes;
using net::NetError;
using net::RejectReason;
using net::Roster;
using net::RulesPacket;

// Distinct from v4 kProtocolVersion so a v4 client never speaks RC1 by accident.
constexpr std::uint8_t kProtoVer = 0x13;   // 0x13: 判罚报文（Penalty/FlagState/PenaltyBoard）+ LapComplete.invalid
constexpr std::size_t kMaxDatagram = 1200;
constexpr int kMaxCars = net::kMaxCars;

// RC1 message ids (system-rc1.md §9). 0x10/0x20 overlap v4 numerically but
// live in a different protoVer and namespace — never mixed on one socket.
enum class Msg : std::uint8_t {
    CarReport = 0x10,
    WorldFull = 0x20,
    WorldDelta = 0x21,
    TimeSync = 0x30,
    Hello = 0x40,
    Welcome = 0x41,
    Reject = 0x42,
    LobbyUpdate = 0x43,
    RaceStart = 0x50,
    LapComplete = 0x51,
    PlayerFinished = 0x52,
    RaceEnd = 0x53,
    CarRecovered = 0x54,
    PartDamaged = 0x55,
    PeerLeft = 0x56,
    Restart = 0x57,
    SessionEnd = 0x58,
    Bye = 0x59,
    Ping = 0x5A,
    Pong = 0x5B,
    RequestFull = 0x5C,
    // 判罚（docs/rules-v3.md §5.2）：全部走通道 1 可靠有序，与 LapComplete 同一个
    // "状态迁移瞬间产生一次 + 可靠有序 = 恰好一次"的模式。
    Penalty = 0x5D,
    FlagState = 0x5E,
    PenaltyBoard = 0x5F,
};

// Mirrors NetPhase but kept local so RC1 does not depend on v4 numbering drift.
enum class Phase : std::uint8_t {
    Lobby = 0,
    Countdown = 1,
    Racing = 2,
    Finished = 3,
};

// ------------------------------------------------------------------ state ---

// Fixed-point car state (system-rc1.md §3.2). First version: mm / cm/s.
// Layout is intentional for a compact wire blob; not an engine struct.
struct NetCarState {
    // Position: millimetres, world frame.
    std::int32_t xMm = 0;
    std::int32_t yMm = 0;
    std::int32_t zMm = 0;
    // Quaternion: minimal triple (largest component dropped) + sign bit in wSign.
    // Stored as the three smallest components in xyz; wSign selects w >= 0.
    std::int16_t qx = 0;
    std::int16_t qy = 0;
    std::int16_t qz = 0;
    std::uint8_t wSign = 0;  // 0 => w >= 0, 1 => w < 0
    // Linear velocity: cm/s, world.
    std::int16_t vx = 0;
    std::int16_t vy = 0;
    std::int16_t vz = 0;
    // Angular velocity: cm/s-equivalent rad scaled — world frame, rad/s * 1000.
    std::int16_t wx = 0;
    std::int16_t wy = 0;
    std::int16_t wz = 0;
    // Per-wheel (FL, FR, RL, RR).
    std::uint8_t grounded = 0;       // bit per wheel
    std::uint8_t travel[4]{};        // 0..255 suspension travel
    std::int8_t slipRatio[4]{};      // *127
    std::int8_t slipAngle[4]{};      // *127, radians scaled
    std::int16_t omega[4]{};         // rad/s * 100
    std::uint8_t wear[4]{};          // 0..255
    std::int8_t tempC[4]{};          // offset from 20C, *2 → -128..127 ≈ -64..183C
    // Powertrain / aero readout.
    std::uint16_t rpm = 0;
    std::uint8_t gear = 0;
    std::uint8_t ersCharge = 0;      // 0..255
    std::uint8_t flags = 0;          // bit0 drsActive, bit1 ersDeploy, bit2 drsAvail,
                                     // bit3 finished, bit4 retired, bit5 onTrack
    std::uint8_t wingMode = 0;
    // Timers carried for §4.4 and HUD parity.
    std::uint8_t shiftTimer = 0;
    std::uint8_t drsDelay = 0;
    std::uint16_t ersDeploy = 0;
};

// Packed wire size of PutNetCarState/GetNetCarState (asserted by --rc1-selftest).
// Field sum: 3×i32 + 6×i16 + 1×u8 + 6×i16 + 1×u8 + 4×u8 + 4×i8 + 4×i8 + 4×i16
// + 4×u8 + 4×i8 + u16 + 6×u8 + u16 = 71.
constexpr std::size_t kNetCarStateBytes = 71;

// ------------------------------------------------------------------ input ---

// Level input + press-count differentials (system-rc1.md §3.3).
struct NetInputFrame {
    std::uint8_t throttle = 0;
    std::uint8_t brake = 0;
    std::int8_t steer = 0;
    std::uint8_t buttons = 0;  // same bit layout as v4 InputButton
    std::uint16_t drsPress = 0;
    std::uint16_t wingPress = 0;
    std::uint16_t overtakePress = 0;
};

constexpr std::size_t kNetInputFrameBytes = 9;

// ---------------------------------------------------------------- report ----

// One owner's authority sample at step k (system-rc1.md §3.1).
struct CarReport {
    std::uint8_t seat = 0;
    std::uint32_t step = 0;
    std::uint8_t phase = 0;
    NetCarState state{};
    NetInputFrame input{};   // sampled at k, held [k+1, k+spr]
    std::uint16_t inputSeq = 0;
    std::uint8_t lapHint = 0;
    std::uint8_t contact = 0;  // 1 bit: dynamic contact in [k-spr, k)
};

// Host → client car slot inside Full/Delta.
struct WorldCar {
    std::uint8_t seat = 0;
    std::uint32_t step = 0;
    NetCarState state{};
    NetInputFrame input{};
    std::uint16_t inputSeq = 0;
    std::uint8_t absent = 0;
};

// Reliable full authority view (system-rc1.md §4.2).
struct WorldFull {
    std::uint32_t hostStep = 0;
    std::uint8_t phase = 0;
    std::uint32_t startStep = 0;
    std::uint8_t count = 0;
    std::array<WorldCar, kMaxCars> cars{};
};

// Unreliable forward of one updated seat (no dirtyMask, no merge window).
struct WorldDelta {
    std::uint32_t hostStep = 0;
    WorldCar car{};
};

// ---------------------------------------------------------------- control ---

struct HelloPacket {
    std::uint32_t buildSig = 0;
    std::uint32_t mapHash = 0;
    std::string name;
    std::uint8_t colorPref = 0;
    PlayerId playerId = kInvalidPlayerId;
};

struct WelcomePacket {
    std::uint8_t seat = 0;
    std::uint32_t sessionId = 0;
    std::uint32_t hostStep = 0;  // client step epoch initial value (§8.3)
    RulesPacket rules{};
    std::uint32_t mapHash = 0;
    std::string mapName;
    float gridPos[3]{};
    std::uint16_t gridYaw = 0;
    PlayerId playerId = kInvalidPlayerId;
};

struct RejectPacket {
    RejectReason reason = RejectReason::Internal;
    std::uint8_t detail = 0;
};

struct LobbyPlayer {
    std::uint8_t seat = 0;
    std::string name;
    std::uint8_t color = 0;
    std::uint8_t ready = 0;
};

struct LobbyUpdatePacket {
    std::vector<LobbyPlayer> players;
};

struct RaceStartPacket {
    std::uint32_t startStep = 0;  // ≡ green (§8.2)
    std::uint32_t hostStep = 0;
    RulesPacket rules{};
};

struct LapCompletePacket {
    std::uint8_t seat = 0;
    std::uint8_t lap = 0;
    std::uint32_t lapTimeMs = 0;
    std::uint32_t bestLapMs = 0;
    std::uint32_t step = 0;
    // R-10：本圈是否无效（0/1）。无效圈不参与 bestLapMs。
    std::uint8_t invalid = 0;
};

// R-01…R-14 的罚则事件（host → broadcast，事件驱动）。body 10 B / 含头 12 B。
struct PenaltyPacket {
    std::uint8_t seat = 0;
    std::uint8_t kind = 0;      // rules::PenaltyKind（0 None … 7 Disqualified）
    std::uint8_t penalty = 0;   // 同 kind：网络层只带一份，保留两个字段是为了与文档一致
    std::uint8_t lap = 0;
    std::uint16_t value = 0;    // 米数 / 超速量 / 毫秒（按 kind 解释），量化到 u16
    std::uint32_t step = 0;
};

// 全局旗语（R-07）：bit i = sector i 黄旗。body 8 B / 含头 10 B。
struct FlagStatePacket {
    std::uint16_t sectorMask = 0;
    std::uint8_t kind = 0;      // 0 green / 1 yellow（VSC 将来是新的 kind 值）
    std::uint8_t reserved = 0;
    std::uint32_t hostStep = 0;
};

// 成绩板（完赛一次）：body 1+8×7 = 57 B / 含头 59 B。
struct PenaltyBoardEntry {
    std::uint8_t seat = 0;
    std::uint8_t position = 0;
    std::uint32_t totalMs = 0;  // 含罚时的总时间
    std::uint8_t status = 0;    // 0 finished / 1 DSQ / 2 running
};

struct PenaltyBoardPacket {
    std::uint8_t count = 0;
    std::array<PenaltyBoardEntry, kMaxCars> entries{};
};



struct PlayerFinishedPacket {
    std::uint8_t seat = 0;
    std::uint8_t position = 0;
    std::uint32_t raceTimeMs = 0;
    std::uint32_t bestLapMs = 0;
    std::uint32_t step = 0;
};

struct RaceEndEntry {
    std::uint8_t seat = 0;
    std::uint8_t position = 0;
    std::uint8_t finished = 0;
    std::uint32_t raceTimeMs = 0;
    std::uint32_t bestLapMs = 0;
};

struct RaceEndPacket {
    std::uint32_t step = 0;
    std::vector<RaceEndEntry> entries;
};

struct PeerLeftPacket {
    std::uint8_t seat = 0;
    std::uint8_t reason = 0;
};

struct RestartPacket {
    std::uint32_t startStep = 0;
    std::uint32_t hostStep = 0;
};

struct SessionEndPacket {
    std::uint8_t reason = 0;
};

struct TimeSyncPacket {
    std::uint32_t hostStep = 0;
};

struct PingPacket {
    std::uint32_t cookie = 0;
};

struct PongPacket {
    std::uint32_t cookie = 0;
};

struct RequestFullPacket {
    std::uint8_t reason = 0;
};

// --------------------------------------------------------------- encode ----
//
// Pure functions. Encoders return bytes written or PayloadTooLarge.
// Decoders reject truncation, trailing bytes, or wrong protoVer.

std::expected<std::size_t, NetError> EncodeCarReport(const CarReport& p, std::span<std::byte> out);
std::expected<CarReport, NetError> DecodeCarReport(std::span<const std::byte> in);

std::expected<std::size_t, NetError> EncodeWorldFull(const WorldFull& p, std::span<std::byte> out);
std::expected<WorldFull, NetError> DecodeWorldFull(std::span<const std::byte> in);

std::expected<std::size_t, NetError> EncodeWorldDelta(const WorldDelta& p, std::span<std::byte> out);
std::expected<WorldDelta, NetError> DecodeWorldDelta(std::span<const std::byte> in);

std::expected<std::size_t, NetError> EncodeHello(const HelloPacket& p, std::span<std::byte> out);
std::expected<HelloPacket, NetError> DecodeHello(std::span<const std::byte> in);

std::expected<std::size_t, NetError> EncodeWelcome(const WelcomePacket& p, std::span<std::byte> out);
std::expected<WelcomePacket, NetError> DecodeWelcome(std::span<const std::byte> in);

std::expected<std::size_t, NetError> EncodeReject(const RejectPacket& p, std::span<std::byte> out);
std::expected<RejectPacket, NetError> DecodeReject(std::span<const std::byte> in);

std::expected<std::size_t, NetError> EncodeLobbyUpdate(const LobbyUpdatePacket& p,
                                                       std::span<std::byte> out);
std::expected<LobbyUpdatePacket, NetError> DecodeLobbyUpdate(std::span<const std::byte> in);

std::expected<std::size_t, NetError> EncodeRaceStart(const RaceStartPacket& p,
                                                     std::span<std::byte> out);
std::expected<RaceStartPacket, NetError> DecodeRaceStart(std::span<const std::byte> in);

std::expected<std::size_t, NetError> EncodeLapComplete(const LapCompletePacket& p,
                                                       std::span<std::byte> out);
std::expected<LapCompletePacket, NetError> DecodeLapComplete(std::span<const std::byte> in);

std::expected<std::size_t, NetError> EncodePlayerFinished(const PlayerFinishedPacket& p,
                                                          std::span<std::byte> out);
std::expected<PlayerFinishedPacket, NetError> DecodePlayerFinished(std::span<const std::byte> in);

std::expected<std::size_t, NetError> EncodePenalty(const PenaltyPacket& p,
                                                   std::span<std::byte> out);
std::expected<PenaltyPacket, NetError> DecodePenalty(std::span<const std::byte> in);
std::expected<std::size_t, NetError> EncodeFlagState(const FlagStatePacket& p,
                                                     std::span<std::byte> out);
std::expected<FlagStatePacket, NetError> DecodeFlagState(std::span<const std::byte> in);
std::expected<std::size_t, NetError> EncodePenaltyBoard(const PenaltyBoardPacket& p,
                                                        std::span<std::byte> out);
std::expected<PenaltyBoardPacket, NetError> DecodePenaltyBoard(std::span<const std::byte> in);

std::expected<std::size_t, NetError> EncodeRaceEnd(const RaceEndPacket& p, std::span<std::byte> out);
std::expected<RaceEndPacket, NetError> DecodeRaceEnd(std::span<const std::byte> in);

std::expected<std::size_t, NetError> EncodePeerLeft(const PeerLeftPacket& p,
                                                    std::span<std::byte> out);
std::expected<PeerLeftPacket, NetError> DecodePeerLeft(std::span<const std::byte> in);

std::expected<std::size_t, NetError> EncodeRestart(const RestartPacket& p, std::span<std::byte> out);
std::expected<RestartPacket, NetError> DecodeRestart(std::span<const std::byte> in);

std::expected<std::size_t, NetError> EncodeSessionEnd(const SessionEndPacket& p,
                                                      std::span<std::byte> out);
std::expected<SessionEndPacket, NetError> DecodeSessionEnd(std::span<const std::byte> in);

std::expected<std::size_t, NetError> EncodeTimeSync(const TimeSyncPacket& p,
                                                    std::span<std::byte> out);
std::expected<TimeSyncPacket, NetError> DecodeTimeSync(std::span<const std::byte> in);

std::expected<std::size_t, NetError> EncodeRequestFull(const RequestFullPacket& p,
                                                       std::span<std::byte> out);
std::expected<RequestFullPacket, NetError> DecodeRequestFull(std::span<const std::byte> in);

std::expected<std::size_t, NetError> EncodeBye(std::span<std::byte> out);

// Peek protoVer + msg without decoding the body.
std::expected<Msg, NetError> PeekMsg(std::span<const std::byte> in);

// Size of one WorldCar blob on the wire (state+input+meta), for Full budgeting.
constexpr std::size_t kWorldCarBytes =
    1 /*seat*/ + 4 /*step*/ + kNetCarStateBytes + kNetInputFrameBytes + 2 /*inputSeq*/ +
    1 /*absent*/;

// Full payload after header: hostStep(4)+phase(1)+startStep(4)+count(1) + 8*car.
constexpr std::size_t kWorldFullBodyBytes = 4 + 1 + 4 + 1 + kMaxCars * kWorldCarBytes;

// CarReport body after header: seat+step+phase+state+input+inputSeq+lapHint+contact.
constexpr std::size_t kCarReportBodyBytes =
    1 + 4 + 1 + kNetCarStateBytes + kNetInputFrameBytes + 2 + 1 + 1;

// Header: protoVer(1) + msg(1).
constexpr std::size_t kMsgHeaderBytes = 2;

// 尺寸断言（docs/rules-v3.md §5.2 的字节账）：Penalty 12 / FlagState 10 /
// PenaltyBoard 59 / 新 LapComplete 17（含 2 B 头）。
constexpr std::size_t kLapCompleteBytes = kMsgHeaderBytes + 1 + 1 + 4 + 4 + 4 + 1;
constexpr std::size_t kPenaltyBytes = kMsgHeaderBytes + 1 + 1 + 1 + 1 + 2 + 4;
constexpr std::size_t kFlagStateBytes = kMsgHeaderBytes + 2 + 1 + 1 + 4;
constexpr std::size_t kPenaltyBoardBytes = kMsgHeaderBytes + 1 + kMaxCars * (1 + 1 + 4 + 1);
static_assert(kPenaltyBytes == 12, "Penalty is 12 B including the header");
static_assert(kFlagStateBytes == 10, "FlagState is 10 B including the header");
static_assert(kPenaltyBoardBytes == 59, "PenaltyBoard is 59 B including the header");
static_assert(kLapCompleteBytes == 17, "LapComplete is 17 B including the header");

static_assert(kMsgHeaderBytes + kWorldFullBodyBytes <= kMaxDatagram,
              "WorldFull must fit one datagram");
static_assert(kMsgHeaderBytes + kCarReportBodyBytes <= 200, "CarReport ≤ 200 B (§9.1)");

}  // namespace apex::net::rc1
