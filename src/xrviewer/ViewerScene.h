#pragma once
// XR ビューアのシーン（物理なし）。シーン文書（assets/scenes/<名前>.xml）を読み、
// 設計の姿勢のまま Renderer に置く。Chrono も Scene も使わない = Quest / Pico の
// スタンドアロン（Android）の第 1 段で、描画と OpenXR だけを確かめるためのもの。
//
// 描く物: <body> の geom（箱・球・glTF / スプラットのメッシュ）とプレハブの部品
// （箱・球・円柱・メッシュ。車輪ソケットの部品は描かない）、地面、ライト（書かない
// 文書は太陽 1 灯）、環境光と背景、<visual> の描画設定。
// 描かない物（ログに 1 行ずつ出す）: テレイン・水面・流体・布・ソフトボディ・ソフト
// ボディ車・車両の組み込みの見た目・ケーブル・パーティクル・UI・音。
// 物理で動く物（ジョイント・制御器・イベント）は設計の姿勢のまま止まって見える。
#include <string>

#include "xr/XrTypes.h"
#include "xr/XrRig.h"

namespace wizengine {

class Renderer;

namespace xrviewer {

// HMD の立ち位置（XR カメラの設計値）。
struct Spawn {
    xr::Vec3 foot{0.0, 0.0, 0.0};  // 足元（ワールド）
    double yaw = 0.0;              // 向き（ラジアン。前 = (sin, 0, cos)）
    xr::RigDesc rig;               // 速さ・回転・移動方式（walk / fly）
};

// シーンを読んで renderer に置く。読めない・壊れた文書は false と英語の理由。
// 置いた後の Renderer はこのシーンの描画物を持ったまま（作り直しはしない）。
bool loadScene(const std::string& sceneName, Renderer& renderer, Spawn& spawn,
               std::string& error);

}  // namespace xrviewer
}  // namespace wizengine
