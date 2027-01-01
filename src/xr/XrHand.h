#pragma once

// XR の手（コントローラ）1 本の、ワールドでの姿勢とボタン（Phase 3 の掴みとテレポート）。
// OpenXR の値（ステージの空間）を main がリグの置き場所（CameraObject::xrStage）でワールドへ
// 直して Scene::updateXrHands へ渡す。Chrono も Filament も OpenXR も知らない値型。
//
// 向きの約束（OpenXR と同じ）: grip = 握った手の中心（-Z = 拳の前）、aim = 指す向き（-Z が
// レイ）。左右は 0 = 左、1 = 右。
#include "core/PadState.h"
#include "xr/XrRig.h"

namespace wizengine {
namespace xr {

struct HandInput {
    bool tracked = false;      // 握りの姿勢が分かる
    Vec3 gripPos;
    vehicle::Quat gripRot;
    bool aimTracked = false;   // 指す向きが分かる（無ければ握りの向きで代える）
    Vec3 aimPos;
    vehicle::Quat aimRot;
    Vec3 vel;                  // 握りの速度 m/s（ワールド。分からなければ 0）
    Vec3 angVel;               // 握りの角速度 rad/s（ワールド）
    bool grab = false;         // 握りボタン = 掴む
    bool teleport = false;     // トリガー = テレポートの狙い（離したら跳ぶ）
    pad::State input;          // ボタンとスティック（名前は pad::handButtons / handAxes）
    // コントローラの本物のモデルを描いている（app/XrControllerModels）= ふだんの灰色の柄は
    // 描かない（掴める物が近い・掴んでいるときの色付きの柄は描く）。
    bool modelShown = false;
};

}  // namespace xr
}  // namespace wizengine
