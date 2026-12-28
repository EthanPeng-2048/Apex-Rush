#pragma once

// 判罚阈值表（docs/rules-v3.md §3.2）。25 个 key，代码里没有第二份默认值：
// 每条规则只读 RuleLimits 的字段，字段的默认值与区间也在这里给一次。
//
// 为什么阈值必须跟着地图走而不是跟着 config 走：限速是**赛道的属性**，并且它要
// 被 mapHash 覆盖（protocol.md:63,78）。放在本机 config 里，两个 mapHash 相同、
// config 不同的客户端会按不同限速判罚——那就是"对手无法算出同一个结论"
// （never-again AP-10 的同型错误）。
//
// 文本解析的两条硬性要求（AGENTS.md / review-protocol 维度 C）：
//   1. 每一行都有边界检查：未知 key、重复 key、单位不符、值越界、列数不对
//      **一律报错并带回行号**，绝不静默丢行（map_csv.cpp:517-532 是反面教材）。
//   2. 不用异常做控制流：所有失败走 std::expected<…, std::string>。

#include <cstddef>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace apex::rules {

// 一条规则的阈值集合。字段顺序 == limits.csv 的 key 顺序 == format_version 6
// 的 blob 顺序，三处必须是同一份（kLimitCount 有 static_assert 兜住）。
struct RuleLimits {
    // ---- R-04 维修区限速 / R-14 DSQ ----
    float pitSpeedKmh = 80.f;
    float pitSpeedMajorKmh = 10.f;
    float pitSpeedDsqFactor = 2.f;
    // ---- §3.5 检查 4：出入口线离走廊端头至少这么远 ----
    float pitLineMarginM = 50.f;
    // ---- R-01 出界 ----
    float offTrackMinS = 0.15f;
    float offTrackWarnCount = 3.f;
    // ---- R-02 切弯获利 ----
    float cutGainMinM = 2.f;
    float cutHeavyM = 10.f;
    // ---- R-03 抢跳 ----
    float jumpWindowS = 0.5f;
    // ---- R-05 不安全合流 ----
    float unsafeReleaseAheadM = 60.f;
    float unsafeReleaseBehindM = 30.f;
    float unsafeReleaseClosingKmh = 20.f;
    // ---- R-06 / R-13 碰撞归责 ----
    float contactMinKmh = 25.f;
    float contactPenaltyKmh = 30.f;
    float contactDriveThroughKmh = 60.f;
    float contactCooldownS = 2.f;
    // ---- R-07 黄旗 ----
    float yellowCauseS = 2.f;
    float yellowClearS = 5.f;
    float yellowOverS = 0.5f;
    float yellowSpeedFactor = 0.75f;
    // ---- R-08 蓝旗 ----
    float blueFlagGapS = 1.2f;
    float bluePassWindowM = 150.f;
    // ---- R-09 DRS（0 = 关闭 1 s 规则，只判"在区内"）----
    float drsGapS = 1.f;
    // ---- R-13 drive-through ----
    float driveThroughLaps = 3.f;
    float driveThroughExpireMs = 20000.f;
};

// 25 个 key 的规格表。`field` 是 RuleLimits 的成员指针，解析器按它写值，
// 所以"key 名与字段"不会两处漂移。
struct LimitSpec {
    const char* key;
    const char* unit;
    float minValue;
    float maxValue;
    float RuleLimits::*field;
};

constexpr int kLimitKeyCount = 25;
constexpr std::size_t kLimitSpecBytes = 4;  // unit 只做文档与校验，不参与计算

const LimitSpec* LimitSpecs();   // kLimitKeyCount 行，顺序与 RuleLimits 字段一致
const RuleLimits& DefaultRuleLimits();
// 某条规则的默认值（不分摊第二份数字：一律从 DefaultRuleLimits() 取）。
std::string LimitTableText();    // 人读的 key/默认/区间清单（门禁失败时打印）

// ---- 文本解析 -------------------------------------------------------------
//
// 约定（与 profile.csv 同一个 CSV 子集）：`key,value,unit[,note]`，`#` 开头是注释，
// 空行忽略。只写要覆盖默认值的行。`base` 允许门禁把某几个 key 换掉而不写整表。
std::expected<RuleLimits, std::string> ParseLimitsCsv(std::string_view text);
std::expected<RuleLimits, std::string> ParseLimitsCsv(std::string_view text,
                                                      const RuleLimits& base);
// 按 key 覆写一条（门禁的判别力自证用：把 cut_gain_min_m 调到 0.5）。
std::expected<void, std::string> SetLimitByKey(RuleLimits& limits, std::string_view key,
                                               float value);
std::expected<float, std::string> GetLimitByKey(const RuleLimits& limits, std::string_view key);

// ---- 定长 blob（format_version 6 的 limits payload）------------------------
//
// 25 × f32 = 100 B，小端。定长才能进 mapHash 且字节稳定；与 ProfileParams 同
// 一条做法（profile.cpp:25-28 的 static_assert 保证"字段数 × sizeof(float)"）。
constexpr std::size_t kLimitsBlobBytes = kLimitKeyCount * sizeof(float);
static_assert(sizeof(RuleLimits) == kLimitsBlobBytes,
              "RuleLimits must stay 25 packed floats (limits.csv key count)");

std::string EncodeLimitsBlob(const RuleLimits& limits);
std::expected<RuleLimits, std::string> DecodeLimitsBlob(std::span<const std::byte> blob);

// ---- 读取端兼容（format_version 5 → 6）------------------------------------
//
// 老文件（v5）没有 limits blob：解码结果是**默认值**，且 fromBlob=false，调用方
// 据此打一行日志（"老地图没有 limits.csv，用默认阈值"）。这正是"老版本文件要能
// 读"的落点：不是留一条双读路径，而是"缺 blob = 缺省值"这一个可判定的分支。
struct LimitsDecoded {
    RuleLimits limits{};
    bool fromBlob = false;
};

std::expected<LimitsDecoded, std::string> DecodeLimitsBlobCompat(std::span<const std::byte> blob);

// ---- 来源（可插拔：三个实现）----------------------------------------------
//
// AGENTS.md 要求"可插拔要给出两个实现"，这里给三个：
//   CsvFileLimitsSource   —— 从 <mapsRoot>/<map>/limits.csv 读（v6 作者源）
//   DefaultLimitsSource   —— 没有 limits.csv 的图，用默认值
//   BlobLimitsSource      —— 从 .rushmap 的 limits blob 读（v6 打包产物；空 = v5）
// 上层（Game）只依赖这个接口，换源不改一行判罚代码。
class ILimitsSource {
public:
    virtual ~ILimitsSource() = default;
    virtual const char* Name() const = 0;
    virtual std::expected<LimitsDecoded, std::string> Load() const = 0;
};

class DefaultLimitsSource final : public ILimitsSource {
public:
    const char* Name() const override { return "defaults"; }
    std::expected<LimitsDecoded, std::string> Load() const override;
};

class CsvFileLimitsSource final : public ILimitsSource {
public:
    explicit CsvFileLimitsSource(std::string path) : path_(std::move(path)) {}
    const char* Name() const override { return "limits.csv"; }
    // 文件不存在 → 明确报错（不静默退回默认值）；上层决定要不要退回。
    std::expected<LimitsDecoded, std::string> Load() const override;

private:
    std::string path_;
};

class BlobLimitsSource final : public ILimitsSource {
public:
    explicit BlobLimitsSource(std::string blob) : blob_(std::move(blob)) {}
    const char* Name() const override { return "map-blob"; }
    std::expected<LimitsDecoded, std::string> Load() const override;

private:
    std::string blob_;
};

// 运行时入口：先试作者源（<mapsRoot>/<mapName>/limits.csv），不存在就用打包 blob
// （v6 有、v5 无），两者都没有 = 默认值。无论走哪条，`origin` 都会写清楚，
// HUD / 日志可以打印出来（"阈值来自哪里"必须可追溯）。
struct LimitsLoad {
    RuleLimits limits{};
    std::string origin;          // "limits.csv:<path>" / "map-blob" / "defaults(v5 老地图)"
    bool fromAuthorSource = false;
    // 非空 = 作者源存在但读不了（拼错 key / 越界 / 单位不符）。调用方必须把它
    // 打印出来——这一层绝不允许"解析失败就当没写"。
    std::string error;
};

LimitsLoad LoadLimitsForMap(const std::string& mapsRoot, const std::string& mapName,
                            std::span<const std::byte> mapBlob = {});

}  // namespace apex::rules
