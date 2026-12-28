#include "game/rules/RuleLimits.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

namespace apex::rules {

namespace {

constexpr LimitSpec kSpecs[kLimitKeyCount] = {
    // key                              unit     min     max    field
    {"pit_speed_kmh", "km/h", 20.f, 200.f, &RuleLimits::pitSpeedKmh},
    {"pit_speed_major_kmh", "km/h", 0.f, 100.f, &RuleLimits::pitSpeedMajorKmh},
    {"pit_speed_dsq_factor", "ratio", 1.f, 5.f, &RuleLimits::pitSpeedDsqFactor},
    {"pit_line_margin_m", "m", 0.f, 1000.f, &RuleLimits::pitLineMarginM},
    {"offtrack_min_s", "s", 0.f, 5.f, &RuleLimits::offTrackMinS},
    {"offtrack_warn_count", "count", 0.f, 100.f, &RuleLimits::offTrackWarnCount},
    {"cut_gain_min_m", "m", 0.f, 100.f, &RuleLimits::cutGainMinM},
    {"cut_heavy_m", "m", 0.f, 500.f, &RuleLimits::cutHeavyM},
    {"jump_window_s", "s", 0.f, 5.f, &RuleLimits::jumpWindowS},
    {"unsafe_release_ahead_m", "m", 0.f, 1000.f, &RuleLimits::unsafeReleaseAheadM},
    {"unsafe_release_behind_m", "m", 0.f, 1000.f, &RuleLimits::unsafeReleaseBehindM},
    {"unsafe_release_closing_kmh", "km/h", 0.f, 200.f, &RuleLimits::unsafeReleaseClosingKmh},
    {"contact_min_kmh", "km/h", 0.f, 300.f, &RuleLimits::contactMinKmh},
    {"contact_penalty_kmh", "km/h", 0.f, 300.f, &RuleLimits::contactPenaltyKmh},
    {"contact_drive_through_kmh", "km/h", 0.f, 400.f, &RuleLimits::contactDriveThroughKmh},
    {"contact_cooldown_s", "s", 0.f, 60.f, &RuleLimits::contactCooldownS},
    {"yellow_cause_s", "s", 0.f, 60.f, &RuleLimits::yellowCauseS},
    {"yellow_clear_s", "s", 0.f, 120.f, &RuleLimits::yellowClearS},
    {"yellow_over_s", "s", 0.f, 60.f, &RuleLimits::yellowOverS},
    {"yellow_speed_factor", "ratio", 0.2f, 1.5f, &RuleLimits::yellowSpeedFactor},
    {"blue_flag_gap_s", "s", 0.f, 30.f, &RuleLimits::blueFlagGapS},
    {"blue_pass_window_m", "m", 0.f, 2000.f, &RuleLimits::bluePassWindowM},
    {"drs_gap_s", "s", 0.f, 10.f, &RuleLimits::drsGapS},
    {"drive_through_laps", "count", 0.f, 50.f, &RuleLimits::driveThroughLaps},
    {"drive_through_expire_ms", "ms", 0.f, 600000.f, &RuleLimits::driveThroughExpireMs},
};

std::string_view Trim(std::string_view s) {
    size_t b = 0;
    size_t e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

std::string Lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

// 严格的十进制浮点解析：整个字段必须被读完，且必须是有限值。`nan`/`inf`/`0x10`
// 这类"能过 strtof 但毫无意义"的写法一律拒绝（map_csv.cpp 的 Clampf 兜底正是
// 静默失败的一种：作者写 1.05 会变成 1.0，没有任何提示）。
std::expected<float, std::string> ParseFloatStrict(std::string_view text) {
    std::string buf(text);
    if (buf.empty()) return std::unexpected("空值");
    char* end = nullptr;
    const float v = std::strtof(buf.c_str(), &end);
    if (end == nullptr || static_cast<size_t>(end - buf.c_str()) != buf.size()) {
        return std::unexpected("不是数字: '" + buf + "'");
    }
    if (!std::isfinite(v)) return std::unexpected("不是有限数: '" + buf + "'");
    return v;
}

int FindSpecIndex(std::string_view key) {
    for (int i = 0; i < kLimitKeyCount; ++i) {
        if (key == kSpecs[i].key) return i;
    }
    return -1;
}

std::string RangeText(const LimitSpec& spec) {
    char buf[96];
    std::snprintf(buf, sizeof(buf), "[%g, %g] %s", static_cast<double>(spec.minValue),
                  static_cast<double>(spec.maxValue), spec.unit);
    return buf;
}

std::string LineError(int line, std::string_view what) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "limits.csv:%d: ", line);
    return std::string(buf) + std::string(what);
}

void AppendFloatLE(std::string& out, float v) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<char>((bits >> (8 * i)) & 0xFFu));
    }
}

float ReadFloatLE(const std::byte* p) {
    std::uint32_t bits = 0;
    for (int i = 0; i < 4; ++i) {
        bits |= static_cast<std::uint32_t>(static_cast<unsigned char>(p[i])) << (8 * i);
    }
    float v = 0.f;
    std::memcpy(&v, &bits, sizeof(v));
    return v;
}

bool ReadWholeFile(const std::string& path, std::string& out) {
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) return false;
    out.assign((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    return true;
}

}  // namespace

const LimitSpec* LimitSpecs() { return kSpecs; }

const RuleLimits& DefaultRuleLimits() {
    static const RuleLimits kDefaults{};
    return kDefaults;
}

std::string LimitTableText() {
    std::string out;
    char buf[192];
    for (int i = 0; i < kLimitKeyCount; ++i) {
        const LimitSpec& s = kSpecs[i];
        std::snprintf(buf, sizeof(buf), "  %-28s default %-8g %s\n", s.key,
                      static_cast<double>(DefaultRuleLimits().*(s.field)), RangeText(s).c_str());
        out += buf;
    }
    return out;
}

std::expected<RuleLimits, std::string> ParseLimitsCsv(std::string_view text) {
    return ParseLimitsCsv(text, DefaultRuleLimits());
}

std::expected<RuleLimits, std::string> ParseLimitsCsv(std::string_view text,
                                                      const RuleLimits& base) {
    RuleLimits out = base;
    std::array<bool, kLimitKeyCount> seen{};
    int lineNo = 0;
    size_t pos = 0;
    while (pos <= text.size()) {
        const size_t nl = text.find('\n', pos);
        std::string_view line =
            nl == std::string_view::npos ? text.substr(pos) : text.substr(pos, nl - pos);
        pos = (nl == std::string_view::npos) ? text.size() + 1 : nl + 1;
        ++lineNo;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        const std::string_view trimmed = Trim(line);
        if (trimmed.empty() || trimmed.front() == '#') continue;

        // 列：key,value,unit[,note]；note 里可以有逗号，所以只切前 3 个。
        std::array<std::string_view, 4> cols{};
        int colCount = 0;
        size_t start = 0;
        for (int c = 0; c < 3; ++c) {
            const size_t comma = trimmed.find(',', start);
            if (comma == std::string_view::npos) {
                cols[static_cast<size_t>(colCount++)] = trimmed.substr(start);
                start = std::string_view::npos;
                break;
            }
            cols[static_cast<size_t>(colCount++)] = trimmed.substr(start, comma - start);
            start = comma + 1;
        }
        if (start != std::string_view::npos) cols[3] = trimmed.substr(start);
        if (colCount < 3) {
            return std::unexpected(LineError(lineNo, "要有 3 列 key,value,unit（note 可空）"));
        }

        const std::string_view key = Trim(cols[0]);
        const std::string_view valueText = Trim(cols[1]);
        const std::string_view unit = Trim(cols[2]);
        const int idx = FindSpecIndex(key);
        if (idx < 0) {
            return std::unexpected(LineError(lineNo, "未知 key '" + std::string(key) +
                                                          "'（拼错的 key 不许静默丢弃）"));
        }
        if (seen[static_cast<size_t>(idx)]) {
            return std::unexpected(LineError(lineNo, "重复 key '" + std::string(key) + "'"));
        }
        const LimitSpec& spec = kSpecs[idx];
        if (Lower(unit) != Lower(spec.unit)) {
            return std::unexpected(LineError(lineNo, "单位不符：'" + std::string(key) +
                                                          "' 要 '" + spec.unit + "'，给的是 '" +
                                                          std::string(unit) + "'"));
        }
        const auto value = ParseFloatStrict(valueText);
        if (!value) {
            return std::unexpected(LineError(lineNo, std::string(key) + " 的 " + value.error()));
        }
        if (*value < spec.minValue || *value > spec.maxValue) {
            return std::unexpected(LineError(lineNo, std::string(key) + " 越界：给的是 " +
                                                          std::to_string(*value) + "，允许 " +
                                                          RangeText(spec)));
        }
        out.*(spec.field) = *value;
        seen[static_cast<size_t>(idx)] = true;
    }
    return out;
}

std::expected<void, std::string> SetLimitByKey(RuleLimits& limits, std::string_view key,
                                               float value) {
    const int idx = FindSpecIndex(Trim(key));
    if (idx < 0) return std::unexpected("未知 key '" + std::string(key) + "'");
    const LimitSpec& spec = kSpecs[idx];
    if (value < spec.minValue || value > spec.maxValue) {
        return std::unexpected(std::string(key) + " 越界：给的是 " + std::to_string(value) +
                               "，允许 " + RangeText(spec));
    }
    limits.*(spec.field) = value;
    return {};
}

std::expected<float, std::string> GetLimitByKey(const RuleLimits& limits, std::string_view key) {
    const int idx = FindSpecIndex(Trim(key));
    if (idx < 0) return std::unexpected("未知 key '" + std::string(key) + "'");
    return limits.*(kSpecs[idx].field);
}

std::string EncodeLimitsBlob(const RuleLimits& limits) {
    std::string out;
    out.reserve(kLimitsBlobBytes);
    for (int i = 0; i < kLimitKeyCount; ++i) AppendFloatLE(out, limits.*(kSpecs[i].field));
    return out;
}

std::expected<RuleLimits, std::string> DecodeLimitsBlob(std::span<const std::byte> blob) {
    if (blob.size() != kLimitsBlobBytes) {
        return std::unexpected("limits blob 长度 " + std::to_string(blob.size()) + " B，应为 " +
                               std::to_string(kLimitsBlobBytes) + " B");
    }
    RuleLimits out{};
    for (int i = 0; i < kLimitKeyCount; ++i) {
        const float v = ReadFloatLE(blob.data() + static_cast<size_t>(i) * sizeof(float));
        const LimitSpec& spec = kSpecs[i];
        if (!std::isfinite(v) || v < spec.minValue || v > spec.maxValue) {
            return std::unexpected(std::string("limits blob 第 ") + std::to_string(i) + " 项 (" +
                                   spec.key + ") 越界：允许 " + RangeText(spec));
        }
        out.*(spec.field) = v;
    }
    return out;
}

std::expected<LimitsDecoded, std::string> DecodeLimitsBlobCompat(std::span<const std::byte> blob) {
    LimitsDecoded out;
    if (blob.empty()) {
        // format_version 5 的地图没有这个 blob → 默认值。老文件照样能读。
        out.limits = DefaultRuleLimits();
        out.fromBlob = false;
        return out;
    }
    auto decoded = DecodeLimitsBlob(blob);
    if (!decoded) return std::unexpected(decoded.error());
    out.limits = *decoded;
    out.fromBlob = true;
    return out;
}

std::expected<LimitsDecoded, std::string> DefaultLimitsSource::Load() const {
    LimitsDecoded out;
    out.limits = DefaultRuleLimits();
    out.fromBlob = false;
    return out;
}

std::expected<LimitsDecoded, std::string> CsvFileLimitsSource::Load() const {
    std::string text;
    if (!ReadWholeFile(path_, text)) {
        return std::unexpected("读不到 limits.csv: " + path_);
    }
    auto limits = ParseLimitsCsv(text);
    if (!limits) return std::unexpected(path_ + ": " + limits.error());
    LimitsDecoded out;
    out.limits = *limits;
    out.fromBlob = true;  // 作者源写了 = 明确覆盖默认值
    return out;
}

std::expected<LimitsDecoded, std::string> BlobLimitsSource::Load() const {
    return DecodeLimitsBlobCompat(std::span<const std::byte>(
        reinterpret_cast<const std::byte*>(blob_.data()), blob_.size()));
}

LimitsLoad LoadLimitsForMap(const std::string& mapsRoot, const std::string& mapName,
                            std::span<const std::byte> mapBlob) {
    LimitsLoad out;
    // 1) 作者源：<mapsRoot>/<map>/limits.csv（这是 format_version 6 的真源）
    const std::filesystem::path csvPath =
        std::filesystem::path(mapsRoot) / mapName / "limits.csv";
    std::error_code ec;
    if (std::filesystem::exists(csvPath, ec) && !ec) {
        CsvFileLimitsSource source(csvPath.string());
        auto decoded = source.Load();
        if (decoded) {
            out.limits = decoded->limits;
            out.origin = std::string("limits.csv:") + csvPath.string();
            out.fromAuthorSource = true;
            return out;
        }
        // 解析失败不许静默退回默认值：把错误带出去，让调用方打印成显眼的一行。
        out.limits = DefaultRuleLimits();
        out.origin = std::string("defaults(limits.csv 解析失败)");
        out.error = decoded.error();
        return out;
    }
    // 2) 打包 blob：v6 有、v5 没有
    BlobLimitsSource blobSource(
        std::string(reinterpret_cast<const char*>(mapBlob.data()), mapBlob.size()));
    auto decoded = blobSource.Load();
    if (decoded) {
        out.limits = decoded->limits;
        out.origin = decoded->fromBlob ? "map-blob(v6)" : "defaults(v5 老地图无 limits blob)";
        return out;
    }
    out.limits = DefaultRuleLimits();
    out.origin = "defaults(map-blob 解码失败)";
    out.error = decoded.error();
    return out;
}

}  // namespace apex::rules
