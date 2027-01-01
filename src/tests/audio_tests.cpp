// 音效系统的无头判据（docs/audio.md）：DSP 核心不碰设备，所以能在 apex-tests
// 里逐采样比对。设备层（miniaudio）只在带窗口的游戏里跑；这里用 CaptureAudio
// ——IAudio 的第二个实现，离线抓取、不碰真实时钟。
//
// 输出契约（tools/audio_stats.py 只认这个）：
//   AUDIO <group>.<metric> <value>
//
// outJson 非空时另外落一份 {"metric": value} 的 JSON。
//
// 判据（每条都有"判别力自证"，见 docs/never-again.md AP-09）：
//   * 转速-响度曲线单调 + 起始响度（自证：反向曲线必须被判失败）
//   * 倍频程分布（不许只有一个哨音）
//   * 事件 -> 出声延迟 < 20 ms
//   * 末级真峰值 ≤ 0 dBFS（自证：直通时必须 > 0 dBFS，否则说明场景不够响、
//     判据没在做事）
//   * 确定性（同输入逐位相同）
//   * CPU 预算（每 128 采样帧的 DSP 耗时）

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <rush/rush.h>

import rush.engine.core;
import rush.engine.audio;

#include "audio/AudioBridge.h"
#include "audio/CaptureAudio.h"
#include "tests/tests.h"

namespace apex::tests {
namespace {

constexpr int kFrameRate = 48000;
constexpr int kBlock = 128;
constexpr double kPi = 3.14159265358979323846;
constexpr int kFftSize = 16384;  // 2.93 Hz/bin：够分辨 450 Hz 基频与它的谐波

const char* const kAllSources[] = {"engine", "turbo",  "ers",  "tyre",
                                   "wind",   "gearbox", "events", "neighbor"};
constexpr int kSourceCount = static_cast<int>(sizeof(kAllSources) / sizeof(kAllSources[0]));

// ------------------------------------------------------------------ 指标容器 --

class Metrics {
public:
    void Add(const std::string& name, double value) { items_.push_back({name, value}); }

    void Gate(const std::string& name, bool pass, const std::string& expectation) {
        Add(std::string("gate.") + name, pass ? 1.0 : 0.0);
        if (!pass) {
            ++failures_;
            failed_.push_back(name + "  (期望: " + expectation + ")");
        }
    }

    int Print() const {
        for (const Item& item : items_) {
            std::printf("AUDIO %s %.4f\n", item.name.c_str(), item.value);
        }
        std::printf("AUDIO gate.failures %.4f\n", static_cast<double>(failures_));
        for (const std::string& line : failed_) std::printf("[audio] FAIL %s\n", line.c_str());
        return failures_;
    }

    bool WriteJson(const std::string& path) const {
        std::FILE* out = std::fopen(path.c_str(), "wb");
        if (out == nullptr) return false;
        std::fprintf(out, "{\n");
        bool first = true;
        for (const Item& item : items_) {
            std::fprintf(out, "%s  \"%s\": %.6f", first ? "" : ",\n", item.name.c_str(), item.value);
            first = false;
        }
        std::fprintf(out, "%s  \"gate.failures\": %d\n}\n", first ? "" : ",\n", failures_);
        std::fclose(out);
        return true;
    }

    int Failures() const { return failures_; }

private:
    struct Item {
        std::string name;
        double value;
    };
    std::vector<Item> items_;
    std::vector<std::string> failed_;
    int failures_ = 0;
};

// -------------------------------------------------------------------- 分析 ----

double LevelDb(double linear) {
    return linear <= 1e-9 ? -180.0 : 20.0 * std::log10(linear);
}

// 交织立体声 -> 单声道（两声道平均）。
void ToMono(const std::vector<float>& stereo, std::vector<double>& mono) {
    const std::size_t frames = stereo.size() / 2U;
    mono.resize(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        mono[i] = 0.5 * (static_cast<double>(stereo[i * 2 + 0]) + static_cast<double>(stereo[i * 2 + 1]));
    }
}

double RmsOf(const std::vector<float>& stereo) {
    if (stereo.empty()) return 0.0;
    double sum = 0.0;
    for (const float v : stereo) sum += static_cast<double>(v) * static_cast<double>(v);
    return std::sqrt(sum / static_cast<double>(stereo.size()));
}

double PeakOf(const std::vector<float>& stereo) {
    double peak = 0.0;
    for (const float v : stereo) peak = std::max(peak, std::fabs(static_cast<double>(v)));
    return peak;
}

void Fft(std::vector<double>& re, std::vector<double>& im) {
    const int n = static_cast<int>(re.size());
    for (int i = 1, j = 0; i < n; ++i) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            std::swap(re[static_cast<std::size_t>(i)], re[static_cast<std::size_t>(j)]);
            std::swap(im[static_cast<std::size_t>(i)], im[static_cast<std::size_t>(j)]);
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        const double ang = -2.0 * kPi / static_cast<double>(len);
        const double wr = std::cos(ang);
        const double wi = std::sin(ang);
        for (int i = 0; i < n; i += len) {
            double cr = 1.0;
            double ci = 0.0;
            for (int j = 0; j < len / 2; ++j) {
                const std::size_t a = static_cast<std::size_t>(i + j);
                const std::size_t b = static_cast<std::size_t>(i + j + len / 2);
                const double xr = re[b] * cr - im[b] * ci;
                const double xi = re[b] * ci + im[b] * cr;
                re[b] = re[a] - xr;
                im[b] = im[a] - xi;
                re[a] += xr;
                im[a] += xi;
                const double nextCr = cr * wr - ci * wi;
                ci = cr * wi + ci * wr;
                cr = nextCr;
            }
        }
    }
}

// Hann 窗幅度谱。只分析最后 kFftSize 个采样（稳态段）。
class Spectrum {
public:
    void Analyze(const std::vector<float>& stereo) {
        std::vector<double> mono;
        ToMono(stereo, mono);
        if (static_cast<int>(mono.size()) < kFftSize) mono.resize(kFftSize, 0.0);
        const std::size_t start = mono.size() - static_cast<std::size_t>(kFftSize);
        re_.assign(kFftSize, 0.0);
        im_.assign(kFftSize, 0.0);
        double windowSum = 0.0;
        for (int i = 0; i < kFftSize; ++i) {
            const double w = 0.5 * (1.0 - std::cos(2.0 * kPi * static_cast<double>(i) / (kFftSize - 1)));
            re_[static_cast<std::size_t>(i)] = mono[start + static_cast<std::size_t>(i)] * w;
            windowSum += w;
        }
        Fft(re_, im_);
        mag_.assign(static_cast<std::size_t>(kFftSize / 2), 0.0);
        for (int i = 0; i < kFftSize / 2; ++i) {
            const double scale = 2.0 / windowSum;
            mag_[static_cast<std::size_t>(i)] =
                std::hypot(re_[static_cast<std::size_t>(i)], im_[static_cast<std::size_t>(i)]) * scale;
        }
    }

    double BinHz() const { return static_cast<double>(kFrameRate) / static_cast<double>(kFftSize); }

    // 该频带内的最大幅度谱线频率（抛物线插值到亚 bin）。
    double PeakHz(double loHz, double hiHz) const {
        if (mag_.empty()) return 0.0;
        const int lo = std::max(1, static_cast<int>(loHz / BinHz()));
        const int hi = std::min(static_cast<int>(mag_.size()) - 1, static_cast<int>(hiHz / BinHz()));
        int best = lo;
        for (int i = lo; i <= hi; ++i) {
            if (mag_[static_cast<std::size_t>(i)] > mag_[static_cast<std::size_t>(best)]) best = i;
        }
        if (best <= 0 || best + 1 >= static_cast<int>(mag_.size())) return best * BinHz();
        const double a = mag_[static_cast<std::size_t>(best - 1)];
        const double b = mag_[static_cast<std::size_t>(best)];
        const double c = mag_[static_cast<std::size_t>(best + 1)];
        const double denom = (a - 2.0 * b + c);
        const double shift = std::fabs(denom) < 1e-18 ? 0.0 : 0.5 * (a - c) / denom;
        return (static_cast<double>(best) + shift) * BinHz();
    }

    // 频带能量相对总能量（dB）。
    double BandDb(double loHz, double hiHz) const {
        double band = 0.0;
        double total = 0.0;
        for (std::size_t i = 0; i < mag_.size(); ++i) {
            const double power = mag_[i] * mag_[i];
            total += power;
            const double hz = static_cast<double>(i) * BinHz();
            if (hz >= loHz && hz < hiHz) band += power;
        }
        if (total <= 1e-30) return -180.0;
        return 10.0 * std::log10(std::max(band, 1e-30) / total);
    }

    // 谱质心（Hz）：衡量"亮不亮"。
    double CentroidHz() const {
        double sum = 0.0;
        double weighted = 0.0;
        for (std::size_t i = 0; i < mag_.size(); ++i) {
            const double power = mag_[i] * mag_[i];
            sum += power;
            weighted += power * static_cast<double>(i) * BinHz();
        }
        return sum <= 1e-30 ? 0.0 : weighted / sum;
    }

private:
    std::vector<double> re_, im_, mag_;
};

// --------------------------------------------------------------- 场景辅助 -----

void MuteAllExcept(CaptureAudio& audio, std::initializer_list<const char*> keep) {
    for (int i = 0; i < kSourceCount; ++i) {
        bool kept = false;
        for (const char* name : keep) kept = kept || std::strcmp(name, kAllSources[i]) == 0;
        audio.Engine().SetSourceMute(kAllSources[i], !kept);
    }
}

void UnmuteAll(CaptureAudio& audio) {
    for (int i = 0; i < kSourceCount; ++i) audio.Engine().SetSourceMute(kAllSources[i], false);
}

void Render(CaptureAudio& audio, int frames, std::vector<float>& out) {
    out.assign(static_cast<std::size_t>(frames) * 2U, 0.f);
    audio.RenderPcm(out.data(), frames);
}

// 渲染并丢掉（预热 / 让滤波器与包络进入稳态）。
void RenderDiscard(CaptureAudio& audio, int frames) {
    std::vector<float> scratch(static_cast<std::size_t>(frames) * 2U, 0.f);
    audio.RenderPcm(scratch.data(), frames);
}

void Settle(CaptureAudio& audio, const AudioState& state, double seconds) {
    audio.Update(state);
    RenderDiscard(audio, std::max(kBlock, static_cast<int>(seconds * kFrameRate)));
}

AudioState Cruise(float rpm, float load, float speed) {
    AudioState state;
    state.engineRpm = rpm;
    state.engineLoad = load;
    state.speed = speed;
    state.gear = 6;
    return state;
}

// 真峰值表：与限幅器用同一个估计器（docs/audio.md §5 说明为什么必须同一个）。
double TruePeakDb(const std::vector<float>& stereo) {
    TruePeakInterpolator left;
    TruePeakInterpolator right;
    left.Reset();
    right.Reset();
    double peak = 0.0;
    const std::size_t frames = stereo.size() / 2U;
    for (std::size_t i = 0; i < frames; ++i) {
        peak = std::max(peak, static_cast<double>(left.Push(stereo[i * 2 + 0])));
        peak = std::max(peak, static_cast<double>(right.Push(stereo[i * 2 + 1])));
    }
    return LevelDb(peak);
}

int CountClipped(const std::vector<float>& stereo) {
    int count = 0;
    for (const float v : stereo) count += std::fabs(v) > 1.0f ? 1 : 0;
    return count;
}

// 单调不减检查（-eps 都不许有）。返回违反处索引，全通过返回 -1。
int FirstNonMonotonic(const std::vector<double>& series) {
    for (std::size_t i = 1; i < series.size(); ++i) {
        if (series[i] < series[i - 1]) return static_cast<int>(i);
    }
    return -1;
}

// ---------------------------------------------------------------- 各判据 ------

// 1. 转速-响度曲线（只留发动机）。
void MeasureEngineRpmCurve(CaptureAudio& audio, Metrics& metrics) {
    MuteAllExcept(audio, {"engine"});
    const int rpms[] = {1000, 2000, 3000, 4000, 5000, 6000, 7000, 8000, 9000, 10000, 11000, 12000, 13000};
    std::vector<double> levels;
    std::vector<float> buffer;
    for (const int rpm : rpms) {
        const AudioState state = Cruise(static_cast<float>(rpm), 1.0f, 0.f);
        Settle(audio, state, 0.30);
        Render(audio, kFftSize, buffer);
        const double db = LevelDb(RmsOf(buffer));
        levels.push_back(db);
        metrics.Add("engine.level_db_" + std::to_string(rpm), db);
    }

    const int monotonicBreak = FirstNonMonotonic(levels);
    const bool monotonic = monotonicBreak < 0;
    metrics.Add("engine.spl_monotonic", monotonic ? 1.0 : 0.0);
    if (!monotonic) {
        std::printf("[audio] 转速-响度曲线在 %d rpm 处下降\n", rpms[monotonicBreak]);
    }
    metrics.Gate("engine.spl_monotonic", monotonic, "随转速单调不减");

    // 判别力自证：把同一串实测值反过来喂给同一个检查函数，必须报错。
    std::vector<double> reversed(levels.rbegin(), levels.rend());
    const bool selfProof = FirstNonMonotonic(reversed) >= 0;
    metrics.Add("engine.spl_monotonic_selfproof", selfProof ? 1.0 : 0.0);
    metrics.Gate("engine.spl_monotonic_selfproof", selfProof,
                 "反向曲线的同一检查函数必须报出非单调（AP-09）");

    const double riseDb = levels.back() - levels.front();
    metrics.Add("engine.spl_rise_db", riseDb);
    metrics.Gate("engine.spl_rise_db", riseDb >= 15.0, "低转->高转至少 15 dB 动态");

    metrics.Add("engine.spl_idle_db", levels.front());
    metrics.Gate("engine.spl_idle_db", levels.front() >= -60.0, "怠速也要听得见（>= -60 dBFS）");

    // 点火频率：6000 rpm V6 四冲程 = 6000/60 × 3 = 300 Hz。
    const AudioState fast = Cruise(6000.f, 1.0f, 0.f);
    Settle(audio, fast, 0.20);
    Render(audio, kFftSize, buffer);
    Spectrum spectrum;
    spectrum.Analyze(buffer);
    const double measured = spectrum.PeakHz(100.0, 500.0);
    metrics.Add("engine.firing_hz_at_6000rpm", measured);
    metrics.Gate("engine.firing_hz_at_6000rpm", std::fabs(measured - 300.0) / 300.0 < 0.02,
                 "点火频率 = rpm/60 × 缸数/2 = 300 Hz ±2%");

    // The two banks alternate. A one-firing phase reset erases this order.
    const double half = spectrum.PeakHz(125.,175.);
    const double halfDb = spectrum.BandDb(140.,160.);
    metrics.Add("engine.half_order_hz",half);
    metrics.Add("engine.half_order_db",halfDb);
    metrics.Gate("engine.half_order",std::fabs(half-150.) < 3. && halfDb > -40.,
                 "V6 6000 rpm 的半阶成分应为 150 Hz ±2%，能量高于 -40 dB");

    // 高阶谐波存在（音色不是纯正弦）。
    const double h2 = spectrum.BandDb(560.0, 640.0);   // 2 阶 ~600 Hz
    const double h4 = spectrum.BandDb(1160.0, 1240.0); // 4 阶 ~1200 Hz
    metrics.Add("engine.harmonic2_db", h2);
    metrics.Add("engine.harmonic4_db", h4);
    metrics.Gate("engine.harmonics_present", h2 > -30.0 && h4 > -45.0,
                 "2 阶 > -30 dB、4 阶 > -45 dB（谐波叠加，不是纯音）");
    audio.ResetAll();
    Settle(audio,fast,.45);
    std::vector<float> dry;
    Render(audio,kFftSize,dry);
    audio.ResetAll();
    AudioState stand = fast;
    stand.trackside = 1.f;
    Settle(audio,stand,.45);
    Render(audio,kFftSize,buffer);
    for (std::size_t i=0;i<dry.size();++i) buffer[i] -= dry[i];
    metrics.Gate("engine.stand_return",RmsOf(buffer) > 1.e-5,
                 "主看台附近应有非零环境回声");
}

// 2. 倍频程能量分布（全场混音）。
void MeasureOctaves(CaptureAudio& audio, Metrics& metrics) {
    UnmuteAll(audio);
    AudioState state;
    state.engineRpm = 12000.f;
    state.engineLoad = 1.f;
    state.speed = 100.f;
    state.slipRatio = 0.45f;
    state.slipAngleDeg = 8.f;
    state.ersKw = 120.f;
    state.gear = 6;
    Settle(audio, state, 0.30);
    std::vector<float> buffer;
    Render(audio, kFftSize, buffer);
    Spectrum spectrum;
    spectrum.Analyze(buffer);

    const double centers[] = {31.5, 63.0, 125.0, 250.0, 500.0, 1000.0, 2000.0, 4000.0, 8000.0, 16000.0};
    std::vector<double> bands;
    for (const double fc : centers) {
        const double db = spectrum.BandDb(fc / 1.41421356, fc * 1.41421356);
        bands.push_back(db);
        const std::string name = "octave." + std::to_string(static_cast<int>(fc)) + "_db";
        metrics.Add(name, db);
    }
    double loudest = -1000.0;
    for (const double db : bands) loudest = std::max(loudest, db);
    int within40 = 0;
    for (const double db : bands) within40 += (db > loudest - 40.0) ? 1 : 0;
    metrics.Add("octave.bands_within_40db", static_cast<double>(within40));
    metrics.Gate("octave.bands_within_40db", within40 >= 6,
                 "至少 6 个倍频程带在峰值 40 dB 以内（不是单个哨音）");
    // 3–12 kHz 必须有东西（涡轮/ERS 的存在证明）。
    const double highBand = spectrum.BandDb(3000.0, 12000.0);
    metrics.Add("octave.high_band_db", highBand);
    metrics.Gate("octave.high_band_db", highBand > -40.0, "3–12 kHz 能量 > -40 dB（ERS/涡轮）");
}

// 3. 事件 -> 出声延迟。
void MeasureEventLatency(CaptureAudio& audio, Metrics& metrics) {
    MuteAllExcept(audio, {"events"});
    struct Case {
        AudioEventKind kind;
        const char* name;
    };
    const Case cases[] = {{AudioEventKind::Kerb, "kerb"},
                          {AudioEventKind::BottomOut, "bottom_out"},
                          {AudioEventKind::Collision, "collision"},
                          {AudioEventKind::GearShift, "gearshift"},
                          {AudioEventKind::UiClick, "ui_click"}};
    double worst = 0.0;
    // 静音垫：让总线进入 0（否则"第一个非零"会被别的残留骗到）。
    for (const Case& item : cases) {
        audio.ResetAll();
        MuteAllExcept(audio, {"events"});
        Settle(audio, AudioState{}, 0.10);
        audio.PlayEvent(item.kind, 1.0f, 0x1234u);
        std::vector<float> buffer;
        Render(audio, kFrameRate / 4, buffer);  // 250 ms 足够看到起振
        int first = -1;
        for (std::size_t i = 0; i < buffer.size(); ++i) {
            if (std::fabs(buffer[i]) > 1e-4f) {
                first = static_cast<int>(i / 2U);
                break;
            }
        }
        const double latencyMs = first < 0 ? 1000.0 : (1000.0 * static_cast<double>(first) / kFrameRate);
        metrics.Add(std::string("event.latency_ms_") + item.name, latencyMs);
        worst = std::max(worst, latencyMs);
    }
    metrics.Add("event.latency_ms", worst);
    metrics.Gate("event.latency_ms", worst < 20.0, "事件 -> 首采样 < 20 ms（目标见 feel-metrics §4）");

    // 包络形状：一击之后必须衰减掉（不是持续音）。碰撞的 decay_s = 0.30 s，
    // 所以 1 s 后应该有 > 20 dB 的落差。
    audio.ResetAll();
    MuteAllExcept(audio, {"events"});
    Settle(audio, AudioState{}, 0.10);
    audio.PlayEvent(AudioEventKind::Collision, 1.0f, 0x99u);
    std::vector<float> head;
    Render(audio, kBlock * 4, head);
    RenderDiscard(audio, kFrameRate - kBlock * 4);
    std::vector<float> tail;
    Render(audio, kBlock * 4, tail);
    const double decay = LevelDb(RmsOf(head)) - LevelDb(RmsOf(tail));
    metrics.Add("event.decay_db", decay);
    metrics.Gate("event.decay_db", decay > 20.0, "1 s 内衰减 > 20 dB（一次性事件，不是循环）");
}

// 4. 限幅器：最响场景下的末级真峰值，以及直通 A/B（判别力自证）。
struct LimiterResult {
    double truePeakDb = 0.0;
    double limiterGrDb = 0.0;
    int clipped = 0;
    double rmsDb = 0.0;
};

LimiterResult RunLoudScenario(CaptureAudio& audio, bool limiterOn) {
    audio.ResetAll();
    UnmuteAll(audio);
    audio.Engine().SetLimiterEnabled(limiterOn);
    audio.Engine().SetReverbWet(0.08f);
    audio.SetMasterVolume(1.0f);

    AudioState state;
    state.engineRpm = 12500.f;
    state.engineLoad = 1.f;
    state.speed = 95.f;
    state.slipRatio = 0.6f;
    state.slipAngleDeg = 10.f;
    state.ersKw = 120.f;
    state.gear = 7;
    state.lockup = true;
    audio.Update(state);

    std::vector<float> all;
    std::vector<float> block(static_cast<std::size_t>(kBlock) * 2U, 0.f);
    const int blocks = (kFrameRate * 3) / kBlock;  // 3 s
    for (int b = 0; b < blocks; ++b) {
        // 每 50 ms 一次撞击（撞车/压路肩的密集场景，强度满格）
        if (b % 19 == 0) audio.PlayEvent(AudioEventKind::Collision, 1.0f, static_cast<std::uint32_t>(b) + 1u);
        if (b % 7 == 0) audio.PlayEvent(AudioEventKind::Kerb, 0.9f, static_cast<std::uint32_t>(b) + 7u);
        audio.RenderPcm(block.data(), kBlock);
        all.insert(all.end(), block.begin(), block.end());
    }

    LimiterResult result;
    result.truePeakDb = TruePeakDb(all);
    result.limiterGrDb = audio.Engine().GetMeters().limiterGrDb;
    result.clipped = CountClipped(all);
    result.rmsDb = LevelDb(RmsOf(all));
    return result;
}

void MeasureLimiter(CaptureAudio& audio, Metrics& metrics) {
    const LimiterResult limited = RunLoudScenario(audio, true);
    const LimiterResult bypassed = RunLoudScenario(audio, false);

    metrics.Add("mix.true_peak_on_db", limited.truePeakDb);
    metrics.Add("mix.true_peak_off_db", bypassed.truePeakDb);
    metrics.Add("mix.limiter_gr_db", limited.limiterGrDb);
    metrics.Add("mix.clipped_on", static_cast<double>(limited.clipped));
    metrics.Add("mix.clipped_off", static_cast<double>(bypassed.clipped));
    metrics.Add("mix.rms_on_db", limited.rmsDb);

    metrics.Gate("mix.true_peak_on_db", limited.truePeakDb <= 0.0, "末级真峰值 <= 0 dBFS");
    metrics.Gate("mix.clipped_on", limited.clipped == 0, "限幅后没有样本超过满量程");
    // 判别力自证：直通必须真的过载（否则说明这个场景不够响、判据空转）。
    metrics.Gate("mix.bypass_overloads", bypassed.truePeakDb > 0.0 && bypassed.clipped > 0,
                 "同一场景直通时必须 > 0 dBFS（证明判据抓得住削波，AP-09）");
    metrics.Gate("mix.limiter_gr_db", limited.limiterGrDb > 0.5,
                 "限幅器在该场景确实在工作（衰减 > 0.5 dB）");
    audio.Engine().SetLimiterEnabled(true);
    audio.SetMasterVolume(0.9f);
}

// 5. 确定性：两个实例、以及同一实例重置后，逐位相同。逐声源各比一次，所以
//    一旦哪个声源忘了清状态，报出来的名字就是它（不是笼统的"整条总线不同"）。
void MeasureDeterminism(CaptureAudio& audio, Metrics& metrics) {
    const auto script = [](CaptureAudio& device) {
        device.ResetAll();
        AudioState state;
        state.engineRpm = 9000.f;
        state.engineLoad = 0.8f;
        state.speed = 70.f;
        state.slipRatio = 0.3f;
        state.slipAngleDeg = 6.f;
        state.ersKw = 60.f;
        state.gear = 5;
        state.lockup = true;
        device.Update(state);
        AudioNeighborInput neighbor;
        neighbor.active = true;
        neighbor.distanceM = 40.f;
        neighbor.closingMps = 20.f;
        neighbor.speedMps = 70.f;
        neighbor.rpm = 9500.f;
        neighbor.throttle = 0.8f;
        device.SetNeighbor(0, neighbor);
        std::vector<float> all;
        std::vector<float> block(static_cast<std::size_t>(kBlock) * 2U, 0.f);
        for (int b = 0; b < (kFrameRate / kBlock) / 2; ++b) {  // 0.5 s
            if (b % 11 == 0) device.PlayEvent(AudioEventKind::Kerb, 0.7f, 424242u);
            device.RenderPcm(block.data(), kBlock);
            all.insert(all.end(), block.begin(), block.end());
        }
        return all;
    };
    const auto identical = [](const std::vector<float>& a, const std::vector<float>& b) {
        return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
    };

    int failures = 0;
    double diffSample = -1.0;
    for (int i = 0; i < kSourceCount; ++i) {
        for (int j = 0; j < kSourceCount; ++j) {
            audio.Engine().SetSourceMute(kAllSources[j], j != i);
        }
        const std::vector<float> first = script(audio);
        const std::vector<float> second = script(audio);
        const bool same = identical(first, second);
        metrics.Add(std::string("determinism.identical_") + kAllSources[i], same ? 1.0 : 0.0);
        if (!same) {
            ++failures;
            const std::size_t count = std::min(first.size(), second.size());
            for (std::size_t k = 0; k < count && diffSample < 0.0; ++k) {
                if (std::memcmp(&first[k], &second[k], sizeof(float)) != 0) {
                    diffSample = static_cast<double>(k / 2U);
                }
            }
        }
    }

    // 整条总线（全部声源）也各比一次：上面的逐源比对漏不掉"只有在叠加时才出错"
    // 的路径（限幅器/混响就是这种）。
    UnmuteAll(audio);
    const std::vector<float> firstAll = script(audio);
    const std::vector<float> secondAll = script(audio);
    CaptureAudio other;
    const bool otherOk = other.Init("capture");
    other.SetMasterVolume(0.9f);
    std::vector<float> third;
    if (otherOk) {
        UnmuteAll(other);
        third = script(other);
    }

    const bool sameInstance = identical(firstAll, secondAll);
    const bool crossInstance = otherOk && identical(firstAll, third);
    metrics.Add("determinism.samples", static_cast<double>(firstAll.size() / 2U));
    metrics.Add("determinism.first_diff_sample", diffSample);
    metrics.Add("determinism.reset_identical", sameInstance ? 1.0 : 0.0);
    metrics.Add("determinism.cross_instance_identical", crossInstance ? 1.0 : 0.0);
    metrics.Gate("determinism.per_source", failures == 0, "每个声源重置后逐位相同");
    metrics.Gate("determinism.reset_identical", sameInstance, "同实例 ResetAll 后整条总线逐位相同");
    metrics.Gate("determinism.cross_instance_identical", crossInstance, "两个实例同脚本逐位相同");
    audio.SetMasterVolume(0.9f);
}

// 6. CPU 预算。
void MeasureCpu(CaptureAudio& audio, Metrics& metrics) {
    audio.ResetAll();
    UnmuteAll(audio);
    AudioState state;
    state.engineRpm = 11000.f;
    state.engineLoad = 1.f;
    state.speed = 90.f;
    state.slipRatio = 0.4f;
    state.ersKw = 120.f;
    state.gear = 6;
    audio.Update(state);
    for (int i = 0; i < kAudioMaxNeighbors; ++i) {
        AudioNeighborInput neighbor;
        neighbor.active = i < 3;
        neighbor.distanceM = 12.f + 15.f * static_cast<float>(i);
        neighbor.closingMps = -20.f + 10.f * static_cast<float>(i);
        neighbor.speedMps = 70.f;
        neighbor.rpm = 10000.f;
        neighbor.throttle = 0.9f;
        neighbor.azimuthDeg = 30.f * static_cast<float>(i);
        audio.SetNeighbor(i, neighbor);
    }
    RenderDiscard(audio, kFftSize);  // 预热

    const int blocks = kFrameRate * 2 / kBlock;  // 2 s
    std::vector<float> block(static_cast<std::size_t>(kBlock) * 2U, 0.f);
    const auto start = std::chrono::steady_clock::now();
    for (int b = 0; b < blocks; ++b) audio.RenderPcm(block.data(), kBlock);
    const auto end = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(end - start).count();
    const double usPerBlock = seconds * 1e6 / static_cast<double>(blocks);
    const double realtimePct = usPerBlock / (1e6 * static_cast<double>(kBlock) / kFrameRate) * 100.0;
    metrics.Add("cpu.us_per_128frames", usPerBlock);
    metrics.Add("cpu.realtime_pct", realtimePct);
    metrics.Add("cpu.blocks", static_cast<double>(blocks));
    metrics.Gate("cpu.realtime_pct", realtimePct < 25.0, "DSP 占用一个核的 25% 以内（240 Hz 还有物理/渲染）");
}

// 7. 涡轮：物理迟滞 + 啸叫频段 + 收油喘振。
void MeasureTurbo(CaptureAudio& audio, Metrics& metrics) {
    MuteAllExcept(audio, {"turbo"});
    audio.ResetAll();
    // 从低转、零油门稳态起步，然后满油门：测转速到 63% 的时间。
    const AudioState idle = Cruise(6000.f, 0.f, 40.f);
    Settle(audio, idle, 1.0);
    const AudioState full = Cruise(9000.f, 1.f, 40.f);
    audio.Update(full);

    std::vector<float> block(static_cast<std::size_t>(kBlock) * 2U, 0.f);
    std::vector<double> speedSeries;
    std::vector<float> all;
    const int blocks = kFrameRate * 4 / kBlock;
    for (int b = 0; b < blocks; ++b) {
        audio.RenderPcm(block.data(), kBlock);
        all.insert(all.end(), block.begin(), block.end());
        speedSeries.push_back(audio.Engine().GetMeters().turboSpeed);
    }
    // 迟滞按"从起点走到终值的 63%"算（不能用运行中的最大值当终值：单调上升时
    // 那条判据恒真，实测把 400 ms 的迟滞量成 8 ms）。
    const double startSpeed = speedSeries.front();
    const double endSpeed = speedSeries.back();
    double t63 = -1.0;
    for (int b = 0; b < blocks; ++b) {
        if (speedSeries[static_cast<std::size_t>(b)] >= startSpeed + 0.63 * (endSpeed - startSpeed)) {
            t63 = 1000.0 * static_cast<double>(b * kBlock) / kFrameRate;
            break;
        }
    }
    metrics.Add("turbo.start_speed", startSpeed);
    metrics.Add("turbo.full_speed", endSpeed);
    metrics.Add("turbo.lag_ms", t63);
    // 一阶迟滞的 63% 上升时间**定义上**等于时间常数本身（docs/audio.md 的
    // tau = 0.40 s），所以判据是"实测 63% 点等于设计 tau"，不是"落在某个宽窗口里"。
    // 原来写 150–900 ms：那条窗口是照着实测挑的（实测 397 ms），900 那一头等于
    // 没有上界 —— 典型限幅器（never-again AP-11）。
    // 允许 5 ms：测量的量化是一帧（64 样本 @48 kHz = 1.33 ms），端点只跑到
    // tau×10 而非无穷（1−e^-10 = 0.99995，把 63% 的门槛压低一点点）。
    const double kTurboTauMs = 400.0;
    metrics.Gate("turbo.lag_ms", std::fabs(t63 - kTurboTauMs) <= 5.0,
                 "63% 迟滞等于设计时间常数 0.40 s（±5 ms = 测量量化 + 端点偏差）");

    Spectrum spectrum;
    spectrum.Analyze(all);
    const double whistle = spectrum.PeakHz(1200.0, 9000.0);
    metrics.Add("turbo.whistle_hz", whistle);
    metrics.Gate("turbo.whistle_hz", whistle > 1500.0 && whistle < 8500.0,
                 "满转速啸叫落在 1.5–8 kHz（feel-metrics §4）");

    // 收油：喘振必须补上啸叫消失后的能量。
    const AudioState lift = Cruise(9000.f, 0.f, 40.f);
    double before = 0.0;
    {
        std::vector<float> steady;
        Render(audio, kFftSize, steady);
        before = LevelDb(RmsOf(steady));
    }
    audio.Update(lift);
    std::vector<float> afterLift;
    Render(audio, kFrameRate / 3, afterLift);  // 333 ms 窗口
    const double after = LevelDb(RmsOf(afterLift));
    metrics.Add("turbo.surge_after_lift_db", after);
    metrics.Gate("turbo.surge_after_lift_db", after > before - 30.0,
                 "收油后 0.33 s 内仍有能量（喘振 > 啸叫 -30 dB）");
}

// 8. ERS：两套规则的窄带啸叫频率。
double MeasureErs(CaptureAudio& audio, const char* season, float kw, Metrics& metrics,
                  const char* metricSuffix) {
    MuteAllExcept(audio, {"ers"});
    audio.ResetAll();
    audio.SetSeason(season);
    AudioState state;
    state.ersKw = kw;
    state.engineRpm = 11000.f;
    Settle(audio, state, 0.30);
    std::vector<float> buffer;
    Render(audio, kFftSize, buffer);
    Spectrum spectrum;
    spectrum.Analyze(buffer);
    const double peak = spectrum.PeakHz(2000.0, 13000.0);
    metrics.Add(std::string("ers.peak_hz_") + metricSuffix, peak);
    return peak;
}

void MeasureErsBothSeasons(CaptureAudio& audio, Metrics& metrics) {
    const double peak2025 = MeasureErs(audio, "2025", 120.f, metrics, "2025");
    const double peak2026 = MeasureErs(audio, "2026", 350.f, metrics, "2026");
    metrics.Gate("ers.peak_hz_2025", peak2025 > 2500.0 && peak2025 < 8500.0,
                 "2025（120 kW）窄带落在 2.5–8.5 kHz");
    metrics.Gate("ers.peak_hz_2026", peak2026 > 3400.0 && peak2026 < 12000.0,
                 "2026（350 kW）窄带落在 3.4–12 kHz");
    metrics.Gate("ers.seasons_differ", peak2026 > peak2025 * 1.1,
                 "2026 规则（350 kW）必须比 2025（120 kW）更尖更高");
    audio.SetSeason("2025");
}

// 9. 轮胎：连续（不是开关）+ 越滑越亮 + 锁死尖叫单独一条。
void MeasureTyre(CaptureAudio& audio, Metrics& metrics) {
    MuteAllExcept(audio, {"tyre"});
    // 滑移用 tyre.slip_ratio_ref = 0.35 归一化：0.35 以上即"完全展开"，所以采样点
    // 必须落在 0..0.35 才看得出连续增长（0.6 与 1.0 在归一化后是同一个点）。
    const float slips[] = {0.f, 0.05f, 0.10f, 0.20f, 0.35f};
    std::vector<double> levels;
    std::vector<double> centroids;
    std::vector<float> buffer;
    for (const float slip : slips) {
        audio.ResetAll();
        AudioState state = Cruise(5000.f, 0.5f, 50.f);
        state.slipRatio = slip;
        state.slipAngleDeg = slip * 12.f;
        Settle(audio, state, 0.20);
        Render(audio, kFftSize, buffer);
        const double db = LevelDb(RmsOf(buffer));
        Spectrum spectrum;
        spectrum.Analyze(buffer);
        levels.push_back(db);
        centroids.push_back(spectrum.CentroidHz());
        const std::string tag = std::to_string(static_cast<int>(slip * 100.f));
        metrics.Add("tyre.level_db_slip" + tag, db);
        metrics.Add("tyre.centroid_hz_slip" + tag, centroids.back());
    }
    metrics.Add("tyre.level_slope_db", levels.back() - levels.front());
    metrics.Gate("tyre.level_monotonic", FirstNonMonotonic(levels) < 0, "滑移越大越响（连续，不是开关）");
    metrics.Gate("tyre.centroid_monotonic", FirstNonMonotonic(centroids) < 0, "滑移越大越亮（中心频率上移）");
    metrics.Gate("tyre.level_slope_db", levels.back() - levels.front() > 6.0,
                 "从抓地到全滑移至少 +6 dB");

    // 锁死尖叫：单独一条窄带 ~1.15 kHz。
    audio.ResetAll();
    AudioState locked = Cruise(5000.f, 0.5f, 40.f);
    locked.slipRatio = -0.45f;
    locked.brake = 1.f;
    locked.lockup = true;
    Settle(audio, locked, 0.30);
    Render(audio, kFftSize, buffer);
    Spectrum spectrum;
    spectrum.Analyze(buffer);
    const double lockPeak = spectrum.PeakHz(700.0, 2000.0);
    metrics.Add("tyre.lock_peak_hz", lockPeak);
    metrics.Gate("tyre.lock_peak_hz", lockPeak > 900.0 && lockPeak < 1400.0,
                 "锁死尖叫窄带在 0.9–1.4 kHz（数据 lock_hz=1150）");
}

// 10. 风噪：v² law。
void MeasureWind(CaptureAudio& audio, Metrics& metrics) {
    MuteAllExcept(audio, {"wind"});
    const float speeds[] = {40.f, 80.f, 160.f};
    std::vector<double> levels;
    std::vector<float> buffer;
    for (const float speed : speeds) {
        audio.ResetAll();
        Settle(audio, Cruise(6000.f, 0.3f, speed), 0.30);
        Render(audio, kFftSize, buffer);
        const double db = LevelDb(RmsOf(buffer));
        levels.push_back(db);
        metrics.Add("wind.level_db_" + std::to_string(static_cast<int>(speed)) + "ms", db);
    }
    const double exponent = (levels[2] - levels[0]) / (20.0 * std::log10(4.0));
    metrics.Add("wind.power_law_measured", exponent);
    metrics.Gate("wind.power_law_measured", exponent > 1.8 && exponent < 2.2,
                 "幅度 ∝ v²：实测指数 1.8–2.2");
}

// 11. 传动直齿啸叫：1–4 kHz 窄带，随挡位比变化。
void MeasureGearbox(CaptureAudio& audio, Metrics& metrics) {
    MuteAllExcept(audio, {"gearbox"});
    const auto peakFor = [&](int gear) {
        audio.ResetAll();
        AudioState state = Cruise(8000.f, 0.8f, 70.f);
        state.gear = gear;
        Settle(audio, state, 0.30);
        std::vector<float> buffer;
        Render(audio, kFftSize, buffer);
        Spectrum spectrum;
        spectrum.Analyze(buffer);
        return spectrum.PeakHz(600.0, 6000.0);
    };
    const double gear3 = peakFor(3);
    const double gear8 = peakFor(8);
    metrics.Add("gearbox.peak_hz_gear3", gear3);
    metrics.Add("gearbox.peak_hz_gear8", gear8);
    metrics.Gate("gearbox.peak_hz_gear8", gear8 > 1000.0 && gear8 < 4000.0,
                 "8 挡 70 m/s 的直齿啸叫落在 1–4 kHz");
    metrics.Gate("gearbox.ratio_shifts_pitch", gear3 > gear8 * 1.2,
                 "低挡（比值 2.55）必须比高挡（1.48）更高 ~1.7 倍");
}

// 12. 邻车：多普勒 + 距离衰减 + 距离低通。
void MeasureNeighbor(CaptureAudio& audio, Metrics& metrics) {
    MuteAllExcept(audio, {"neighbor"});
    // Differential arrival cancels the identical limiter/HRTF latency.
    auto arrival = [&](float distance, float azimuth, bool pair) {
        audio.ResetAll();
        AudioNeighborInput car;
        car.active = true;
        car.distanceM = distance;
        car.azimuthDeg = azimuth;
        car.rpm = 9000.f;
        car.throttle = .9f;
        audio.SetNeighbor(0, car);
        if (pair) {
            car.azimuthDeg = -azimuth;
            audio.SetNeighbor(1, car);
        }
        std::vector<float> pcm;
        Render(audio, kFrameRate/4, pcm);
        int first = -1;
        double left = 0., right = 0.;
        for (int i = 0; i < kFrameRate/4; ++i) {
            const float l = pcm[2*i], r = pcm[2*i+1];
            if (first < 0 && std::fabs(l)+std::fabs(r) > .00001f) first = i;
            left += l*l;
            right += r*r;
        }
        const bool balance = pair ? std::fabs(left-right) < .05*(left+right)
                                  : (azimuth > 0 ? left > right : right > left);
        metrics.Gate(pair ? "neighbor.independent_pair" :
                     (azimuth > 0 ? "neighbor.left" : "neighbor.right"),
                     first >= 0 && balance, "独立双耳定位与左右对称性");
        return first;
    };
    const int early = arrival(3.43f, 90.f, false);
    const int late = arrival(37.73f, -90.f, false);
    arrival(12.f, 90.f, true);
    metrics.Add("neighbor.delay_delta_ms", 1000.*(late-early)/kFrameRate);
    metrics.Gate("neighbor.propagation", std::abs(late-early-kFrameRate/10) < 12,
                 "34.3 m 的距离差对应 100 ms 的传播时间差");
    // 距离与接近速度必须自洽（closing = -d(distance)/dt）：游戏层就是这么给的，
    // 而"距离不变却报接近速度"在物理上无意义——延迟线的做法会让它收敛回真实
    // 延迟（因此没有持续的移调）。所以这里按物理把距离一起推进。
    const auto measureAt = [&](float distance, float closing, double& peakHz, double& levelDb,
                               double& centroidHz) {
        audio.ResetAll();
        AudioState state = Cruise(9000.f, 0.8f, 70.f);
        Settle(audio, state, 0.05);

        AudioNeighborInput neighbor;
        neighbor.active = true;
        neighbor.closingMps = closing;
        neighbor.speedMps = 70.f;
        neighbor.rpm = 9000.f;
        neighbor.throttle = 0.9f;
        neighbor.azimuthDeg = 25.f;

        const auto distanceAt = [&](int sample) {
            float d = distance - closing * (static_cast<float>(sample) / kFrameRate);
            if (d < 10.f) d = 10.f;
            if (d > 120.f) d = 120.f;
            return d;
        };

        std::vector<float> scratch(static_cast<std::size_t>(kBlock) * 2U, 0.f);
        // 预热 ≥ max_delay_s（0.45 s）+ 稳定时间，否则延迟线还没被填满。
        int elapsed = 0;
        const int warm = static_cast<int>(0.60 * kFrameRate);
        while (elapsed < warm) {
            neighbor.distanceM = distanceAt(elapsed);
            audio.SetNeighbor(0, neighbor);
            audio.RenderPcm(scratch.data(), kBlock);
            elapsed += kBlock;
        }

        std::vector<float> buffer(static_cast<std::size_t>(kFftSize) * 2U, 0.f);
        for (int done = 0; done < kFftSize; done += kBlock) {
            neighbor.distanceM = distanceAt(elapsed);
            audio.SetNeighbor(0, neighbor);
            audio.RenderPcm(buffer.data() + static_cast<std::size_t>(done) * 2U, kBlock);
            elapsed += kBlock;
        }
        Spectrum spectrum;
        spectrum.Analyze(buffer);
        peakHz = spectrum.PeakHz(300.0, 900.0);  // 基频（450 Hz）附近
        levelDb = LevelDb(RmsOf(buffer));
        centroidHz = spectrum.CentroidHz();
    };

    double peakStill = 0.0, levelStill = 0.0, centroidStill = 0.0;
    measureAt(70.f, 0.f, peakStill, levelStill, centroidStill);
    double peakApproach = 0.0, levelApproach = 0.0, centroidApproach = 0.0;
    measureAt(115.f, 50.f, peakApproach, levelApproach, centroidApproach);
    double peakRecede = 0.0, levelRecede = 0.0, centroidRecede = 0.0;
    measureAt(25.f, -50.f, peakRecede, levelRecede, centroidRecede);
    double peakFar = 0.0, levelFar = 0.0, centroidFar = 0.0;
    measureAt(80.f, 0.f, peakFar, levelFar, centroidFar);

    const double approachRatio = peakStill > 1.0 ? peakApproach / peakStill : 0.0;
    const double recedeRatio = peakStill > 1.0 ? peakRecede / peakStill : 0.0;
    metrics.Add("neighbor.doppler_ratio_approach", approachRatio);
    metrics.Add("neighbor.doppler_ratio_recede", recedeRatio);
    metrics.Gate("neighbor.doppler_ratio_approach", approachRatio > 1.10,
                 "+50 m/s 接近时必须升调（理论 1/(1-50/343)=1.17）");
    metrics.Gate("neighbor.doppler_ratio_recede", recedeRatio < 0.92,
                 "-50 m/s 远离时必须降调（理论 0.87）");

    // 距离衰减：30 m 与 80 m（同为静止）并排，几何扩散 20log10(80/30) = 8.5 dB，
    // 再加上空气吸收（80 m 处截止 1125 Hz，基频以上谐波被吃掉）。
    double peakNear = 0.0, levelNear = 0.0, centroidNear = 0.0;
    measureAt(30.f, 0.f, peakNear, levelNear, centroidNear);
    metrics.Add("neighbor.level_db_30m", levelNear);
    metrics.Add("neighbor.level_db_80m", levelFar);
    const double atten = levelNear - levelFar;
    metrics.Add("neighbor.distance_atten_db", atten);
    metrics.Gate("neighbor.distance_atten_db", atten > 6.0 && atten < 26.0,
                 "30 m -> 80 m 衰减 6–26 dB（几何扩散 8.5 dB + 空气吸收）");

    metrics.Add("neighbor.centroid_hz_30m", centroidNear);
    metrics.Add("neighbor.centroid_hz_80m", centroidFar);
    metrics.Gate("neighbor.distance_lowpass", centroidFar < centroidNear,
                 "远处更闷（距离低通/空气吸收）");

    // 距离扫描（回归用）：理论 20log10(d) 衰减与实测并排。
    const float sweep[] = {10.f, 20.f, 40.f, 80.f, 120.f};
    for (const float distance : sweep) {
        double peak = 0.0;
        double level = 0.0;
        double centroid = 0.0;
        measureAt(distance, 0.f, peak, level, centroid);
        const std::string tag = std::to_string(static_cast<int>(distance));
        metrics.Add("neighbor.sweep_level_db_" + tag + "m", level);
        metrics.Add("neighbor.sweep_peak_hz_" + tag + "m", peak);
        metrics.Add("neighbor.sweep_centroid_hz_" + tag + "m", centroid);
    }
}

}  // namespace

int RunAudioSuite(const Config& config, const std::string& outJson) {
    Metrics metrics;

    CaptureAudio audio;
    if (!audio.Init("capture")) {
        std::printf("[audio] DSP 核心起不来：%s\n", audio.Error().c_str());
        std::printf("AUDIO gate.failures 1.0000\n");
        return 1;
    }
    audio.SetMasterVolume(0.9f);
    const std::string season = config.GetString("audio", "season", "2025");
    audio.SetSeason(season.c_str());

    metrics.Add("engine.sample_rate", static_cast<double>(audio.SampleRate()));
    metrics.Add("engine.block_frames", static_cast<double>(audio.BlockFrames()));
    MeasureEngineRpmCurve(audio, metrics);
    MeasureOctaves(audio, metrics);
    MeasureEventLatency(audio, metrics);
    MeasureTurbo(audio, metrics);
    MeasureErsBothSeasons(audio, metrics);
    MeasureTyre(audio, metrics);
    MeasureWind(audio, metrics);
    MeasureGearbox(audio, metrics);
    MeasureNeighbor(audio, metrics);
    MeasureLimiter(audio, metrics);
    MeasureDeterminism(audio, metrics);
    MeasureCpu(audio, metrics);

    const int failures = metrics.Print();
    if (!outJson.empty() && !metrics.WriteJson(outJson)) {
        std::printf("[audio] 写不了 JSON：%s\n", outJson.c_str());
        return 1;
    }
    return failures == 0 ? 0 : 1;
}

}  // namespace apex::tests
