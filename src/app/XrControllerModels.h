#pragma once
// OpenXR のコントローラの見た目を、HMD のループで手の姿勢に置いて描く係。本体の main（xr モード）と
// XR ビューア（EngineApp）が共用する。
//
// 見た目は 2 通り（手ごとに選ぶ）:
//   * ランタイムがくれる本物の glTF（Session::controllerModels。XR_EXT_interaction_render_model /
//     XR_FB_render_model / XR_MSFT_controller_model）。ルートの姿勢とボタンのノードの姿勢も
//     ランタイムの値。Steam Frame で姿勢の取れない部品は実際の操作で動かす。
//   * それが無い手（拡張なし・読めない GLB・モデルの姿勢なし）は、同梱の汎用のコントローラ
//     （assets/models/xr/generic_controller.glb = samples/xr_controller/gen_controller.py。座標が
//     OpenXR の握りの姿勢そのもの）を握りの姿勢に置き、トリガー・握りボタン・スティックを
//     このエンジンが読んでいる入力で動かす。握りを見失った間だけ照準の姿勢で代用する。
//     汎用のモデルも読めなければ線の印のまま。
//
// 流れ（描画のループ、目を描く前）: update → shown(h) を xr::HandInput::modelShown へ（Scene は
// ふだんの灰色の柄を描かない。掴める物が近い = 水色・掴んでいる = 黄の柄は描く = モデルの材質を
// 書き換えずに知らせる）。モデルはシーンのレイヤ（主のシーン）に入る = HMD の目にもミラーの窓にも
// 映る。
#include "openxr/OpenXrSession.h"
#include "xr/XrRig.h"

#include <chrono>
#include <cstddef>
#include <set>
#include <string>

namespace wizengine {

class Renderer;

class XrControllerModels {
public:
    // models = Session::controllerModels、hands = Session::hands（汎用のモデルの置き場所と
    // トリガー・握りボタン）、input = Session::controllers（スティック）。stagePos / stageRot =
    // 空間のワールドでの置き場所（CameraObject::xrStage）。
    void update(Renderer& r, const openxr::ControllerModel models[2],
                const openxr::HandPose hands[2], const openxr::ControllerInput& input,
                const xr::Vec3& stagePos, const vehicle::Quat& stageRot);
    // そのフレームにモデルを描いた（= 灰色の線の柄は要らない）。
    bool shown(int hand) const {
        if (hand < 0 || hand >= 2) return false;
        const Display d = slots_[hand].display;
        return d != Display::Initial && d != Display::Hidden;
    }

private:
    static constexpr std::size_t kNone = static_cast<std::size_t>(-1);
    enum class Display { Initial, Hidden, Runtime, Grip, Aim };
    struct Slot {
        std::string key;                      // ランタイムの GLB の鍵（空 = 無い）
        std::size_t instance = kNone;         // ランタイムのモデルの実体
        std::size_t genericInstance = kNone;  // 汎用のモデルの実体
        Display display = Display::Initial;
        bool reportedStick = false, reportedButton = false;
        // 汎用のモデルの動き（なまらせた値）: トリガー・握りボタン 0..1、スティック -1..1。
        double trigger = 0.0, squeeze = 0.0, stickX = 0.0, stickY = 0.0;
    };
    Slot slots_[2];
    std::set<std::string> failed_;  // 読めなかったランタイムの鍵（同じ鍵では読み直さない）
    std::size_t genericModel_ = kNone;
    bool genericFailed_ = false;
    std::chrono::steady_clock::time_point last_{};

    bool drawRuntime(Renderer& r, int hand, const openxr::ControllerModel& m,
                     const openxr::HandPose& hp, const openxr::ControllerInput& input,
                     const xr::Vec3& stagePos, const vehicle::Quat& stageRot);
    bool drawGeneric(Renderer& r, int hand, const openxr::HandPose& hp, double stickX, double stickY,
                     double dt, const xr::Vec3& stagePos, const vehicle::Quat& stageRot);
    void hide(Renderer& r, std::size_t instance);
};

}  // namespace wizengine
