#pragma once

#include <algorithm>
#include <cmath>

#include <nlohmann/json.hpp>

#include "core/Log.h"
#include "physics/PhysicsTuning.h"
#include "scene/Scene.h"
#include "scene/SceneComponent.h"

// Routes the engine-tuning commands from the browser (reset, pause, timescale, solver,
// envelope, recovery, rate, substeps) into the shared PhysicsTuning state,
// which the physics loop in main.cpp applies at a step boundary.
//
// This used to be an if/else chain in main.cpp's input thread, after the
// scene components had their turn. As a component it goes through the same
// dispatchCommand() path as everything else, so main.cpp no longer parses
// any command itself. main still owns the PhysicsTuning (it drives the
// physics loop) and passes it in at construction.
//
// ここで変えた値は EditorState のシミュレート設定にも映す（mirror）。エディタ
// のシーン保存はそちらを書き出すので、映しておかないと「画面で見ている物理」
// と「保存される物理」が食い違う。setSim は mutex 持ちなので INPUT スレッド
// から呼んでよい。
//
// The ranges below are sanity clamps against a hand-crafted request, not
// tuning advice - the UI never sends values outside them.
class PhysicsControlComponent : public SceneComponent {
public:
    explicit PhysicsControlComponent(PhysicsTuning& tuning)
        : tuning_(tuning) {}

    bool onCommand(Scene& scene, std::size_t camIndex,
                   const nlohmann::json& msg) override {
        (void)camIndex;
        const std::string cmd = msg.value("cmd", "");
        auto mirror = [&scene](auto&& set) {
            wizengine::editor::SimSettings s = scene.editor().sim();
            set(s);
            scene.editor().setSim(s);
        };
        if (cmd == "reset") {
            tuning_.reset.store(true);
        } else if (cmd == "pause") {
            // paused（真偽）があればその状態に、無ければ切り替え（ブラウザの ⏸）。
            const auto it = msg.find("paused");
            if (it != msg.end() && it->is_boolean()) {
                tuning_.paused.store(it->get<bool>());
            } else {
                tuning_.paused.store(!tuning_.paused.load());
            }
            // 指定時刻まで回している途中の一時停止は、その頼みを取り消す。
            if (tuning_.paused.load()) tuning_.runUntil.store(-1.0);
        } else if (cmd == "step") {
            // 一時停止中に物理を count ステップだけ進める（シミュレート中でなければ何もしない）。
            const auto it = msg.find("count");
            int n = 1;
            if (it != msg.end() && it->is_number()) {
                const double v = it->get<double>();
                n = std::isfinite(v) ? int(std::min(100000.0, std::max(1.0, std::floor(v)))) : 1;
            }
            tuning_.runUntil.store(-1.0);
            tuning_.paused.store(true);
            tuning_.stepRequests.fetch_add(n);
        } else if (cmd == "runto") {
            // 今の走行の始めからの時刻 time (s) まで最速で回して一時停止する。エディタなら
            // シミュレートを始める（エディタの無い起動はそのまま）。
            const auto it = msg.find("time");
            if (it != msg.end() && it->is_number()) {
                const double t = it->get<double>();
                if (std::isfinite(t) && t >= 0.0 && t <= 1e7) {
                    tuning_.runUntil.store(t);
                    tuning_.paused.store(false);
                    if (scene.mode() == wizengine::editor::AppMode::Editor && scene.editorEnabled()) {
                        scene.editor().requestMode(wizengine::editor::AppMode::Simulate);
                    }
                    LOGI("physics", "run to t = %.3f s", t);
                }
            }
        } else if (cmd == "timescale") {
            // 時間の速さ。どのカメラのページからでも可（Pause と同じ = シーンの
            // 書き換えではない）。/input は誰でも叩けるので型を信じない。
            // 0.01〜64（1 より大きい = 実時間より速く）。{max: true} = 最速（turbo）。
            const auto mx = msg.find("max");
            if (mx != msg.end() && mx->is_boolean() && mx->get<bool>()) {
                tuning_.turbo.store(true);
                LOGI("physics", "time scale -> max (as fast as possible)");
            }
            const auto it = msg.find("scale");
            if (it != msg.end() && it->is_number()) {
                double v = it->get<double>();
                if (std::isfinite(v)) {
                    if (v < 0.01) v = 0.01;
                    if (v > 64.0) v = 64.0;
                    tuning_.timeScale.store(v);
                    tuning_.turbo.store(false);
                    LOGI("physics", "time scale -> %.3fx", v);
                }
            }
            // {step: -1 / 1} = いまの速さから 1 段遅く / 速く（1 倍まで。イベントの appControl）。
            const auto st = msg.find("step");
            if (st != msg.end() && st->is_number()) {
                static const double kScales[] = {1, 0.5, 0.25, 0.1, 0.05, 0.02, 0.01};
                const double cur = tuning_.timeScale.load();
                int idx = 0;  // 今の速さにいちばん近い段
                for (int i = 1; i < 7; ++i) {
                    if (std::fabs(kScales[i] - cur) < std::fabs(kScales[idx] - cur)) idx = i;
                }
                idx = std::clamp(idx + (st->get<double>() < 0.0 ? 1 : -1), 0, 6);
                tuning_.timeScale.store(kScales[idx]);
                tuning_.turbo.store(false);
                LOGI("physics", "time scale -> %.3fx", kScales[idx]);
            }
        } else if (cmd == "solver") {
            const int iters = msg.value("iterations", 0);
            if (iters > 0 && iters <= 2000) {
                mirror([iters](wizengine::editor::SimSettings& s) {
                    s.iterations = iters;
                });
                tuning_.pendingIterations.store(iters);  // 値を書いた後に合図
                LOGI("physics", "solver iterations -> %d", iters);
            }
        } else if (cmd == "envelope") {
            const double env = msg.value("m", 0.0);
            if (env > 0.0 && env <= 0.2) {
                mirror([env](wizengine::editor::SimSettings& s) {
                    s.envelope = env;
                });
                tuning_.pendingEnvelope.store(env);
                LOGI("physics", "collision envelope -> %.4f m", env);
            }
        } else if (cmd == "recovery") {
            const double rec = msg.value("v", 0.0);
            if (rec > 0.0 && rec <= 10.0) {
                mirror([rec](wizengine::editor::SimSettings& s) {
                    s.recovery = rec;
                });
                tuning_.pendingRecovery.store(rec);
                LOGI("physics", "contact recovery speed -> %.2f m/s", rec);
            }
        } else if (cmd == "rate") {
            const int hz = msg.value("hz", 0);
            if (hz >= 10 && hz <= 240) {
                tuning_.physicsHz.store(hz);
                mirror([hz](wizengine::editor::SimSettings& s) { s.hz = hz; });
                LOGI("physics", "rate -> %d Hz", hz);
            }
        } else if (cmd == "substeps") {
            const int n = msg.value("n", 0);
            if (n >= 1 && n <= 32) {  // clampSim と同じ範囲
                tuning_.substeps.store(n);
                mirror([n](wizengine::editor::SimSettings& s) {
                    s.substeps = n;
                });
                LOGI("physics", "substeps -> %d", n);
            }
        } else {
            return false;  // not ours - let the next component look at it
        }
        return true;
    }

private:
    PhysicsTuning& tuning_;
};
