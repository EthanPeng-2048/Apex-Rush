#include "audio/CaptureAudio.h"

#include <cstring>
#include <string>

import rush.engine.core;
import rush.engine.audio;

#include "audio/AudioBridge.h"

namespace apex {

namespace {
constexpr int kSampleRate = 48000;
constexpr int kBlockFrames = 128;
constexpr std::uint32_t kStreamSeed = 0x5eed1234u;
}  // namespace

CaptureAudio::CaptureAudio() = default;
CaptureAudio::~CaptureAudio() { Shutdown(); }

bool CaptureAudio::Init(const char* backendName) {
    (void)backendName;  // 离线设备没有后端可选（保留形参以符合 IAudio）
    if (engine_) return true;

    AudioEngine::Config config;
    config.scalarCsv = DataPath(AudioTuningCsv());
    config.harmonicsCsv = DataPath(AudioHarmonicsCsv());
    config.eventsCsv = DataPath(AudioEventsCsv());
    config.levelCsv = DataPath(AudioLevelCsv());
    config.sampleRate = kSampleRate;
    config.blockFrames = kBlockFrames;
    config.seed = kStreamSeed;
    auto engine = AudioEngine::Create(config);
    if (!engine) {
        error_ = engine.error().message;
        return false;
    }
    engine_ = std::move(*engine);
    clock_ = 0;
    seed_ = 1u;
    return true;
}

void CaptureAudio::Shutdown() {
    engine_.reset();
    clock_ = 0;
}

void CaptureAudio::SetMasterVolume(float volume01) {
    if (engine_) engine_->SetMasterVolume(volume01);
}

void CaptureAudio::SetBackend(const char*) {}  // 离线设备没有后端

void CaptureAudio::Update(const AudioState& state) {
    if (engine_) engine_->SetInput(ToSourceInput(state));
}

void CaptureAudio::PlayEvent(AudioEventKind kind, float strength01, std::uint32_t seed) {
    if (!engine_) return;
    AudioEvent event;
    event.kind = kind;
    event.strength = strength01;
    event.seed = seed != 0 ? seed : seed_++;
    engine_->PushEvent(event);
}

void CaptureAudio::PlayImpact(float strength01) {
    PlayEvent(AudioEventKind::Collision, strength01, seed_++);
}

void CaptureAudio::PlayUIClick() { PlayEvent(AudioEventKind::UiClick, 0.6f, seed_++); }

void CaptureAudio::SetSeason(const char* season) {
    if (engine_) engine_->SetErsSeason(season);
}

void CaptureAudio::SetNeighbor(int index, const AudioNeighborInput& input) {
    if (engine_) engine_->SetNeighbor(index, input);
}

bool CaptureAudio::Ok() const { return engine_ != nullptr; }
const std::string& CaptureAudio::Error() const { return error_; }

int CaptureAudio::SampleRate() const { return kSampleRate; }
int CaptureAudio::BlockFrames() const { return kBlockFrames; }
std::uint64_t CaptureAudio::SampleClock() const { return clock_; }

void CaptureAudio::RenderPcm(float* stereo, int frames) {
    if (!engine_ || stereo == nullptr || frames <= 0) return;
    engine_->RenderInterleaved(stereo, frames);
    clock_ += static_cast<std::uint64_t>(frames);
}

AudioEngine& CaptureAudio::Engine() { return *engine_; }

void CaptureAudio::ResetAll() {
    if (!engine_) return;
    engine_->ResetState();
    clock_ = 0;
    seed_ = 1u;
}

}  // namespace apex
