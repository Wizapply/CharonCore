#pragma once

#include <string>
#include <vector>

#include "core/Xml.h"
#include "core/XmlWarnings.h"
#include "formula/Formula.h"

// ノード式の XML（シーン文書の <asset> の <formula>）:
//
//   <formula name="arm_pid">
//     <node id="1" type="in" name="joint:arm.angle" pos="40 40"/>
//     <node id="2" type="const" params="0.5"/>
//     <node id="3" type="sub"/>
//     <node id="4" type="pid" params="40 10 4 -50 50 0.02"
//           label="torque" note="腕を押すトルク"/>  ... 名前とコメント（任意。計算には無関係）
//     <node id="5" type="out" name="joint:arm.target"/>
//     <wire from="2" to="3"/>                  ... 出力 0 → 入力 0
//     <wire from="1" to="3" port="1"/>         ... 入力 1 へ
//     <wire from="3" to="4"/>
//     <wire from="4" fromPort="0" to="5"/>
//   </formula>
//
// 数式のテキストで書いた式は <source line="…"/> だけを並べる（**テキストが正**。
// 読み込みが formulaFromText でグラフに起こし、保存もテキストだけを書く。書式は
// FormulaText.h）。<source> と <node> を両方持つ古い文書もテキストを使う（ノードは
// テキストから起こした写しだったので同じ計算。テキストが起こせないときだけノード）。
// ノードで組んだ式（<source> が無い）は従来どおり <node> / <wire> で、係数は読み戻すと
// 同じ値になる桁数で書く（以前は 10 桁に丸めていた）:
//
//   <formula name="hover">
//     <source line="e = 1.5 - body:box.y"/>
//     <source line="body:box.fy = pid(e, 40, 10, 8, -50, 50)"/>
//   </formula>
//
// 読み取りは失敗しない（無い属性は既定値）。おかしな内容は warnings に文で。
// シーン文書の中から読むときは、文書全体で上限が 1 つになるよう親の xml::Warn
// （から作った子の Warn）を渡す口を使う。
namespace wizengine {
namespace formula {

xml::Element formulaElement(const FormulaGraphDesc& graph);
FormulaGraphDesc formulaFromXml(const xml::Element& e, xml::Warn& warn);
FormulaGraphDesc formulaFromXml(const xml::Element& e,
                                std::vector<std::string>* warnings = nullptr);

}  // namespace formula
}  // namespace wizengine
