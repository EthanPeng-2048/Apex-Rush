#pragma once

#include <algorithm>
#include <cstdint>
#include <string>

import rush.engine.core;
import rush.engine.input;

namespace apex {

// Scripted test input: NullInputSource + InputSystem wired for headless
// tests. set() translates a semantic InputState (legacy field set) into the
// raw keys/axes the recognizers consume, so test code keeps its old shape
// while the game consumes pure InputBus events.
struct ScriptedInput {
    NullInputSource source;
    InputSystem system{source};

    // Discrete flags publish their Click events directly. The legacy tests
    // treat "press menuDown = true for N frames" as N cursor moves, but a
    // Click recognizer fires only once per key-down edge. Publishing the
    // edge event per frame reproduces the old scripted semantics exactly;
    // Hold actions below still run through the gesture recognizers.
    void press(const char* name) {
        InputEvent ev;
        ev.nameId = InternInputName(std::string(name) + ".click");
        ev.gesture = Gesture::Click;
        ev.value = 1.f;
        ev.tSec = system.Now();
        InputBus().Publish(ev);
    }

    void set(const InputState& s) {
        RawFrame f;
        f.axes[0] = s.throttle;   // 0..1 analog (keyboard gives 0/1)
        f.axes[1] = s.brake;
        f.axes[2] = s.steer;      // -1..1 analog
        f.keys[static_cast<size_t>(KeyCode::W)] = s.throttle > 0.5f;
        f.keys[static_cast<size_t>(KeyCode::S)] = s.brake > 0.5f;
        f.keys[static_cast<size_t>(KeyCode::Space)] = s.handbrake;
        f.keys[static_cast<size_t>(KeyCode::R)] = s.reverse;
        f.keys[static_cast<size_t>(KeyCode::LShift)] = s.overtake;
        f.keys[static_cast<size_t>(KeyCode::B)] = s.lookBack;
        // Typed text reaches the recognizers as device codepoints, same path a
        // real keyboard takes into the text channel (name entry).
        f.textCount = static_cast<std::uint8_t>(std::min<std::size_t>(s.textLen, 32u));
        for (std::uint8_t i = 0; i < f.textCount; ++i) {
            f.text[i] = static_cast<std::uint32_t>(static_cast<unsigned char>(s.text[i]));
        }
        f.keys[static_cast<size_t>(KeyCode::Backspace)] = s.textBackspace;
        source.scripted = f;

        // Edge-triggered actions: one event per set() call (old IsKeyPressed
        // semantics — a press held across frames keeps moving the cursor).
        if (s.drsToggle) press("drs");
        if (s.wingModeToggle) press("wing");
        if (s.cameraCycle) press("camera");
        if (s.pause) press("pause");
        if (s.restart) press("restart");
        if (s.menuUp) press("menu.up");
        if (s.menuDown) press("menu.down");
        if (s.menuLeft) press("menu.left");
        if (s.menuRight) press("menu.right");
        if (s.menuSelect) press("menu.select");
        if (s.menuBack) press("menu.back");
    }
};

}  // namespace apex
