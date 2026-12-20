#pragma once

#include <string>

#include "nodebeam/NodeBeamTypes.h"

// ノード＆ビーム構造の編集（エディタの「🕸 構造を編集」。純粋な計算）。番号で参照し合う
// ので、ノードを消すときにビーム・車輪の番号を付け替えるのはここの 1 か所。呼び手
// （Scene の edit.nodebeam.*）は結果の資産を EditorState::replaceNodeBeamAsset で差し替える。
namespace wizengine {
namespace nodebeam {

// ノードを足して番号を返す。
int addNode(NodeBeamDesc& d, const Node& n);
// ノードを消す。つながったビームも消し、後ろの番号を詰める。車輪のハブ・トレッドなら
// その車輪ごと消す（removedWheels に数）。範囲外なら false。
bool removeNode(NodeBeamDesc& d, int index, int* removedBeams = nullptr,
                int* removedWheels = nullptr);
// a → b のビームを足して番号を返す（-1 = 同じ / 範囲外 / 既にある）。硬さなどは a か b に
// つながった同じ役割のビーム（無ければどれか）から写し、ばね定数は長さに反比例させる
// （同じ材料の棒 = 長さを変えても硬さが合う）。何も無ければ既定値。
int addBeam(NodeBeamDesc& d, int a, int b);
bool removeBeam(NodeBeamDesc& d, int index);
// 役割ごとの一括の倍率（k / c / deform / strength。1 = 変えない）。変えた本数を返す。
int scaleRole(NodeBeamDesc& d, BeamRole role, double k, double c, double deform,
              double strength);

}  // namespace nodebeam
}  // namespace wizengine
