#pragma once

#include "document/EditorTypes.h"

// プレハブの既定の中身と、プレハブの形から出す値。
//
// 用途の決まった見た目（車のキャビン・階段など）はここに持たない = グローバルの
// プレハブ資産（assets/prefabs/car.xml・stairs.xml）が持つ。エンジンが自分で組むのは、
// プレハブを付けていない車両の**車輪そのもの**（シミュレーションしている物 = <tire>
// の半径と幅の円柱）だけ。箱の geom を箱で描くのと同じで、飾りではない。
namespace wizengine {
namespace editor {

// 各 <wheel> のタイヤ（軸 X の円柱、socket = "wheel:<車輪の名前>"）だけのプレハブ。
// プレハブを付けていない車両はこれを**暗黙のプレハブ**として描く（PrefabComponent）。
// 「プレハブを編集」でこれを実体のアセットにしてオブジェクトへ付けると、部品を
// 足したり動かしたりできる。車両でなければ空。
PrefabDesc vehicleWheelPrefab(const BodyDesc& body, const std::string& name = "");

// プレハブの部品が占める範囲（プレハブのローカル、部品の回転込みの外接箱）。
// 箱 = 各辺、球 = 直径 x、円柱 = 長さ x と直径 y。ソケット付きの部品と glTF の部品
// （大きさがモデル次第）は数えない。数えた部品が無ければ false。
bool prefabLocalBounds(const PrefabDesc& prefab, Vec3d& lo, Vec3d& hi);

}  // namespace editor
}  // namespace wizengine
