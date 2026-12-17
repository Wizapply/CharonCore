#pragma once

#include <string>

// 制御器の信号名の仕様（Markdown）。計算式の書き方（formula::formulaSpecText）の後ろに付けて、
// LLM に渡す・人が読む一覧にする（/camN/formula/spec）。量の名前は ControlSignals の表から作る
// = 量を足せば一覧にも出る。
namespace wizengine {
namespace control {

std::string controlSignalSpecText();

}  // namespace control
}  // namespace wizengine
