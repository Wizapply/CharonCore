#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

namespace wizengine {
namespace pad {

// ゲームパッド（Xbox など）1 台の状態と、ボタン・軸の名前。ブラウザ（Gamepad API）と窓モード
// （app/PadInput）が同じ形で `pad` コマンドに載せ、Scene::postPad が受ける。
constexpr int kPads = 4;  // 見分ける台数（XInput と同じ）
// HMD の左右のコントローラも同じ形で運ぶ（パッドの後ろの 2 つ。onPad には混ぜない）。
constexpr int kHands = 2;
constexpr int kSlots = kPads + kHands;

// 並びは Gamepad API の標準マッピングのボタンの番号と同じ。PlayStation は a = ×、b = ○、x = □、
// y = △、back = Create / Share、start = Options。
enum Button {
    A, B, X, Y, Lb, Rb, LtButton, RtButton, Back, Start, Ls, Rs, Up, Down, Left, Right, Guide,
    kButtons
};
enum Axis { Lx, Ly, Rx, Ry, Lt, Rt, kAxes };

inline const std::array<const char*, kButtons>& buttonNames() {
    static const std::array<const char*, kButtons> t = {
        "a",  "b",  "x",  "y",  "lb",   "rb",   "lt",    "rt",   "back",
        "start", "ls", "rs", "up", "down", "left", "right", "guide"};
    return t;
}
// スティックは右と上が +（-1..1）、トリガーは 0..1。
inline const std::array<const char*, kAxes>& axisNames() {
    static const std::array<const char*, kAxes> t = {"lx", "ly", "rx", "ry", "lt", "rt"};
    return t;
}
template <std::size_t N>
int indexOf(const std::array<const char*, N>& names, const std::string& name) {
    for (std::size_t i = 0; i < N; ++i) {
        if (name == names[i]) return int(i);
    }
    return -1;
}

// イベントの名前 → 上のボタン・軸。ボタンの名前と重ならない（lt = 押した、ltvalue = 引いた量）。
// HMD の片手ぶんは、トリガーと握りを軸の値から押したことにする（tidy）。機種に無いボタンは押されないだけ。
struct InputName {
    const char* name;
    int index;  // Button / Axis
};
inline const std::array<InputName, 6>& padAxes() {
    static const std::array<InputName, 6> t = {{{"lx", Lx}, {"ly", Ly}, {"rx", Rx}, {"ry", Ry},
        {"ltvalue", Lt}, {"rtvalue", Rt}}};
    return t;
}
inline const std::array<InputName, 13>& handButtons() {
    static const std::array<InputName, 13> t = {{{"trigger", LtButton}, {"grab", RtButton},
        {"a", A}, {"b", B}, {"x", X}, {"y", Y}, {"stick", Ls}, {"menu", Start}, {"bumper", Lb},
        {"up", Up}, {"down", Down}, {"left", Left}, {"right", Right}}};
    return t;
}
inline const std::array<InputName, 3>& handAxes() {
    static const std::array<InputName, 3> t = {{{"stickx", Lx}, {"sticky", Ly}, {"triggervalue", Lt}}};
    return t;
}
template <std::size_t N>
int indexOf(const std::array<InputName, N>& names, const std::string& name) {
    for (const InputName& n : names) {
        if (name == n.name) return n.index;
    }
    return -1;
}

struct State {
    bool connected = false;
    std::uint32_t buttons = 0;             // 1 << Button
    std::array<double, kAxes> axis{};
};

// 生の値を整える: スティックは真ん中の遊びを切って外を 0..1 に伸ばし（円で見る = 斜めでも
// 同じ）、トリガーは「押した」を軸から決める（wasButtons = 前の状態。境目で繰り返さない）。
constexpr double kStickDeadzone = 0.15;
constexpr double kTriggerPress = 0.5;
constexpr double kTriggerRelease = 0.4;
inline void tidy(State& s, std::uint32_t wasButtons) {
    if (!s.connected) {
        s = State{};
        return;
    }
    for (double& v : s.axis) {
        if (!std::isfinite(v)) v = 0.0;
    }
    for (const int i : {int(Lx), int(Rx)}) {
        double& x = s.axis[std::size_t(i)];
        double& y = s.axis[std::size_t(i + 1)];
        const double r = std::hypot(x, y);
        const double k = r <= kStickDeadzone
                             ? 0.0
                             : std::min(1.0, (r - kStickDeadzone) / (1.0 - kStickDeadzone)) / r;
        x *= k;
        y *= k;
    }
    for (const auto& t : {std::pair<int, int>{Lt, LtButton}, std::pair<int, int>{Rt, RtButton}}) {
        double& v = s.axis[std::size_t(t.first)];
        v = std::min(1.0, std::max(0.0, v));
        const std::uint32_t bit = 1u << t.second;
        const double limit = (wasButtons & bit) ? kTriggerRelease : kTriggerPress;
        s.buttons = v > limit ? (s.buttons | bit) : (s.buttons & ~bit);
    }
    s.buttons &= (1u << kButtons) - 1u;
}

// 2 つの状態を 1 つに重ねる（ボタンはどちらか、軸は大きく倒した方）。
inline void merge(State& into, const State& s) {
    into.connected = into.connected || s.connected;
    into.buttons |= s.buttons;
    for (std::size_t i = 0; i < kAxes; ++i) {
        if (std::abs(s.axis[i]) > std::abs(into.axis[i])) into.axis[i] = s.axis[i];
    }
}

}  // namespace pad
}  // namespace wizengine