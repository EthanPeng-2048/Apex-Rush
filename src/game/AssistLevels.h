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
#include <string>

import rush.engine.core;
import rush.engine.physics;

namespace apex {

// 默认档：四项一律 Sport。
//
// 转向辅助原来默认 Full（"可玩性取向"）。改成 Sport 的理由是可量化的，不是口味：
// 反打辅助的上限在 Full 是 0.85 个轮角行程、Sport 是 0.45（`DriverControlsParams::
// counterSteerMaxFull/Sport`）。Full 会把玩家自己该给的反打量直接补到 0.85 行程，
// 也就是**车尾滑了是辅助在救，不是玩家在救** —— 手感层要的"边缘上自己救回来"在
// Full 下测不到（docs/feel-metrics.md §5.5 的弯中给油读数就是在 Full 下取的）。
// Sport 仍然保留一个有限的反打/防 spin 兜底（不是 Off），所以键盘玩家不会因为这条
// 改成"开不出弯"。A/B 读数见 docs/feel-metrics.md §6 O-2 补正四。
inline AssistLevel DefaultAssistLevel(const char* key) {
    (void)key;
    return AssistLevel::Sport;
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
