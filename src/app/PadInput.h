#pragma once

#include <array>
#include <memory>

#include "core/PadState.h"

// このマシンにつないだゲームパッドを読む（窓モード / XR モード。web モードはブラウザが読む）。
// Windows は XInput（Xbox 互換のパッドだけ。PlayStation などは Steam 入力などで Xbox 互換に
// して使う）、Linux は evdev（/dev/input/event*。Xbox / PlayStation / Switch Pro）。ほかの OS と、
// 読めない環境では、いつも「つながっていない」。
// 1 つのスレッドから使う。値は生のまま（遊びは Scene::postPad が切る）。
class PadInput {
public:
    PadInput();
    ~PadInput();
    PadInput(const PadInput&) = delete;
    PadInput& operator=(const PadInput&) = delete;
    std::array<wizengine::pad::State, wizengine::pad::kPads> read();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};