// 音效系统的无头判据（docs/audio.md）：DSP 核心不碰设备，所以能在 apex-tests
// 里逐采样比对。设备层（miniaudio）只在带窗口的游戏里跑。
//
// 输出契约（tools/audio_stats.py 只认这个）：
//   AUDIO <group>.<metric> <value>
//
// outJson 非空时另外落一份 {"metric": value} 的 JSON。

#include <cstdio>
#include <string>

#include <rush/rush.h>

import rush.engine.core;

#include "tests/tests.h"

namespace apex::tests {

int RunAudioSuite(const Config& config, const std::string& outJson) {
    (void)config;
    (void)outJson;
    std::printf("[audio] not implemented yet (docs/audio.md)\n");
    return 1;
}

}  // namespace apex::tests
