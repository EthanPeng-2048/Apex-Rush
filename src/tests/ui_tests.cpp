// UI suites: menu navigation, raw-key menu path, input recognizers, the engine
// control layer self-test.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <rush/rush.h>

import rush.engine.core;

#include "audio/MiniaudioAudio.h"
#include "game/Game.h"
#include "game/ScriptedInput.h"
#include "game/net/Rc1Cars.h"
#include "game/rules/RuleGates.h"
#include "net/net_selftest.h"
#include "net/rc1/rc1_selftest.h"
import rush.engine.physics;
import rush.engine.render;
import rush.engine.input;
import rush.engine.ui;
import rush.engine.track;
import rush.engine.lapsim;

#include "tests/tests.h"

namespace apex::tests {
// Menu/settings flow on the headless backend: boots into the menu (no
// autostart), opens settings, comes back, starts a race — plus a render
// smoke pass over the menu screens. Test mode is active (Config::SetTestMode),
// so no config.rushconf is read or written: the settings/race-setup Save
// calls inside Game become no-ops and can never leak overrides into the
// user's file. Values not pinned here fall back to code defaults.
int RunMenuTest() {
    NullBackend backend;
    ScriptedInput testInput;
    if (!backend.Init(1280, 720, "menu-test")) {
        std::printf("[FAIL] menu-test backend init\n");
        return 1;
    }

    Config config;
    config.Load(DataPath("config.rushconf"));
    Game game(backend, testInput.system, config);
    if (!game.Init()) {
        std::printf("[FAIL] menu-test game init\n");
        return 1;
    }

    int failures = 0;
    auto checkPhase = [&failures](bool ok, const char* what, RacePhase got, RacePhase want) {
        std::printf("[%s] %s (got %d, want %d)\n", ok ? "PASS" : "FAIL", what,
                    static_cast<int>(got), static_cast<int>(want));
        if (!ok) ++failures;
    };
    auto frame = [&](InputState in) {
        testInput.set(in);
        backend.BeginFrame();
        game.Update();
        game.RenderHUD();
        backend.EndFrame();
    };

    checkPhase(game.Phase() == RacePhase::Menu, "menu: boots into menu", game.Phase(),
               RacePhase::Menu);

    if (game.HasScene() || !game.Racers().empty() || game.GetTrack().TotalLength() != 0.f) {
        std::printf("[FAIL] menu: loaded a world before START\n");
        ++failures;
    }
    {
        TexturePyramid scratch;
        const std::uint8_t pixels[4 * 2 * 4] = {64, 128, 192, 240};
        const auto t = scratch.Prepare({4, 2, pixels, nullptr, pixels});
        if (t.mipLevels != 3 || t.normalGL || t.pixels[32] != 16 || t.arm[40] != 8 ||
            t.arm[43] != 30) {
            std::printf("[FAIL] texture: invalid 4x2 -> 2x1 -> 1x1 pyramid\n");
            ++failures;
        }
    }
    auto mouse = [&](float x, float y, bool left, bool right, float wheel = 0.f) {
        auto& raw = testInput.source.scripted;
        raw.mouseX = x;
        raw.mouseY = y;
        raw.mouseButtons[0] = left;
        raw.mouseButtons[1] = right;
        raw.mouseWheel = wheel;
        backend.BeginFrame();
        game.Update();
        game.RenderHUD();
        backend.EndFrame();
    };
    mouse(640, 350, true, false);
    checkPhase(game.Phase() == RacePhase::RaceSetup, "mouse: click start", game.Phase(),
               RacePhase::RaceSetup);
    mouse(780, 290, true, false);
    if (config.GetInt("race", "laps", 3) != 3) {
        std::printf("[FAIL] mouse: held click repeated on next screen\n");
        ++failures;
    }
    mouse(780, 290, false, false, 1);
    if (config.GetInt("race", "laps", 3) != 4) {
        std::printf("[FAIL] mouse: wheel did not change laps\n");
        ++failures;
    }
    mouse(780, 290, false, true);
    checkPhase(game.Phase() == RacePhase::Menu, "mouse: right click back", game.Phase(),
               RacePhase::Menu);
    mouse(640, 405, true, false);
    checkPhase(game.Phase() == RacePhase::Settings, "mouse: click settings", game.Phase(),
               RacePhase::Settings);
    mouse(640, 405, false, true);
    mouse(0, 0, false, false);

    InputState press;
    press.menuDown = true;  // cursor -> SETTINGS
    frame(press);
    press = InputState{};
    press.menuSelect = true;
    frame(press);
    checkPhase(game.Phase() == RacePhase::Settings, "menu: settings opens", game.Phase(),
               RacePhase::Settings);

    press = InputState{};
    press.menuDown = true;
    // Walk the whole list to the BACK row. Selecting anywhere else would
    // change a value and Save() it into the real config.rushconf — the row count
    // must stay in sync with Game::kSettingsRowCount.
    for (int i = 0; i < Game::kSettingsRowCount - 1 && game.Phase() == RacePhase::Settings; ++i) {
        frame(press);
    }
    press = InputState{};
    press.menuSelect = true;  // BACK row
    frame(press);
    checkPhase(game.Phase() == RacePhase::Menu, "menu: settings returns", game.Phase(),
               RacePhase::Menu);

    press = InputState{};
    press.menuSelect = true;  // START RACE -> pre-race setup
    frame(press);
    checkPhase(game.Phase() == RacePhase::RaceSetup, "menu: start race opens race setup",
               game.Phase(), RacePhase::RaceSetup);

    press = InputState{};
    press.menuDown = true;
    for (int i = 0; i < 4; ++i) frame(press);  // cursor -> START RACE row
    press = InputState{};
    press.menuSelect = true;
    frame(press);
    checkPhase(game.Phase() == RacePhase::Countdown, "setup: start -> countdown", game.Phase(),
               RacePhase::Countdown);

    // ESC from a race phase must return to the menu without quitting — the
    // same keypress must not also act as "back" in the menu (regression:
    // "ESC exits the app instead of going back to the menu").
    InputState esc;
    esc.pause = true;
    esc.menuBack = true;
    frame(esc);
    checkPhase(game.Phase() == RacePhase::Menu, "esc: race back to menu", game.Phase(),
               RacePhase::Menu);
    if (game.WantsQuit()) {
        std::printf("[FAIL] esc: race-to-menu must not quit\n");
        ++failures;
    }

    // ESC is inert in the menu; only the QUIT item may exit.
    frame(esc);
    checkPhase(game.Phase() == RacePhase::Menu, "esc: menu stays put", game.Phase(),
               RacePhase::Menu);
    if (game.WantsQuit()) {
        std::printf("[FAIL] esc: menu must not quit on back\n");
        ++failures;
    }

    return failures;
}

// Walk the menu through the REAL recognizer path (NullInputSource feeds raw
// key states, InputSystem::PumpOnce runs the gesture machines, Game::Consume
// folds events). This is what a real keyboard does — unlike RunMenuTest which
// injects Click events directly. Verifies direction mapping isn't broken by
// the recognizer/context layer.
int RunMenuRealKeysTest() {
    NullBackend backend;
    ScriptedInput testInput;
    if (!backend.Init(1280, 720, "menu-realkeys")) {
        std::printf("[FAIL] menu-realkeys backend init\n");
        return 1;
    }
    Config config;
    config.Load(DataPath("config.rushconf"));
    Game game(backend, testInput.system, config);
    if (!game.Init()) {
        std::printf("[FAIL] menu-realkeys game init\n");
        return 1;
    }
    int failures = 0;
    auto checkPhase = [&failures](bool ok, const char* what, RacePhase got, RacePhase want) {
        std::printf("[%s] realkey: %s (got %d, want %d)\n", ok ? "PASS" : "FAIL", what,
                    static_cast<int>(got), static_cast<int>(want));
        if (!ok) ++failures;
    };
    // Tap a raw key: down for one frame, up next — a real quick keypress.
    auto tap = [&](KeyCode k) {
        testInput.source.scripted = RawFrame{};
        testInput.source.scripted.keys[static_cast<size_t>(k)] = true;
        backend.BeginFrame();
        game.Update();
        backend.EndFrame();
        testInput.source.scripted = RawFrame{};
        backend.BeginFrame();
        game.Update();
        backend.EndFrame();
    };

    // Boot into menu.
    checkPhase(game.Phase() == RacePhase::Menu, "boot into menu", game.Phase(), RacePhase::Menu);

    // cursor0=START RACE. Enter → RaceSetup.
    tap(KeyCode::Enter);
    checkPhase(game.Phase() == RacePhase::RaceSetup, "Enter at START → RaceSetup",
               game.Phase(), RacePhase::RaceSetup);
    tap(KeyCode::Escape);  // back to menu
    checkPhase(game.Phase() == RacePhase::Menu, "Escape back to menu", game.Phase(),
               RacePhase::Menu);

    // Down once → cursor1=SETTINGS. Enter → Settings.
    tap(KeyCode::Down);
    tap(KeyCode::Enter);
    checkPhase(game.Phase() == RacePhase::Settings, "Down then Enter → Settings",
               game.Phase(), RacePhase::Settings);
    tap(KeyCode::Escape);
    checkPhase(game.Phase() == RacePhase::Menu, "Escape from settings", game.Phase(),
               RacePhase::Menu);

    // Up from menu cursor0 wraps to cursor2=QUIT. Up once from START → QUIT.
    tap(KeyCode::Up);
    tap(KeyCode::Enter);
    checkPhase(game.Phase() == RacePhase::Menu, "Up then Enter → QUIT (phase stays menu)",
               game.Phase(), RacePhase::Menu);
    if (!game.WantsQuit()) {
        std::printf("[FAIL] realkey: Up+Enter at QUIT should want quit\n");
        ++failures;
    }

    backend.Shutdown();
    return failures;
}

// InputSystem gesture recognizer unit tests: exercises Hold begin/level/end,
// PressRelease down/up, Click, DoubleClick, LongPress, multi-key OR, and the
// menu/race context gate — all through the pure InputBus (no callbacks).
int RunInputTest() {
    NullInputSource source;
    InputSystem input(source);
    InputRegistry& reg = input.Registry();
    int failures = 0;
    auto check = [&failures](bool ok, const char* what, float got, float want) {
        std::printf("[%s] input: %s (got %.2f, target %.2f)\n", ok ? "PASS" : "FAIL", what, got, want);
        if (!ok) ++failures;
    };
    auto key = [](KeyCode k) {
        DeviceKey d;
        d.kind = DeviceKind::Keyboard;
        d.code = static_cast<uint16_t>(k);
        return d;
    };
    std::vector<InputEvent> events;
    auto drain = [&]() {
        events.clear();
        InputBus().Drain(events);
    };
    auto names = [&]() {
        std::vector<std::string> out;
        for (const InputEvent& e : events) out.push_back(std::string(InputNameOf(e.nameId)));
        return out;
    };
    auto has = [&](const char* n) {
        for (const InputEvent& e : events)
            if (InputNameOf(e.nameId) == n) return true;
        return false;
    };

    // --- Hold: throttle (W + Up OR) ------------------------------------------
    reg.Register({.name = "throttle", .gesture = Gesture::Hold,
                  .keys = {{.key = key(KeyCode::W)}, {.key = key(KeyCode::Up)}},
                  .context = "race"});
    reg.Register({.name = "handbrake", .gesture = Gesture::Hold,
                  .keys = {{.key = key(KeyCode::Space)}}, .context = "race"});
    reg.Register({.name = "restart", .gesture = Gesture::PressRelease,
                  .keys = {{.key = key(KeyCode::Enter)}}});
    reg.Register({.name = "drs", .gesture = Gesture::Click,
                  .keys = {{.key = key(KeyCode::F)}}, .context = "race"});
    reg.Register({.name = "select", .gesture = Gesture::DoubleClick,
                  .keys = {{.key = key(KeyCode::G)}}});
    reg.Register({.name = "hold", .gesture = Gesture::LongPress,
                  .keys = {{.key = key(KeyCode::H)}}});

    input.SetActiveContext("race");

    // Hold begin + level on first down.
    source.scripted = RawFrame{};
    source.scripted.keys[static_cast<size_t>(KeyCode::W)] = true;
    input.PumpOnce();
    drain();
    check(has("throttle.begin"), "hold: begin fires", has("throttle.begin") ? 1.f : 0.f, 1.f);
    check(has("throttle.level"), "hold: level fires on down", has("throttle.level") ? 1.f : 0.f, 1.f);
    check(input.ActionValue("throttle") > 0.9f, "hold: action value while held",
          input.ActionValue("throttle"), 1.f);

    // Up key also holds (multi-key OR).
    source.scripted = RawFrame{};
    source.scripted.keys[static_cast<size_t>(KeyCode::Up)] = true;
    input.PumpOnce();
    drain();
    check(input.ActionValue("throttle") > 0.9f, "hold: OR key holds", input.ActionValue("throttle"), 1.f);

    // Release ends the hold.
    source.scripted = RawFrame{};
    input.PumpOnce();
    drain();
    check(has("throttle.end"), "hold: end fires on release", has("throttle.end") ? 1.f : 0.f, 1.f);
    check(input.ActionValue("throttle") < 0.1f, "hold: value clears on release",
          input.ActionValue("throttle"), 0.f);

    // --- PressRelease: down/up two events ------------------------------------
    source.scripted = RawFrame{};
    source.scripted.keys[static_cast<size_t>(KeyCode::Enter)] = true;
    input.PumpOnce();
    drain();
    check(has("restart.down"), "pressrelease: down fires", has("restart.down") ? 1.f : 0.f, 1.f);
    check(!has("restart.up"), "pressrelease: no up while held", has("restart.up") ? 0.f : 1.f, 1.f);
    source.scripted = RawFrame{};
    input.PumpOnce();
    drain();
    check(has("restart.up"), "pressrelease: up fires on release", has("restart.up") ? 1.f : 0.f, 1.f);

    // --- Click on press edge + context gate ----------------------------------
    source.scripted = RawFrame{};
    source.scripted.keys[static_cast<size_t>(KeyCode::F)] = true;
    input.PumpOnce();
    drain();
    check(has("drs.click"), "click: fires on press edge", has("drs.click") ? 1.f : 0.f, 1.f);
    // Same key, repeated press, emits again.
    source.scripted = RawFrame{};
    input.PumpOnce();
    drain();
    source.scripted.keys[static_cast<size_t>(KeyCode::F)] = true;
    input.PumpOnce();
    drain();
    check(has("drs.click"), "click: re-press fires again", has("drs.click") ? 1.f : 0.f, 1.f);

    // Context gate: switch to menu, F (race-gated) must not fire.
    input.SetActiveContext("menu");
    source.scripted = RawFrame{};
    source.scripted.keys[static_cast<size_t>(KeyCode::F)] = true;
    input.PumpOnce();
    drain();
    check(!has("drs.click"), "context: race-gated click frozen in menu",
          has("drs.click") ? 0.f : 1.f, 1.f);

    // --- DoubleClick: two presses inside the window --------------------------
    input.SetActiveContext("race");
    // Press 1: a click, sets lastRelease.
    source.scripted = RawFrame{};
    source.scripted.keys[static_cast<size_t>(KeyCode::G)] = true;
    input.PumpOnce();
    drain();
    source.scripted = RawFrame{};
    input.PumpOnce();
    drain();
    // Press 2 within the window: dblclick, no extra click.
    source.scripted.keys[static_cast<size_t>(KeyCode::G)] = true;
    input.PumpOnce();
    drain();
    check(has("select.dblclick"), "dblclick: second press in window fires",
          has("select.dblclick") ? 1.f : 0.f, 1.f);
    check(!has("select.click"), "dblclick: second press suppresses extra click",
          has("select.click") ? 0.f : 1.f, 1.f);
    source.scripted = RawFrame{};
    input.PumpOnce();
    drain();

    // --- LongPress: held past threshold fires once ---------------------------
    input.SetActiveContext("race");
    source.scripted = RawFrame{};
    source.scripted.keys[static_cast<size_t>(KeyCode::H)] = true;
    input.PumpOnce();  // pressStart
    drain();
    // Advance the clock beyond longPressMs (500ms) and hold.
    std::this_thread::sleep_for(std::chrono::milliseconds(550));
    source.scripted.keys[static_cast<size_t>(KeyCode::H)] = true;
    input.PumpOnce();
    drain();
    check(has("hold.longpress"), "longpress: fires past threshold",
          has("hold.longpress") ? 1.f : 0.f, 1.f);
    source.scripted = RawFrame{};
    input.PumpOnce();
    drain();

    // --- Axis binding (analog) ----------------------------------------------
    reg.Register({.name = "steer", .gesture = Gesture::Hold,
                  .keys = {{.axisIndex = 2, .axisScale = 1.f}}, .context = "race"});
    source.scripted = RawFrame{};
    source.scripted.axes[2] = 0.35f;
    input.PumpOnce();
    drain();
    check(std::fabs(input.ActionValue("steer") - 0.35f) < 1e-3f,
          "axis: analog value flows to action", input.ActionValue("steer"), 0.35f);
    source.scripted = RawFrame{};
    input.PumpOnce();
    drain();
    check(input.ActionValue("steer") < 1e-3f, "axis: clears on release",
          input.ActionValue("steer"), 0.f);

    // --- Config rebind (ApplyOverrides) -------------------------------------
    Config cfg;
    cfg.SetString("input", "throttle.keys", "lshift,space");
    auto ov = reg.ApplyOverrides(cfg, "input");
    check(ov.has_value(), "overrides: valid rebind ok", ov.has_value() ? 1.f : 0.f, 1.f);
    source.scripted = RawFrame{};
    source.scripted.keys[static_cast<size_t>(KeyCode::LShift)] = true;
    input.PumpOnce();
    drain();
    check(input.ActionValue("throttle") > 0.9f, "overrides: rebound key drives action",
          input.ActionValue("throttle"), 1.f);
    source.scripted = RawFrame{};
    input.PumpOnce();
    drain();
    cfg.SetString("input", "throttle.keys", "???");
    ov = reg.ApplyOverrides(cfg, "input");
    check(!ov.has_value(), "overrides: unrecognized key returns Err", ov.has_value() ? 0.f : 1.f, 1.f);

    // --- Prefix-collision regression (menu.back vs menu.down) ----------------
    // "menu.back.click" must fold only into menuBack, never menuDown — the
    // shared "menu." head used to let the suffix-only matcher hit menu.down.
    reg.Register({.name = "menu.down", .gesture = Gesture::Click,
                  .keys = {{.key = key(KeyCode::Down)}}, .context = "menu"});
    reg.Register({.name = "menu.back", .gesture = Gesture::Click,
                  .keys = {{.key = key(KeyCode::Escape)}}, .context = "menu"});
    InputEvent backEv;
    backEv.nameId = InternInputName("menu.back.click");
    backEv.gesture = Gesture::Click;
    backEv.value = 1.f;
    backEv.tSec = input.Now();
    InputBus().Publish(backEv);
    InputState folded;
    input.Consume(folded);
    check(folded.menuBack, "prefix: menu.back folds into menuBack",
          folded.menuBack ? 1.f : 0.f, 1.f);
    check(!folded.menuDown, "prefix: menu.back does NOT leak into menuDown",
          folded.menuDown ? 0.f : 1.f, 1.f);

    return failures;
}

// `apex-rush --ui-selftest`: windowless verification of the engine control
// layer (rush.engine.ui). Covers focus movement over static rows, activation,
// value/digit editing, text entry, Back, and drawing through the null backend.
// This is the gate for "controls live in the engine" — the game only builds
// screens and reacts to UiAction, so the resolution rules are testable here.
int RunUiSelfTest() {
    int failures = 0;
    auto check = [&](bool ok, const char* what) {
        std::printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
        if (!ok) ++failures;
    };

    UiController ui;
    UiScreen screen;
    screen.title = "SELFTEST";
    screen.widgets = {
        {.kind = UiKind::Header, .label = "HEADER"},
        {.kind = UiKind::Button, .id = "start", .label = "START"},
        {.kind = UiKind::Value, .id = "laps", .label = "LAPS", .value = "3"},
        {.kind = UiKind::Digits, .id = "code", .label = "CODE", .value = "0042", .digits = 4},
    };

    UiController::ResetFocus(screen);
    check(screen.cursor == 1, "focus skips non-focusable rows");

    InputState down;
    down.menuDown = true;
    ui.Update(screen, down);
    check(screen.cursor == 2, "down moves to the value row");

    InputState left;
    left.menuLeft = true;
    UiAction action = ui.Update(screen, left);
    check(action.kind == UiActionKind::AdjustLeft && action.id == "laps" && action.delta == -1,
          "value row reports AdjustLeft with its id");

    InputState ontoDigits;
    ontoDigits.menuDown = true;
    ui.Update(screen, ontoDigits);
    check(screen.cursor == 3, "down moves onto the digit wheel");

    InputState pickDigit;
    pickDigit.menuRight = true;
    ui.Update(screen, pickDigit);
    InputState bumpDigit;
    bumpDigit.menuUp = true;
    action = ui.Update(screen, bumpDigit);
    check(screen.widgets[3].subCursor == 1 && screen.widgets[3].value == "0142" &&
              action.kind == UiActionKind::AdjustRight && action.delta == 1,
          "digit wheel: right picks a digit, up changes it");

    InputState select;
    select.menuSelect = true;
    action = ui.Update(screen, select);
    check(action.kind == UiActionKind::Activate && action.id == "code", "enter activates the row");

    // Focus wrapping: menus cycle (the old hand-written screens did), and a
    // screen that wants hard ends clears the flag. Buttons only — Up/Down on a
    // digit wheel is a value edit, not a focus move.
    UiScreen wrapScreen;
    wrapScreen.widgets = {
        {.kind = UiKind::Button, .id = "a", .label = "A"},
        {.kind = UiKind::Button, .id = "b", .label = "B"},
        {.kind = UiKind::Button, .id = "c", .label = "C"},
    };
    wrapScreen.cursor = 2;
    InputState upWrap;
    upWrap.menuUp = true;
    ui.Update(wrapScreen, upWrap);
    check(wrapScreen.cursor == 1, "wrap screen: up steps to the previous row");

    wrapScreen.cursor = 0;
    InputState upToEnd;
    upToEnd.menuUp = true;
    ui.Update(wrapScreen, upToEnd);
    check(wrapScreen.cursor == 2, "wrap screen: up from the first row lands on the last row");

    UiScreen clamped = wrapScreen;
    clamped.wrapFocus = false;
    clamped.cursor = 2;
    InputState downClamp;
    downClamp.menuDown = true;
    ui.Update(clamped, downClamp);
    check(clamped.cursor == 2, "non-wrapping screen keeps focus at the last row");

    // Text field: typing, backspace, Enter, Escape.
    UiScreen nameScreen;
    nameScreen.title = "NAME";
    nameScreen.widgets = {{.kind = UiKind::TextField, .id = "name", .label = "NAME", .digits = 8}};
    UiController::ResetFocus(nameScreen);

    InputState typing;
    std::strcpy(typing.text, "Pilot");
    typing.textLen = 5;
    action = ui.Update(nameScreen, typing);
    check(action.kind == UiActionKind::TextChanged && nameScreen.widgets[0].value == "Pilot",
          "text field appends typed text");

    InputState backspace;
    backspace.textBackspace = true;
    ui.Update(nameScreen, backspace);
    check(nameScreen.widgets[0].value == "Pilo", "backspace deletes the last byte");

    InputState tooLong;
    std::strcpy(tooLong.text, "ABCDEFGH");
    tooLong.textLen = 8;
    ui.Update(nameScreen, tooLong);
    check(nameScreen.widgets[0].value.size() == 8, "text field honours its byte cap");

    InputState enter;
    enter.menuSelect = true;
    action = ui.Update(nameScreen, enter);
    check(action.kind == UiActionKind::Activate && action.id == "name",
          "enter activates the text field");

    InputState escape;
    escape.menuBack = true;
    action = ui.Update(nameScreen, escape);
    check(action.kind == UiActionKind::Back, "escape reports Back");

    // Drawing must not crash without a window. 渲染后端起不来是**失败**，不是跳过：
    // 这条原来写成 `if (Init) { Draw...; check(true, ...) }` —— Init 一失败就一条断言
    // 都不执行、自检照样"通过"，正是 never-again AP-06 那类"门禁看不见"。
    NullBackend renderer;
    const bool rendererUp = renderer.Init(1280, 720, "ui-selftest");
    check(rendererUp, "null backend comes up");
    if (rendererUp) {
        ui.Draw(screen, renderer);
        ui.Draw(nameScreen, renderer);
        check(true, "draw runs on the null backend");
    }

    std::printf("ui-selftest: %s (%d failures)\n", failures == 0 ? "OK" : "FAILED", failures);
    return failures == 0 ? 0 : 1;
}

}  // namespace apex::tests
