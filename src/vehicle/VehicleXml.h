#pragma once

#include <string>
#include <vector>

#include "core/Xml.h"
#include "core/XmlWarnings.h"
#include "vehicle/VehicleTypes.h"

// シーン文書の <body> の中の車輪の部品 ⇔ VehicleDesc。
//
//   <body name="car" pos="0 0.77 0">
//     <geom type="box" size="0.7 0.25 2.1" mass="1400"/>
//     <wheel name="fl" pos="-0.85 -0.15 -1.3" steer="32" group="front" brake="2500">
//       <tire radius="0.42" width="0.3" inertia="1.8" mu="1" bx="10" cx="1.65" ex="0.97"
//             by="12" cy="1.4" ey="-1" relax="0.15" rolling="0.015" rays="9"/>
//       <suspension rest="0.35" travel="0.25" stiffness="35000" bump="3500" rebound="4500"/>
//     </wheel>
//     <wheel name="rl" pos="-0.85 -0.15 1.3" driven="true" group="rear" brake="1625"
//            handbrake="2500"/>  ...
//     <antiroll wheels="fl fr" stiffness="6000"/>
//     <steering rate="4" speed="12"/>
//     <powertrain tcs="0.25" pedalrate="6" ticks="10" drag="0.7">
//       <engine torque="300" idle="900" max="6500" inertia="0.25"
//               friction="0.03" frictionConst="10"
//               curve="0 0.35 1000 0.55 2000 0.75 ..."/>      ... rpm 値 の対
//       <clutch torque="500" engage="1300" full="2200"/>
//       <gearbox ratios="3.6 2.1 1.4 1 0.8" reverse="3.4" final="3.9"
//                efficiency="0.92" up="5800" down="2300" time="0.25" automatic="true"/>
//       <diff group="rear" type="lsd" stiffness="20" lock="250"/>
//       <center type="open" bias="0.5" stiffness="20" lock="300"/>
//     </powertrain>
//   </body>
//
// <wheel> は何本でもよい（3 輪・6 輪・トレーラー・車輪付きのロボット）。pos は取り付け点
// （車体ローカル、前 = -Z、右 = +X）、steer は最大舵角（度、負 = 逆相）、group はデフの単位、
// brake / handbrake はペダル 1 のときのブレーキトルク N·m。<powertrain> が無ければ車輪は
// 転がるだけ（ブラウザの運転の入力も受けない。制御器の vehicle:<名前>.brake / steer は効く）。
// <powertrain> はノード＆ビーム構造の資産の <powertrain> と同じ書式（powertrainElement /
// powertrainFromXml が共用）。既定値と同じ属性・節は書かない。
//
// 以前の <vehicle>（<axle> = 左右 2 輪の並び）は vehicleFromLegacyXml が部品へ直す: 軸 a の
// 左右は <wheel name="aL"> / <wheel name="aR">（group = "a"）= プレハブの古いソケット
// "wheel:a:L" はそのまま "wheel:aL" として引ける。
//
// 読み取りは失敗しない（無い属性・節は既定値）。怪しい内容は warnings に
// 文で入る（SceneDocument と同じ約束）。
namespace wizengine {
namespace vehicle {

// <body> に車輪の部品（<wheel> <antiroll> <steering> <powertrain>）を足す。
void appendVehicleElements(xml::Element& body, const VehicleDesc& desc);
// <body> の車輪の部品を読む（無ければ false = out は触らない）。
bool vehicleFromBody(const xml::Element& body, VehicleDesc& out, xml::Warn& warn);
// 以前の <vehicle> 節を部品へ直す。
VehicleDesc vehicleFromLegacyXml(const xml::Element& e, xml::Warn& warn);

// <powertrain>（車輪付きの <body> とノード＆ビーム構造の資産が共用）。
xml::Element powertrainElement(const PowertrainDesc& p);
PowertrainDesc powertrainFromXml(const xml::Element& e, const PowertrainDesc& base,
                                 xml::Warn& warn);

}  // namespace vehicle
}  // namespace wizengine
