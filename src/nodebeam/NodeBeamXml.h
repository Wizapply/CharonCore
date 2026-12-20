#pragma once

#include <string>
#include <vector>

#include "core/Xml.h"
#include "core/XmlWarnings.h"
#include "nodebeam/NodeBeamTypes.h"

// ノード＆ビーム構造の XML（シーンの <asset> の <nodebeam> と、ライブラリのファイル
// assets/nodebeams/<名前>.xml のルート要素が同じ書式）。
//
//   <nodebeam name="softcar" rate="2000" drag="0.7" frame="shell body">
//     <powertrain torque="280" maxrpm="6800" final="3.9" center="0.4" diffs="open lsd"/>
//     <steering speed="18" rate="3.5"/>
//     <node pos="x y z" mass="4.2" friction="0.5" radius="0.03" collide="false"
//           group="shell" wheel="0"/>                       ... 並び順が番号（0 から）
//     <beam a="0" b="1" k="1200000" c="120" rest="0.52" deform="0.015" strength="0.12"
//           role="body|tire|arm|spring|bump|axle" kind="bounded" lo="0.4" hi="0.6"
//           steer="0.41 0.47"/>                             ... steer = 舵 -1 / +1 の自然長
//     <wheel hubin="10" hubout="11" tread="12 13 ..." rows="2" axle="1" driven="true"
//            brake="1800" handbrake="2700"/>
//     <flexbody mesh="models/softcar/body.glb" groups="shell" tint="paint"/>
//     <flexbody mesh="models/softcar/wheels.glb" wheels="true"/>
//   </nodebeam>
//
// どの属性も既定値付き（NodeBeamTypes.h の既定値）で、書き出しは既定値と同じ属性を省く。
// 番号の壊れた参照・範囲外の値は clampNodeBeam が落とし / 丸め、warnings に理由を残す。
namespace wizengine {
namespace nodebeam {

// withContents = false なら name と file だけ（シーンからライブラリの資産を参照する形）。
xml::Element nodeBeamElement(const NodeBeamDesc& d, bool withContents = true);

// <nodebeam> 要素の中身を読む（name / file は呼び出し側が読む）。読み取りは失敗しない
// （知らない子・属性は warn に文を残して読み飛ばす）。最後に clampNodeBeam を通す。
void nodeBeamFromXml(const xml::Element& e, NodeBeamDesc& out, xml::Warn& warn);

// ライブラリのファイル（ルートが <nodebeam>）の中身。
std::string nodeBeamToLibraryXmlText(const NodeBeamDesc& d);
bool parseNodeBeamLibraryXml(const std::string& text, NodeBeamDesc& out, std::string& error,
                             std::vector<std::string>* warnings = nullptr);

}  // namespace nodebeam
}  // namespace wizengine
