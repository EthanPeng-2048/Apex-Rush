#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "audio/IAudio.h"

namespace apex {

// 离线抓取设备：不打开声卡、不碰真实时钟，按调用方给的帧数"拉"音频。
// apex-tests 的 `--audio-selftest` 用它跑逐采样判据（docs/audio.md §5）。
//
// 它是 IAudio 的第二个实现——证明设备层是可插拔的：换掉设备不改变 DSP，
// 换掉 DSP 也不改变设备。除了 IAudio 之外它还多几条**测量专用**接口
// （引擎引用、采样时钟、重置），这些不进 IAudio，因为真设备不该有。
class CaptureAudio final : public IAudio {
public:
    CaptureAudio();
    ~CaptureAudio() override;

    bool Init(const char* backendName) override;
    void Shutdown() override;
    void SetMasterVolume(float volume01) override;
    void SetBackend(const char* backendName) override;
    void Update(const AudioState& state) override;
    void PlayImpact(float strength01) override;
    void PlayUIClick() override;
    void PlayEvent(AudioEventKind kind, float strength01, std::uint32_t seed) override;
    void SetSeason(const char* season) override;
    void SetNeighbor(int index, const AudioNeighborInput& input) override;

    // --- 测量专用 --------------------------------------------------------------
    bool Ok() const;
    const std::string& Error() const;
    int SampleRate() const;
    int BlockFrames() const;
    // 已经渲染过的采样数（= 下一个采样在下游的索引）。事件延迟按它算。
    std::uint64_t SampleClock() const;
    // 渲染 frames 帧交织立体声（内部按块切，块边界取控制量与事件）。
    void RenderPcm(float* stereo, int frames);
    // 独奏/限幅 A-B 等测量开关直接转到 DSP 核心。
    AudioEngine& Engine();
    void ResetAll();  // DSP 状态 + 采样时钟归零（确定性测试用）

private:
    std::unique_ptr<AudioEngine> engine_;
    std::uint64_t clock_ = 0;
    std::uint32_t seed_ = 1u;
    std::string error_;
};

}  // namespace apex
