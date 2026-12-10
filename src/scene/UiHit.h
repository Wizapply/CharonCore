#pragma once

#include "scene/UiState.h"
#include "ui/UiLayout.h"  // Rect

// シミュレート中のボタンの当たり（唯一の定義）。使い手は 2 つ:
//   * カメラのページのマウス / タッチ … components/UiPointerInput（INPUT）
//   * XR の手のレイ               … Scene の SceneXrUi.cpp（RENDER）
// どちらも「Canvas の設計の座標の点の上にあるボタン」を同じ規則で引く: 押下を受け止める
// 種類（ui::catchesPointer）だけを見て、性質はノード（SetUiProp）の上書きまで重ねた値
// （ui::resolveElements）で配置する。Chrono も Filament も知らない。
namespace wizengine {
namespace uihit {

// 当たったボタン。
struct ButtonHit {
    UiState::ElementRef ref;  // 当たったボタン（canvas = -1 = 無し）
    bool accepts = false;     // クリックを受け付ける（ui::acceptsClick。false でも受け止める）
};

// Canvas index（全体の矩形 canvas、設計の座標 (px, py)）の上のボタン。当たれば hit に入れて
// true。snap = 呼び手の版の写し（index は生きている Canvas）、overrides = ノードの上書きの写し。
bool buttonOnCanvas(const UiState::Snapshot& snap, const UiState::NodeOverrideSet& overrides,
                    int index, const ui::Rect& canvas, double px, double py, ButtonHit& hit);

// ボタン hit の上にいる（pressed = 押している）ときのポインタ（hit が無ければ「無し」）。
UiState::Pointer pointerOver(const ButtonHit& hit, bool pressed);

}  // namespace uihit
}  // namespace wizengine
