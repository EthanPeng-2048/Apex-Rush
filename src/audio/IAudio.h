#pragma once

#include <cstdint>

import rush.engine.audio;

namespace apex {

// Per-frame audio state pushed by the game (player car telemetry).
//
// 字段全部有默认值：只要不填，行为与旧版一致（静音的一侧），所以接线可以按车
// 状态逐个补齐而不用一次性改完所有调用点。
struct AudioState {
    float engineRpm = 0.f;
    float engineLoad = 0.f;   // 0..1 throttle
    float speed = 0.f;        // m/s
    float skid = 0.f;         // 0..1 tire slip（四轮最大，旧字段）
    // v3.0.1 音频子系统（docs/audio.md §3）
    float brake = 0.f;        // 0..1
    float slipRatio = 0.f;    // 四轮极值，负 = 锁死方向
    float slipAngleDeg = 0.f; // 四轮最大滑移角
    float ersKw = 0.f;        // 部署为正、回收为负
    float lateralG = 0.f;
    int gear = 1;             // 1..N，0 = 倒挡
    float trackside = 0.f;
    bool lockup = false;      // 有轮子锁死
};

// 设备层的接口（docs/audio.md §2）。**这一层只管设备**：把控制量交给引擎里的
// DSP 核心（rush.engine.audio），把交织立体声取回来。两个实现：
//   * MiniaudioAudio —— 真设备（WASAPI/DirectSound/WinMM/CoreAudio/ALSA/WebAudio）
//   * CaptureAudio   —— 离线抓取，给 apex-tests 无头运行（不碰真时钟、不要声卡）
class IAudio {
public:
    virtual ~IAudio() = default;

    // backendName: "auto" (default) or a platform backend like "wasapi",
    // "directsound", "winmm", "alsa", "webaudio". Unknown names fall back.
    virtual bool Init(const char* backendName) = 0;
    virtual void Shutdown() = 0;

    // Live setting changes from the settings menu.
    virtual void SetMasterVolume(float volume01) = 0;
    virtual void SetBackend(const char* backendName) = 0;

    virtual void Update(const AudioState& state) = 0;
    virtual void PlayImpact(float strength01) = 0;
    virtual void PlayUIClick() = 0;

    // 一次性事件（路肩接触 / 悬挂触底 / 碰撞 / 换挡 / UI）。seed 决定随机相位，
    // 同一个 seed 逐位相同（确定性要求，见 docs/audio.md §5）。
    virtual void PlayEvent(AudioEventKind kind, float strength01, std::uint32_t seed) = 0;

    // ERS 规则（"2025" / "2026"）：只换数据前缀，不改代码路径。
    virtual void SetSeason(const char* season) = 0;

    // 邻车（多普勒 / 距离衰减 / 空气吸收）。index 上限 kAudioMaxNeighbors。
    virtual void SetNeighbor(int index, const AudioNeighborInput& input) = 0;
};

}  // namespace apex
