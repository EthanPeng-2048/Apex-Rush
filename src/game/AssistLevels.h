// 辅助档（off / sport / full）的**唯一**解析与默认值。
//
// 为什么单独一个头：这套语义原来有三份 —— Game.cpp 的解析器、Game.h 里
// `RaceConfig` 的默认成员初值、以及测试脚手架自己写的一份（只认 off/sport/full，
// 其余落 Sport）。三份的差别是真实的：`config.rushconf` 写 `abs=full` 时，
// 游戏跑 Full、测试跑 Sport，而门禁验的是测试那份 —— 典型的 AP-01 双源
// （docs/never-again.md）。
//
// 现在游戏与测试 include 同一个实现，改默认档只有一处。
#pragma once

#include <cctype>
#include <cstring>
#include <string>

import rush.engine.core;
import rush.engine.physics;

namespace apex {

// 默认档：转向全助、其余 Sport（可玩性取向，见 Game.cpp 的注释）。
inline AssistLevel DefaultAssistLevel(const char* key) {
    return std::strcmp(key, "steer") == 0 ? AssistLevel::Full : AssistLevel::Sport;
}

// "off"/"sport"/"full"；兼容老的 "true"/"false" 与 "0/1/2"。
inline AssistLevel ParseAssistLevel(const Config& config, const char* key,
                                    AssistLevel fallback) {
    std::string v = config.GetString("assists", key, "");
    for (char& c : v) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (v == "full" || v == "2") return AssistLevel::Full;
    if (v == "sport" || v == "true" || v == "1") return AssistLevel::Sport;
    if (v == "off" || v == "false" || v == "0") return AssistLevel::Off;
    return fallback;
}

inline const char* AssistLevelName(AssistLevel level) {
    switch (level) {
        case AssistLevel::Full:
            return "FULL";
        case AssistLevel::Sport:
            return "SPORT";
        default:
            return "OFF";
    }
}

}  // namespace apex
