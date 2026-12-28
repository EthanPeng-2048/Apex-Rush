#include "audio/MiniaudioAudio.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

import rush.engine.core;
import rush.engine.audio;

#include "audio/AudioBridge.h"

// One private copy of miniaudio, fully static: raylib links its own copy
// internally, so the public API must not leak external symbols here.
#define MA_API static
#define MA_IMPLEMENTATION
#include "miniaudio.h"

namespace apex {

namespace {

float Clamp01(float v) { return v < 0.f ? 0.f : (v > 1.f ? 1.f : v); }

// "auto" -> use miniaudio's default backend ordering (WASAPI first on
// Windows, so DirectSound is the fallback); explicit names force one.
bool ParseBackend(const char* name, ma_backend& out) {
    if (!name || !name[0] || std::strcmp(name, "auto") == 0) return false;
    if (std::strcmp(name, "wasapi") == 0) { out = ma_backend_wasapi; return true; }
    if (std::strcmp(name, "directsound") == 0 || std::strcmp(name, "dsound") == 0) {
        out = ma_backend_dsound;
        return true;
    }
    if (std::strcmp(name, "winmm") == 0) { out = ma_backend_winmm; return true; }
    if (std::strcmp(name, "coreaudio") == 0) { out = ma_backend_coreaudio; return true; }
    if (std::strcmp(name, "alsa") == 0) { out = ma_backend_alsa; return true; }
    if (std::strcmp(name, "pulseaudio") == 0 || std::strcmp(name, "pulse") == 0) {
        out = ma_backend_pulseaudio;
        return true;
    }
    if (std::strcmp(name, "webaudio") == 0) { out = ma_backend_webaudio; return true; }
    return false;
}

// 控制块长度：128 采样 = 2.67 ms @48 kHz。事件队列在块边界被取走，所以
// "事件 -> 出声"的延迟上限就是这个数（判据要求 < 20 ms）。
constexpr int kBlockFrames = 128;

}  // namespace

struct MiniaudioAudioImpl {
    ma_context context{};
    ma_device device{};
    bool hasContext = false;
    bool hasDevice = false;

    std::unique_ptr<AudioEngine> engine;
    std::atomic<float> master{0.8f};
    // 事件随机相位的种子：每次事件 +1，所以同一串事件的输出逐位可复现。
    std::atomic<std::uint32_t> eventSeed{1u};
    std::string backendName = "auto";
};

namespace {

// 设备回调：完全委托给引擎里的 DSP 核心。这一层不认识任何声源。
void AudioCallback(ma_device* device, void* output, const void*, ma_uint32 frameCount) {
    auto& im = *static_cast<MiniaudioAudioImpl*>(device->pUserData);
    float* dst = static_cast<float*>(output);
    if (im.engine) {
        im.engine->RenderInterleaved(dst, static_cast<int>(frameCount));
    } else {
        std::memset(dst, 0, sizeof(float) * 2U * frameCount);
    }
}

}  // namespace

MiniaudioAudio::MiniaudioAudio() : impl_(std::make_unique<MiniaudioAudioImpl>()) {}

MiniaudioAudio::~MiniaudioAudio() { Shutdown(); }

bool MiniaudioAudio::Init(const char* backendName) {
    if (impl_->hasDevice) return true;
    impl_->backendName = backendName ? backendName : "auto";

    ma_context_config ctxCfg = ma_context_config_init();
    ma_backend forced;
    if (ParseBackend(impl_->backendName.c_str(), forced)) {
        if (ma_context_init(&forced, 1, &ctxCfg, &impl_->context) != MA_SUCCESS) {
            // Forced backend unavailable (e.g. wasapi in a session without
            // audio): fall back to the default ordering.
            if (ma_context_init(nullptr, 0, &ctxCfg, &impl_->context) != MA_SUCCESS) return false;
        }
    } else if (ma_context_init(nullptr, 0, &ctxCfg, &impl_->context) != MA_SUCCESS) {
        return false;
    }
    impl_->hasContext = true;

    ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
    cfg.playback.format = ma_format_f32;
    cfg.playback.channels = 2;
    cfg.sampleRate = 48000;
    cfg.periodSizeInFrames = kBlockFrames * 2;
    cfg.performanceProfile = ma_performance_profile_low_latency;
    cfg.dataCallback = AudioCallback;
    cfg.pUserData = impl_.get();
    if (ma_device_init(&impl_->context, &cfg, &impl_->device) != MA_SUCCESS) {
        ma_context_uninit(&impl_->context);
        impl_->hasContext = false;
        return false;
    }
    impl_->hasDevice = true;

    // DSP 核心按设备的**实际**采样率建，否则 44.1 kHz 的机器上整体音高会差 8.8%。
    AudioEngine::Config engineConfig;
    engineConfig.scalarCsv = DataPath(AudioTuningCsv());
    engineConfig.harmonicsCsv = DataPath(AudioHarmonicsCsv());
    engineConfig.eventsCsv = DataPath(AudioEventsCsv());
    engineConfig.levelCsv = DataPath(AudioLevelCsv());
    engineConfig.sampleRate = static_cast<int>(impl_->device.sampleRate);
    engineConfig.blockFrames = kBlockFrames;
    auto engine = AudioEngine::Create(engineConfig);
    if (!engine) {
        std::fprintf(stderr, "[audio] %s\n", engine.error().message.c_str());
        Shutdown();
        return false;
    }
    impl_->engine = std::move(*engine);
    impl_->engine->SetMasterVolume(impl_->master.load(std::memory_order_relaxed));
    ma_device_start(&impl_->device);
    return true;
}

void MiniaudioAudio::Shutdown() {
    if (impl_->hasDevice) {
        ma_device_uninit(&impl_->device);
        impl_->hasDevice = false;
    }
    if (impl_->hasContext) {
        ma_context_uninit(&impl_->context);
        impl_->hasContext = false;
    }
    impl_->engine.reset();
}

void MiniaudioAudio::SetMasterVolume(float volume01) {
    const float volume = Clamp01(volume01);
    impl_->master.store(volume, std::memory_order_relaxed);
    if (impl_->engine) impl_->engine->SetMasterVolume(volume);
}

void MiniaudioAudio::SetBackend(const char* backendName) {
    const std::string name = backendName ? backendName : "auto";
    if (name == impl_->backendName) return;
    Shutdown();
    Init(name.c_str());
}

void MiniaudioAudio::Update(const AudioState& state) {
    if (impl_->engine) impl_->engine->SetInput(ToSourceInput(state));
}

void MiniaudioAudio::PlayImpact(float strength01) {
    PlayEvent(AudioEventKind::Collision, strength01, ++impl_->eventSeed);
}

void MiniaudioAudio::PlayUIClick() {
    PlayEvent(AudioEventKind::UiClick, 0.6f, ++impl_->eventSeed);
}

void MiniaudioAudio::PlayEvent(AudioEventKind kind, float strength01, std::uint32_t seed) {
    if (!impl_->engine) return;
    AudioEvent event;
    event.kind = kind;
    event.strength = Clamp01(strength01);
    // seed = 0 会被 DSP 当成"用内部默认种子"，这里保证它永远非零。
    event.seed = seed != 0 ? seed : ++impl_->eventSeed;
    impl_->engine->PushEvent(event);
}

void MiniaudioAudio::SetSeason(const char* season) {
    if (impl_->engine) impl_->engine->SetErsSeason(season);
}

void MiniaudioAudio::SetNeighbor(int index, const AudioNeighborInput& input) {
    if (impl_->engine) impl_->engine->SetNeighbor(index, input);
}

}  // namespace apex
