#pragma once

#include "audio/IAudio.h"

namespace apex {

// 游戏状态 -> DSP 控制量的**唯一**映射点（docs/audio.md §2）。
// 两个设备实现都走这里，所以"同样一帧车辆状态听出两种声音"这种事不会发生。
inline AudioSourceInput ToSourceInput(const AudioState& state) {
    AudioSourceInput input;
    input.rpm = state.engineRpm;
    input.throttle = state.engineLoad;
    input.brake = state.brake;
    input.speed = state.speed;
    input.slipRatio = state.slipRatio;
    input.slipAngleDeg = state.slipAngleDeg;
    input.ersKw = state.ersKw;
    input.lateralG = state.lateralG;
    input.gear = state.gear;
    input.lockup = state.lockup;
    input.trackside = state.trackside;
    return input;
}

// 数据文件位置（相对数据根，见 rush.engine.core 的 DataPath）。
inline const char* AudioTuningCsv() { return "assets/audio/tuning.csv"; }
inline const char* AudioHarmonicsCsv() { return "assets/audio/engine_harmonics.csv"; }
inline const char* AudioEventsCsv() { return "assets/audio/events.csv"; }
inline const char* AudioLevelCsv() { return "assets/audio/engine_level.csv"; }

}  // namespace apex
